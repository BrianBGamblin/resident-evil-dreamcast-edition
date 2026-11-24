// MarniDX_PVR.cpp - Dreamcast PowerVR implementation of the MarniDX interface.
//
// Counterpart of MarniDX.cpp (Direct3D 11) and MarniDX_GL.cpp (OpenGL): same
// class, same globals, same opaque MarniHandle table.
//
// The game draws in painter's order with the depth test mostly off. The PVR is
// a deferred renderer that resolves visibility per pixel by depth (1/w), so
// painter's order is expressed as depth: every draw gets a larger 1/w than the
// one before it.
//
// 3D draws keep true perspective. A run of 3D draws (a "band": the models
// between two 2D draws) gets 1/w = S / w, w being each vertex's view-space
// depth and S one scale for the whole band, picked so the band's farthest
// vertex still lands in front of everything drawn before it. Because the scale
// is a multiplication, the ratios between a triangle's vertices are the real
// ones and the PVR's perspective-correct texturing works; inside the band the
// depth test sorts the faces. The scales are worked out in Present(), when
// every band's depth range is known (AssignDepth). Bands stack by exponent:
// a float has room for dozens of them.
//// Draws are collected per list during the frame and submitted in Present(),
// because KOS wants each list opened once: opaque first, then translucent.
#include "MarniDX.h"

#include <kos.h>
#include <dc/pvr.h>

#include <math.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// DisplayModeInfo / D3DRendererInfo live with the rest of the shared types.
#include "../game/Types.h"
#include "../platform/dreamcast/dc_settings.h"
#include "../platform/dreamcast/dc_sharp.h"

#define MARNI_MAX_TEXTURES 2048

#define SCREEN_W 640
#define SCREEN_H 480

// 1/w of the first draw of a frame. It has to be in front of the PVR's own
// background plane, which KOS puts at 0.0001: a first try at 1e-12 drew no
// backgrounds at all.
#define Z_START      0.001f
#define Z_STEP_2D    1.0005f    // each 2D draw is this much nearer than the last
// Between a band and its neighbours. Kept small: a busy frame has 20 to 30
// bands, and with a gap of 2 the last 1/w reached 1e14, where the nearest
// objects (an item on a statue) dropped out of the picture in Flycast.
#define Z_GAP        1.001f
#define Z_LIMIT      1e30f

// Lists, in the order the PVR takes them. Fully opaque draws go to the opaque
// list and draws whose only transparency is a 1-bit texture key go to the
// punch-through list: both are resolved by depth alone, far cheaper for the
// hardware than the translucent list, which blends every layer of every pixel.
#define LIST_OP 0
#define LIST_PT 1
#define LIST_TR 2
#define LIST_COUNT 3
#define PENDING_FREE_MAX 256
// The chip's vertex buffer, in video memory, twice (one a frame in flight). It holds what the
// frame's display lists turn into, which is no more than their own size; the busiest frame
// measured sends about a quarter of this (the trace's "vertex buffer" figure). It was 512 KB:
// the difference is a quarter megabyte more for textures.
#define DC_VERTEX_BUF (384 * 1024)
// Texture layout in video memory (CreateTexture): a 320-wide image is stored in rows of
// DC_TEX_STRIDE texels (a multiple of 32; the 32 past the image repeat its right edge), and
// any image keeps DC_TEX_SPARE_ROWS rows below it rather than its power-of-two height.
#define DC_TEX_STRIDE 352
#define DC_TEX_SPARE_ROWS 8
// A frame's display lists may not outgrow it (the chip would write past its end).
#define DC_FRAME_RECORDS_MAX ((DC_VERTEX_BUF - 16 * 1024) / 32)
static int s_frameRecords = 0;

// ---------------------------------------------------------------------------
// Backend state
// ---------------------------------------------------------------------------

struct DrawList {
    pvr_vertex_t* buf = nullptr;   // 32-byte records: headers and vertices
    int count = 0;
    int cap = 0;

    // State of the last header written, so consecutive draws share one.
    bool hasHeader = false;
    MarniHandle tex = 0;
    int sampler = 0, blend = 0, depthTest = 0, depthWrite = 0;

    pvr_vertex_t* Reserve(int n) {
        if (s_frameRecords + n > DC_FRAME_RECORDS_MAX) return nullptr;
        if (count + n > cap) {
            int newCap = cap ? cap * 2 : 2048;
            while (newCap < count + n) newCap *= 2;
            pvr_vertex_t* grown = (pvr_vertex_t*)memalign(32, (size_t)newCap * 32);
            if (grown == nullptr) return nullptr;
            if (buf != nullptr) { memcpy(grown, buf, (size_t)count * 32); free(buf); }
            buf = grown;
            cap = newCap;
#ifdef RE1_DC_TRACE
            printf("[MEM] a draw list grew to %d KB\n", newCap * 32 / 1024);
#endif
        }
        pvr_vertex_t* out = buf + count;
        count += n;
        s_frameRecords += n;
        return out;
    }

    void Reset() { count = 0; hasHeader = false; }
};

struct MarniDX::Impl {
    int  width  = 0;
    int  height = 0;
    bool ready  = false;

    MarniHandle whiteHandle = MARNI_NULL_HANDLE;
    MarniHandle fontHandle  = MARNI_NULL_HANDLE;
    int fontW = 0, fontH = 0;

    struct TexSlot {
        pvr_ptr_t ptr = nullptr;
        int w = 0, h = 0;          // size the game uploaded
        int potW = 0, potH = 0;    // size the chip is told (powers of two)
        int pitch = 0, rows = 0;   // what video memory holds: rows of `pitch` texels (see CreateTexture)
        int shift = 0;             // stored at 1/2 (1) or 1/4 (2) of its size: video memory was short
        int fmt = 0;               // PVR_TXRFMT_*
        bool twiddled = false;     // stored in the chip's own (twiddled) order: see Twiddle
        bool vq = false;           // the chip's compressed form (SHARP PICTURES, dc_sharp.cpp)
        int up = 0;                // stored at 2 (1) times its size: a sharp picture
        bool smooth = false;       // drawn smoothed whatever PICTURE SMOOTHING says (a sharp skin)
        bool drawn = false;        // a draw has used it since it was made
        void* from = nullptr;      // the code that made it (trace)
#ifdef RE1_DC_TRACE
        char file[16] = {};        // the file last loaded when it was made (trace)
#endif
    } slots[MARNI_MAX_TEXTURES];

    DrawList lists[LIST_COUNT];

    // The frame's draws in call order, for AssignDepth. A segment is a run of
    // vertices in one list; band < 0 marks a 2D draw.
    struct Segment { int list, first, count, band; };
    struct Band { float wMin, wMax; };
    Segment* segs = nullptr;
    int segCount = 0, segCap = 0;
    Band* bands = nullptr;
    int bandCount = 0, bandCap = 0;
    bool inBand = false;   // the last draw was depth-tested: the next one joins its band

    void AddSegment(int list, int first, int count, int band) {
        if (segCount > 0) {
            Segment& last = segs[segCount - 1];
            if (last.list == list && last.band == band && band >= 0 && last.first + last.count == first) {
                last.count += count;
                return;
            }
        }
        if (segCount == segCap) {
            segCap = segCap ? segCap * 2 : 1024;
            segs = (Segment*)realloc(segs, sizeof(Segment) * segCap);
        }
        segs[segCount++] = { list, first, count, band };
    }

    int NewBand() {
        if (bandCount == bandCap) {
            bandCap = bandCap ? bandCap * 2 : 64;
            bands = (Band*)realloc(bands, sizeof(Band) * bandCap);
        }
        bands[bandCount] = { 1e30f, 0.0f };
        return bandCount++;
    }
    // Video memory released by DestroyTexture may still be referenced by draws
    // already collected (or by the frame the PVR is rendering), so it is freed
    // two Present() calls later.
    pvr_ptr_t freeNow[PENDING_FREE_MAX];
    int freeNowCount = 0;
    pvr_ptr_t freeNext[PENDING_FREE_MAX];
    int freeNextCount = 0;

    void ReleaseSlot(MarniHandle h) {
        if (h == MARNI_NULL_HANDLE || h >= MARNI_MAX_TEXTURES) return;
        if (slots[h].ptr != nullptr) {
#ifdef RE1_DC_TRACE
            printf("[TEX] - %u\n", (unsigned)h);
#endif
            if (freeNextCount < PENDING_FREE_MAX) freeNext[freeNextCount++] = slots[h].ptr;
            else pvr_mem_free(slots[h].ptr);
        }
        slots[h] = TexSlot();
    }

    void ResetFrame() {
        for (int i = 0; i < LIST_COUNT; ++i) lists[i].Reset();
        s_frameRecords = 0;
        segCount = 0;
        bandCount = 0;
        inBand = false;
    }
};

static MarniDX* g_pDX = nullptr;

// Draws that named a texture which is not there any more (freed, or never made): they come
// out plain white. The count goes on the performance meter and in the trace.
static unsigned long s_goneDraws = 0;
static unsigned s_goneLast = 0;

MarniDX* Marni_DX() { return g_pDX; }

// ---------------------------------------------------------------------------
// Internal draw
// ---------------------------------------------------------------------------

static inline uint32_t PackColor(float r, float g, float b, float a)
{
    int ir = (int)(r * 255.0f), ig = (int)(g * 255.0f);
    int ib = (int)(b * 255.0f), ia = (int)(a * 255.0f);
    if (ir < 0) ir = 0; else if (ir > 255) ir = 255;
    if (ig < 0) ig = 0; else if (ig > 255) ig = 255;
    if (ib < 0) ib = 0; else if (ib > 255) ib = 255;
    if (ia < 0) ia = 0; else if (ia > 255) ia = 255;
    return ((uint32_t)ia << 24) | ((uint32_t)ir << 16) | ((uint32_t)ig << 8) | (uint32_t)ib;
}

static void WriteHeader(MarniDX::Impl* p, DrawList* dl, int list, MarniHandle tex,
                        MarniSampler sampler, MarniBlend blend,
                        bool depthTest, bool depthWrite)
{
    if (dl->hasHeader && dl->tex == tex && dl->sampler == (int)sampler &&
        dl->blend == (int)blend && dl->depthTest == (int)depthTest &&
        dl->depthWrite == (int)depthWrite) {
        return;
    }

    pvr_vertex_t* rec = dl->Reserve(1);
    if (rec == nullptr) return;

    p->slots[tex].drawn = true;
    const MarniDX::Impl::TexSlot& s = p->slots[tex];
    // PICTURE SMOOTHING: 0 off, 1 the room backgrounds and their masks, 2 everything
    const bool smooth = sampler == MARNI_SAMPLER_LINEAR || g_dcSet.smooth >= 2 || s.smooth ||
                        (sampler == MARNI_SAMPLER_SCENE && g_dcSet.smooth >= 1);
    int filter = smooth ? PVR_FILTER_BILINEAR : PVR_FILTER_NEAREST;

    pvr_poly_cxt_t cxt;
    static const pvr_list_t kPvrList[LIST_COUNT] = { PVR_LIST_OP_POLY, PVR_LIST_PT_POLY, PVR_LIST_TR_POLY };
    pvr_poly_cxt_txr(&cxt, kPvrList[list],
                     s.fmt | (s.vq ? PVR_TXRFMT_VQ_ENABLE : 0) |
                         (s.twiddled ? 0 : PVR_TXRFMT_NONTWIDDLED | (s.pitch != s.potW ? PVR_TXRFMT_X32_STRIDE : 0)),
                     s.potW, s.potH, s.ptr, filter);

    cxt.gen.culling = PVR_CULLING_NONE;
    cxt.depth.comparison = PVR_DEPTHCMP_GEQUAL;
    // 2D draws write their order; a depth-tested draw writes only when asked.
    cxt.depth.write = (!depthTest || depthWrite) ? PVR_DEPTHWRITE_ENABLE
                                                 : PVR_DEPTHWRITE_DISABLE;
    cxt.txr.uv_clamp = PVR_UVCLAMP_UV;
    cxt.txr.env = PVR_TXRENV_MODULATEALPHA;

    if (list == LIST_OP) {
        cxt.gen.alpha = PVR_ALPHA_DISABLE;
        cxt.txr.alpha = PVR_TXRALPHA_DISABLE;
        cxt.blend.src = PVR_BLEND_ONE;
        cxt.blend.dst = PVR_BLEND_ZERO;
    } else if (list == LIST_PT) {
        // texel alpha is tested against the punch-through reference, not blended
        cxt.gen.alpha = PVR_ALPHA_ENABLE;
        cxt.txr.alpha = PVR_TXRALPHA_ENABLE;
        cxt.blend.src = PVR_BLEND_SRCALPHA;
        cxt.blend.dst = PVR_BLEND_INVSRCALPHA;
    } else {
        cxt.gen.alpha = PVR_ALPHA_ENABLE;
        cxt.txr.alpha = PVR_TXRALPHA_ENABLE;
        if (blend == MARNI_BLEND_ADD) {
            cxt.blend.src = PVR_BLEND_ONE;
            cxt.blend.dst = PVR_BLEND_ONE;
        } else if (blend == MARNI_BLEND_ADD_ALPHA) {
            cxt.blend.src = PVR_BLEND_SRCALPHA;
            cxt.blend.dst = PVR_BLEND_ONE;
        } else if (blend == MARNI_BLEND_MULTIPLY) {
            cxt.blend.src = PVR_BLEND_DESTCOLOR;
            cxt.blend.dst = PVR_BLEND_ZERO;
        } else {
            cxt.blend.src = PVR_BLEND_SRCALPHA;
            cxt.blend.dst = PVR_BLEND_INVSRCALPHA;
        }
    }

    pvr_poly_compile((pvr_poly_hdr_t*)rec, &cxt);

    dl->hasHeader = true;
    dl->tex = tex;
    dl->sampler = (int)sampler;
    dl->blend = (int)blend;
    dl->depthTest = (int)depthTest;
    dl->depthWrite = (int)depthWrite;
}

// The camera zoom (dc_view_zoom, the cameo scenes' close-ups): the whole picture
// magnified about one point of it, before the picture position and size settings.
// x' = x * k + o, worked out per batch together with those settings. The meter and
// the notices are drawn without it.
float dc_zoom = 1.0f, dc_zoom_fx = 320.0f, dc_zoom_fy = 240.0f;
static bool s_zoomOff;

void dc_view_zoom(float zoom, float fx, float fy)
{
    dc_zoom = zoom < 1.0f ? 1.0f : zoom;
    dc_zoom_fx = fx;
    dc_zoom_fy = fy;
}

static inline void ZoomTerms(float* k, float* ox, float* oy)
{
    const float z = s_zoomOff ? 1.0f : dc_zoom;
    *k = z;
    *ox = z == 1.0f ? 0.0f : 320.0f - dc_zoom_fx * z;
    *oy = z == 1.0f ? 0.0f : 240.0f - dc_zoom_fy * z;
}

// Collect a triangle list. `verts` is in the internal 10-float layout
// { x, y, z, w, u, v, r, g, b, a }. depthTest: the draw is sorted by depth
// against the other depth-tested draws around it. persp: w is a real
// view-space depth, to texture by.
static void DrawBatch(MarniDX::Impl* p, const float* verts, int vertexCount,
                      MarniHandle tex, MarniSampler sampler, MarniBlend blend,
                      bool depthTest, bool depthWrite, bool persp)
{
    if (p == nullptr || !p->ready || vertexCount < 3) return;

    if (tex == MARNI_NULL_HANDLE || tex >= MARNI_MAX_TEXTURES || p->slots[tex].ptr == nullptr) {
        if (tex != MARNI_NULL_HANDLE) { ++s_goneDraws; s_goneLast = (unsigned)tex; }
        tex = p->whiteHandle;
    }
    if (tex == MARNI_NULL_HANDLE) return;
    const MarniDX::Impl::TexSlot& s = p->slots[tex];
    const float su = (float)(s.w << s.up) / (float)(s.potW << s.shift);
    const float sv = (float)(s.h << s.up) / (float)(s.potH << s.shift);

    // Which band this draw belongs to (-1: a 2D draw, one depth for all of it).
    // Depth-tested draws in a row share a band. A perspective draw with no
    // depth test (the ground shadows) gets a band to itself: in front of all
    // before it, like any other draw in painter's order.
    int band = -1;
    if (depthTest) {
        if (!p->inBand) { p->NewBand(); p->inBand = true; }
        band = p->bandCount - 1;
    } else {
        p->inBand = false;
        if (persp) band = p->NewBand();
    }

    // Pick the cheapest list that draws the same picture.
    int list = LIST_TR;
    if (blend == MARNI_BLEND_DISABLE) {
        list = LIST_OP;
    } else if (blend == MARNI_BLEND_ALPHA && s.fmt != PVR_TXRFMT_ARGB4444 && (!depthTest || depthWrite)) {
        bool solid = true;
        for (int i = 0; i < vertexCount && solid; ++i) solid = verts[i * 10 + 9] >= 0.999f;
        if (solid) list = (s.fmt == PVR_TXRFMT_RGB565) ? LIST_OP : LIST_PT;
    }
    DrawList* dl = &p->lists[list];
    WriteHeader(p, dl, list, tex, sampler, blend, depthTest, depthWrite);

    int triCount = vertexCount / 3;
    pvr_vertex_t* out = dl->Reserve(triCount * 3);
    if (out == nullptr) return;
    p->AddSegment(list, dl->count - triCount * 3, triCount * 3, band);

    // Picture position and size (dc_picture_xform), worked out once for the batch:
    // x' = x * sx + ox. At the default 100% and no offset that is x itself, exactly.
    float zk, zox, zoy;
    ZoomTerms(&zk, &zox, &zoy);
    const float xfSx = (float)g_dcSet.width * 0.01f * zk, xfSy = (float)g_dcSet.height * 0.01f * zk;
    const float xfMul = dc_fsaa ? 2.0f : 1.0f;      // SMOOTH EDGES: 1280 columns
    const float xfOx = (320.0f - 320.0f * (float)g_dcSet.width * 0.01f + (float)g_dcSet.posX * 2.0f
                        + zox * (float)g_dcSet.width * 0.01f) * xfMul;
    const float xfOy = 240.0f - 240.0f * (float)g_dcSet.height * 0.01f + (float)g_dcSet.posY * 2.0f
                       + zoy * (float)g_dcSet.height * 0.01f;

    float wMin = 1e30f, wMax = 0.0f;
    int corner = 0;
    for (int i = 0; i < triCount * 3; ++i) {
        const float* v = verts + i * 10;
        // z holds the view-space depth until AssignDepth turns it into 1/w
        float w = 0.0f;
        if (band >= 0) {
            w = v[3];
            if (!(w >= 0.01f)) w = 0.01f;
            if (w < wMin) wMin = w;
            if (w > wMax) wMax = w;
        }
        if (++corner == 3) { corner = 0; out[i].flags = PVR_CMD_VERTEX_EOL; }
        else out[i].flags = PVR_CMD_VERTEX;
        out[i].x = v[0] * xfSx * xfMul + xfOx;
        out[i].y = v[1] * xfSy + xfOy;
        out[i].z = w;
        out[i].u = v[4] * su;
        out[i].v = v[5] * sv;
        out[i].argb = PackColor(v[6], v[7], v[8], v[9]);
        out[i].oargb = 0;
    }
    if (band >= 0) {
        if (wMin < p->bands[band].wMin) p->bands[band].wMin = wMin;
        if (wMax > p->bands[band].wMax) p->bands[band].wMax = wMax;
    }
}

// A model's solid triangles, from the renderer's own per-vertex arrays (TmdRenderer.cpp).
// The usual road copies every triangle four times on its way here: into the renderer's
// sort pool, into a batch, into this file's display list, and out to the PVR. Solid
// triangles need no sorting - the depth test decides between them, and the PVR draws the
// opaque and punch-through lists before anything translucent whatever the order of the
// calls - so they skip the first two copies, and the work that is the same for every use
// of a vertex (the picture transform, the colour packing, the texture scale) is done once
// a vertex, not once a corner. Same list choice, band and depth as DrawBatch.
bool MarniDX::CanDrawIndexed3D(MarniHandle tex) const
{
    const Impl* p = m_pImpl;
    if (p == nullptr || !p->ready) return false;
    if (tex == MARNI_NULL_HANDLE || tex >= MARNI_MAX_TEXTURES || p->slots[tex].ptr == nullptr) return true;   // drawn white
    return p->slots[tex].fmt != PVR_TXRFMT_ARGB4444;
}

// How far inside its edges a sprite cut from a page samples, in the 0..1 coordinates the game
// passes: half a stored texel when `sampler` draws `tex` filtered (true), else a sixteenth.
// The chip draws the row (and column) on a quad's far edge when the edge falls on a pixel's
// sample point, and samples it at the far coordinate itself: the first texel of the next piece
// in the page. Point sampled, that is a whole line of it - the white streak off the lamp at the
// end of the first zombie's hall, on a console only (Brian, disc 16); filtered, the half texel
// round every piece blends in its neighbours.
bool MarniDX::EdgeInset(MarniHandle tex, MarniSampler sampler, float* du, float* dv) const
{
    *du = *dv = 0.0f;
    const Impl* p = m_pImpl;
    if (p == nullptr || tex == MARNI_NULL_HANDLE || tex >= MARNI_MAX_TEXTURES) return false;
    const Impl::TexSlot& s = p->slots[tex];
    if (s.ptr == nullptr || s.w <= 0 || s.h <= 0) return false;
    const bool smooth = sampler == MARNI_SAMPLER_LINEAR || g_dcSet.smooth >= 2 || s.smooth ||
                        (sampler == MARNI_SAMPLER_SCENE && g_dcSet.smooth >= 1);
    const float part = smooth ? 0.5f : 0.0625f;
    *du = part * (float)(1 << s.shift) / (float)(s.w << s.up);
    *dv = part * (float)(1 << s.shift) / (float)(s.h << s.up);
    return smooth;
}

bool MarniDX::DrawIndexedTris3D(const float* sx, const float* sy, const float* vz,
                                const float* cr, const float* cg, const float* cb,
                                const float* uv, int uvStride, int vtxCount,
                                const unsigned short* idx, const float* depthLoHi,
                                int triCount, MarniHandle tex)
{
    Impl* p = m_pImpl;
    if (p == nullptr || !p->ready || triCount <= 0 || vtxCount <= 0) return true;
    if (tex == MARNI_NULL_HANDLE || tex >= MARNI_MAX_TEXTURES || p->slots[tex].ptr == nullptr) {
        if (tex != MARNI_NULL_HANDLE) { ++s_goneDraws; s_goneLast = (unsigned)tex; }
        tex = p->whiteHandle;
    }
    if (tex == MARNI_NULL_HANDLE) return true;
    const MarniDX::Impl::TexSlot& s = p->slots[tex];
    if (s.fmt == PVR_TXRFMT_ARGB4444) return false;

    struct Prepared { float x, y, z, u, v; uint32_t argb; };
    static Prepared* s_prep = nullptr;
    static int s_prepCap = 0;
    if (vtxCount > s_prepCap) {
        free(s_prep);
        s_prepCap = vtxCount + 64;
        s_prep = (Prepared*)malloc(sizeof(Prepared) * (size_t)s_prepCap);
        if (s_prep == nullptr) { s_prepCap = 0; return false; }
    }

    const int list = (s.fmt == PVR_TXRFMT_RGB565) ? LIST_OP : LIST_PT;
    if (!p->inBand) { p->NewBand(); p->inBand = true; }
    const int band = p->bandCount - 1;
    DrawList* dl = &p->lists[list];
    WriteHeader(p, dl, list, tex, MARNI_SAMPLER_POINT, MARNI_BLEND_ALPHA, true, true);
    pvr_vertex_t* out = dl->Reserve(triCount * 3);
    if (out == nullptr) return true;
    p->AddSegment(list, dl->count - triCount * 3, triCount * 3, band);

    const float su = (float)(s.w << s.up) / (float)(s.potW << s.shift), sv = (float)(s.h << s.up) / (float)(s.potH << s.shift);
    float zk, zox, zoy;
    ZoomTerms(&zk, &zox, &zoy);
    const float xfMul = dc_fsaa ? 2.0f : 1.0f;
    const float wPct = (float)g_dcSet.width * 0.01f, hPct = (float)g_dcSet.height * 0.01f;
    const float xfSx = wPct * zk * xfMul, xfSy = hPct * zk;
    const float xfOx = (320.0f - 320.0f * wPct + (float)g_dcSet.posX * 2.0f + zox * wPct) * xfMul;
    const float xfOy = 240.0f - 240.0f * hPct + (float)g_dcSet.posY * 2.0f + zoy * hPct;
    for (int i = 0; i < vtxCount; ++i) {
        Prepared& q = s_prep[i];
        float w = vz[i];
        if (!(w >= 0.01f)) w = 0.01f;
        q.x = sx[i] * xfSx + xfOx;
        q.y = sy[i] * xfSy + xfOy;
        q.z = w;
        q.u = uv[i * uvStride] * su;
        q.v = uv[i * uvStride + 1] * sv;
        q.argb = PackColor(cr[i], cg[i], cb[i], 1.0f);
    }

    float wMin = 1e30f, wMax = 0.0f;
    for (int t = 0; t < triCount; ++t) {
        // the depth a corner may carry: its triangle's side of the room masks (TmdRenderer.cpp)
        // and that side's distance from the masks: lo, hi, scale
        const float lo = depthLoHi ? depthLoHi[t * 3] : 0.01f, hi = depthLoHi ? depthLoHi[t * 3 + 1] : 1e30f;
        const float sc = depthLoHi ? depthLoHi[t * 3 + 2] : 1.0f;
        for (int c = 0; c < 3; ++c) {
            const Prepared& q = s_prep[idx[t * 3 + c]];
            pvr_vertex_t& o = out[t * 3 + c];
            float z = q.z;
            if (z < lo) z = lo; else if (z > hi) z = hi;
            if (!(z >= 0.01f)) z = 0.01f;
            z *= sc;
            o.flags = (c == 2) ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
            o.x = q.x; o.y = q.y; o.z = z;
            o.u = q.u; o.v = q.v;
            o.argb = q.argb;
            o.oargb = 0;
            if (z < wMin) wMin = z;
            if (z > wMax) wMax = z;
        }
    }
    if (wMin < p->bands[band].wMin) p->bands[band].wMin = wMin;
    if (wMax > p->bands[band].wMax) p->bands[band].wMax = wMax;
    return true;
}

// Turn the collected draws' depths into the 1/w values the PVR sorts and
// textures by (see the note at the top of the file). Walks the draws in call
// order with a cursor that only grows.
static void AssignDepth(MarniDX::Impl* p)
{
    float cursor = Z_START;
    float bandTop = 0.0f;    // 1/w of the nearest vertex of the band being written
    float scale = 0.0f;
    int   current = -1;

    for (int n = 0; n < p->segCount; ++n) {
        const MarniDX::Impl::Segment& seg = p->segs[n];
        pvr_vertex_t* v = p->lists[seg.list].buf + seg.first;

        if (current >= 0 && seg.band != current) {     // left a band: step past it
            cursor = bandTop * Z_GAP;
            current = -1;
        }
        if (cursor > Z_LIMIT) cursor = Z_LIMIT;

        if (seg.band < 0) {
            for (int i = 0; i < seg.count; ++i) v[i].z = cursor;
            cursor *= Z_STEP_2D;
            continue;
        }
        if (seg.band != current) {
            const MarniDX::Impl::Band& b = p->bands[seg.band];
            scale = cursor * Z_GAP * b.wMax;            // farthest vertex -> cursor * Z_GAP
            bandTop = scale / b.wMin;
            current = seg.band;
        }
        for (int i = 0; i < seg.count; ++i) v[i].z = scale / v[i].z;
    }
}
#ifdef RE1_DC_TRACE
// How full the PVR's per-tile bins get. A bin (PVR_BINSIZE_32) holds 31 triangles of one
// list in one 32x32 tile; past that the chip takes a spare block, and a console with no
// spare blocks left drops the triangle. Flycast has no such limit, so count it here.
static void TraceTileBins(MarniDX::Impl* p)
{
    static unsigned short s_bin[LIST_COUNT][40 * 15];
    static int s_frame = 0, s_worstTile = 0, s_worstBlocks = 0, s_worstBytes = 0;
    static float s_area[LIST_COUNT];    // the pixels each list covered this frame
    memset(s_area, 0, sizeof(s_area));
    const int tw = dc_fsaa ? 40 : 20, th = 15;
    memset(s_bin, 0, sizeof(s_bin));
    for (int n = 0; n < p->segCount; ++n) {
        const MarniDX::Impl::Segment& seg = p->segs[n];
        const pvr_vertex_t* v = p->lists[seg.list].buf + seg.first;
        for (int i = 0; i + 2 < seg.count; i += 3) {
            float x0 = v[i].x, x1 = x0, y0 = v[i].y, y1 = y0;
            for (int c = 1; c < 3; ++c) {
                if (v[i + c].x < x0) x0 = v[i + c].x;
                if (v[i + c].x > x1) x1 = v[i + c].x;
                if (v[i + c].y < y0) y0 = v[i + c].y;
                if (v[i + c].y > y1) y1 = v[i + c].y;
            }
            int tx0 = (int)x0 >> 5, tx1 = (int)x1 >> 5, ty0 = (int)y0 >> 5, ty1 = (int)y1 >> 5;
            if (tx1 < 0 || ty1 < 0 || tx0 >= tw || ty0 >= th) continue;
            {   // the part of it on the screen, by its box
                const float bw = x1 - x0, bh = y1 - y0;
                const float cw = fminf(x1, 640.0f) - fmaxf(x0, 0.0f), ch = fminf(y1, 480.0f) - fmaxf(y0, 0.0f);
                const float in = (bw > 0.0f && bh > 0.0f && cw > 0.0f && ch > 0.0f) ? (cw * ch) / (bw * bh) : 0.0f;
                s_area[seg.list] += in * 0.5f * fabsf((v[i + 1].x - v[i].x) * (v[i + 2].y - v[i].y) - (v[i + 2].x - v[i].x) * (v[i + 1].y - v[i].y));
            }
            if (tx0 < 0) tx0 = 0;
            if (ty0 < 0) ty0 = 0;
            if (tx1 >= tw) tx1 = tw - 1;
            if (ty1 >= th) ty1 = th - 1;
            for (int ty = ty0; ty <= ty1; ++ty)
                for (int tx = tx0; tx <= tx1; ++tx) ++s_bin[seg.list][ty * 40 + tx];
        }
    }
    int worstTile = 0, blocks = 0, bytes = 0;
    for (int l = 0; l < LIST_COUNT; ++l) {
        bytes += p->lists[l].count * 32;
        for (int t = 0; t < 40 * 15; ++t) {
            const int c = s_bin[l][t];
            if (c > worstTile) worstTile = c;
            if (c > 31) blocks += (c - 1) / 31;
        }
    }
    if (worstTile > s_worstTile) s_worstTile = worstTile;
    if (blocks > s_worstBlocks) s_worstBlocks = blocks;
    if (bytes > s_worstBytes) s_worstBytes = bytes;
    if (++s_frame >= 90) {
        printf("[BINS] fullest tile %d triangles (a bin holds 31), spare blocks needed %d, vertex data %d bytes\n",
               s_worstTile, s_worstBlocks, s_worstBytes);
        // what the chip has to fill, in screens: the see-through list is the dear one
        printf("[FILL]");
        for (int l = 0; l < LIST_COUNT; ++l) printf(" list %d: %d.%02d screens", l, (int)(s_area[l] / 307200.0f), (int)(s_area[l] / 3072.0f) % 100);
        putchar('\n');
        s_frame = s_worstTile = s_worstBlocks = s_worstBytes = 0;
    }
}
#endif

// Times the PVR ran out of spare bin blocks (interrupt). Shown by the performance meter.
static volatile uint32_t s_binsOutOfMemory = 0;
// Textures that could not be made for want of video memory (they draw plain white).
static uint32_t s_textureFailures = 0;
// Textures stored smaller than asked because video memory was short (a little soft).
static uint32_t s_textureShrunk = 0;
// Least video memory free right after a texture was made, since the last call (the [MEM]
// line samples once in a while and misses the low point inside a load).
static unsigned long s_vmLow = ~0ul;
// Most bytes of display list a frame has sent (what the chip's vertex buffer must hold).
static unsigned long s_vtxPeak = 0;
unsigned long dc_texture_low_kb(void) { unsigned long v = s_vmLow; s_vmLow = ~0ul; return v == ~0ul ? pvr_mem_available() / 1024 : v / 1024; }
static void BinsOutOfMemory(uint32_t, void*) { ++s_binsOutOfMemory; }

// Expand caller vertices into the internal 10-float layout. Scratch buffer is
// reused across calls (single-threaded).
static float* ExpandBatch(const float* src, int vertexCount, bool hasZW)
{
    static float* s_buf = nullptr;
    static int s_cap = 0;
    int need = vertexCount * 10;
    if (need > s_cap) {
        float* grown = (float*)realloc(s_buf, (size_t)need * sizeof(float));
        if (grown == nullptr) return nullptr;
        s_buf = grown;
        s_cap = need;
    }
    if (hasZW) {
        memcpy(s_buf, src, (size_t)need * sizeof(float));
        return s_buf;
    }
    for (int v = 0; v < vertexCount; ++v) {
        float* dst = s_buf + v * 10;
        const float* in = src + v * 8;   // x, y, u, v, r, g, b, a
        dst[0] = in[0];
        dst[1] = in[1];
        dst[2] = 0.0f;
        dst[3] = 1.0f;
        for (int i = 0; i < 6; ++i) dst[4 + i] = in[2 + i];
    }
    return s_buf;
}

// ---------------------------------------------------------------------------
// MarniDX lifecycle
// ---------------------------------------------------------------------------

static MarniDX::Impl* s_statsImpl = nullptr;
// Live textures and the video memory they hold, for the trace build's [MEM] line.
void dc_texture_stats(int* count, unsigned long* kb)
{
    *count = 0; *kb = 0;
    if (s_statsImpl == nullptr) return;
    unsigned long bytes = 0;
    for (MarniHandle h = 1; h < MARNI_MAX_TEXTURES; ++h) {
        const MarniDX::Impl::TexSlot& t = s_statsImpl->slots[h];
        if (t.ptr == nullptr) continue;
        ++*count;
        bytes += (unsigned long)t.pitch * t.rows * 2;
    }
    *kb = bytes / 1024;
}

// Trace: the textures no draw has used since they were made, by size and maker, and the
// most the frame's vertices have taken of the chip's vertex buffer.
void dc_texture_idle_trace(void)
{
    if (s_statsImpl == nullptr) return;
    struct { int w, h; void* from; int n; } kinds[16];
    int kindCount = 0;
    unsigned long bytes = 0;
    for (MarniHandle h = 1; h < MARNI_MAX_TEXTURES; ++h) {
        const MarniDX::Impl::TexSlot& t = s_statsImpl->slots[h];
        if (t.ptr == nullptr || t.drawn) continue;
        bytes += (unsigned long)t.pitch * t.rows * 2;
        int k = 0;
        for (; k < kindCount; ++k) if (kinds[k].w == t.w && kinds[k].h == t.h && kinds[k].from == t.from) break;
        if (k == kindCount && kindCount < 16) { kinds[k] = { t.w, t.h, t.from, 0 }; kindCount++; }
        if (k < kindCount) kinds[k].n++;
    }
    printf("[TEXIDLE] %lu KB never drawn:", bytes / 1024);
    for (int k = 0; k < kindCount; ++k) printf(" %dx%dx%d@%p", kinds[k].n, kinds[k].w, kinds[k].h, kinds[k].from);
#ifdef RE1_DC_TRACE
    printf("; files:");
    for (MarniHandle h = 1; h < MARNI_MAX_TEXTURES; ++h) {
        const MarniDX::Impl::TexSlot& t = s_statsImpl->slots[h];
        if (t.ptr != nullptr && !t.drawn) printf(" %u=%dx%d:%s", (unsigned)h, t.w, t.h, t.file);
    }
#endif
    printf("; %lu draws of a texture that is gone (last handle %u)", s_goneDraws, s_goneLast);
    printf("; vertex buffer %lu of %lu KB at most\n", (unsigned long)s_vtxPeak / 1024, (unsigned long)DC_VERTEX_BUF / 1024);
}

MarniDX::MarniDX() : m_pImpl(new Impl()) { s_statsImpl = m_pImpl; }
MarniDX::~MarniDX() { Destroy(); delete m_pImpl; m_pImpl = nullptr; }

BOOL MarniDX::Create(HWND, int, int, BOOL, int* outWidth, int* outHeight)
{
    Impl* p = m_pImpl;
    if (p == nullptr) return FALSE;

    // Translucent polygons are drawn in submission order (autosort off): the
    // depth value already carries the order.
    // SMOOTH EDGES: the picture is drawn 1280 wide and the scaler blends each pair of
    // columns into one. It cannot be switched while running (pvr_init owns the tile
    // layout), so the setting is read here, once. A test disc forces it with a line
    // holding FSAA in its input script.
    dc_fsaa = g_dcSet.edgeAA ? 1 : 0;
    {
        FILE* f = fopen("/cd/input.txt", "r");
        if (f != NULL) {
            char line[96];
            while (fgets(line, sizeof(line), f) != NULL) if (strstr(line, "FSAA") != NULL) dc_fsaa = 1;
            fclose(f);
        }
    }
    pvr_init_params_t params = {
        { PVR_BINSIZE_32, PVR_BINSIZE_0, PVR_BINSIZE_32, PVR_BINSIZE_0, PVR_BINSIZE_32 },
        DC_VERTEX_BUF,
        0,            // DMA
        dc_fsaa,      // FSAA
        1,            // autosort disabled
        // Spare bin blocks. A tile's bin holds 31 triangles of a list, and a character
        // puts 150 to 270 into one tile (measured: the [BINS] trace line, 12 to 38 spare
        // blocks a frame). With none to take, a console lost pieces of the models as they
        // moved; Flycast has no such limit. One spare set is 900 blocks (115 KB a buffer).
        1,
    };
    if (pvr_init(&params) < 0) {
        printf("[PVR] pvr_init failed\n");
        return FALSE;
    }
    // KOS only prints when the chip runs out of bin blocks; count it for the meter.
    asic_evt_set_handler(ASIC_EVT_PVR_OPB_OUTOFMEM, BinsOutOfMemory, NULL);
    // The one row width every strided texture shares: 320-wide images (CreateTexture).
    pvr_txr_set_stride(DC_TEX_STRIDE);
    // KOS turns on the vertical blend filter for every TV cable, which blurs
    // the whole picture on a real console. Off.
    PVR_SET(PVR_SCALER_CFG, 0x400 | (dc_fsaa ? 0x10000 : 0));
    // Punch-through alpha reference: a texel passes at alpha >= 0x80. The
    // textures on that list are ARGB1555, so alpha is all or nothing.
    PVR_SET(0x011c, 0x80);

    p->width  = SCREEN_W;
    p->height = SCREEN_H;
    p->ready  = true;

    // 1x1 opaque white, the fallback for solid-colour quads.
    const DWORD white = 0xFFFFFFFFu;
    p->whiteHandle = CreateTexture(1, 1, 32, &white, nullptr, nullptr);
    if (p->whiteHandle == MARNI_NULL_HANDLE) { p->ready = false; return FALSE; }

    if (outWidth)  *outWidth  = p->width;
    if (outHeight) *outHeight = p->height;
    return TRUE;
}

void MarniDX::Destroy()
{
    Impl* p = m_pImpl;
    if (p == nullptr || !p->ready) return;
    for (MarniHandle h = 1; h < MARNI_MAX_TEXTURES; ++h) {
        if (p->slots[h].ptr != nullptr) pvr_mem_free(p->slots[h].ptr);
        p->slots[h] = Impl::TexSlot();
    }
    p->whiteHandle = MARNI_NULL_HANDLE;
    p->fontHandle  = MARNI_NULL_HANDLE;
    p->ready = false;
    pvr_shutdown();
}

BOOL MarniDX::IsReady() const
{
    return (m_pImpl != nullptr && m_pImpl->ready) ? TRUE : FALSE;
}

void MarniDX::GetBackBufferSize(DWORD* outWidth, DWORD* outHeight) const
{
    Impl* p = m_pImpl;
    if (outWidth)  *outWidth  = (p != nullptr) ? (DWORD)p->width : 0;
    if (outHeight) *outHeight = (p != nullptr) ? (DWORD)p->height : 0;
}

int MarniDX::ChangeDisplayMode(DWORD, DWORD, BOOL) { return 1; }

int MarniDX::HandleWindowMessage(HWND, UINT, WPARAM, LPARAM) { return 1; }

unsigned int MarniDX::QueryVideoMemory(BOOL) const
{
    return 8u * 1024u * 1024u;
}

void MarniDX::EnumerateDisplayModes(DisplayModeInfo* outModes, int maxModes,
                                    int* outCount)
{
    int count = 0;
    if (outModes != nullptr && maxModes > 0) {
        outModes[0].dwWidth       = SCREEN_W;
        outModes[0].dwHeight      = SCREEN_H;
        outModes[0].dwBPP         = 16;
        outModes[0].dwRefreshRate = 60;
        outModes[0].dwFlags       = 0;
        count = 1;
    }
    if (outCount) *outCount = count;
}

void MarniDX::EnumerateAdapters(D3DRendererInfo* outRenderers, int max,
                                int* outCount)
{
    int count = 0;
    if (outRenderers != nullptr && max > 0) {
        strncpy(outRenderers[0].name, "PowerVR2", sizeof(outRenderers[0].name) - 1);
        outRenderers[0].name[sizeof(outRenderers[0].name) - 1] = '\0';
        outRenderers[0].flags = 0;
        count = 1;
    }
    if (outCount) *outCount = count;
}

void MarniDX::Clear(float r, float g, float b, float)
{
    Impl* p = m_pImpl;
    if (p == nullptr || !p->ready) return;
    pvr_set_bg_color(r, g, b);
    p->ResetFrame();
}

// The performance meter (Dreamcast Options): bars across the top of the picture,
// 4 pixels a millisecond, ticks at 16.7 / 33.3 / 50 ms (60 / 30 / 20 fps).
//   row 1  frame time, Present to Present: green < 16.7 ms, yellow < 33.4, red beyond
//   row 2  the game's own work in its main loop (the wait for the PVR taken off)   white
//   row 3  the sound mixer since the last frame                                      grey
static void DrawMeter(MarniDX* dx)
{
    static uint64_t last = 0;
    const uint64_t now = timer_us_gettime64();
    const uint32_t frame = last ? (uint32_t)(now - last) : 0;
    last = now;
    const uint32_t loop = dc_meter_loop_us, wait = dc_meter_wait_us;
    const uint32_t work = loop > wait ? loop - wait : 0;
    const uint32_t mix = dc_meter_mix_us;
    dc_meter_mix_us = 0;

    const uint32_t frameColor = frame < 16700 ? 0xFF00DC00u : frame < 33400 ? 0xFFF0DC00u : 0xFFF00000u;
    const struct { uint32_t us, color; } rows[3] = { { frame, frameColor }, { work, 0xFFFFFFFFu }, { mix, 0xFFA0A0A0u } };
    dx->DrawRect(0, 24, 640, 22, 0xFF000000u);
    for (int r = 0; r < 3; r++) {
        int len = (int)(rows[r].us / 250);
        if (len > 640) len = 640;
        if (len > 0) dx->DrawRect(0, 26 + r * 7, len, 5, rows[r].color);
    }
    for (int t = 1; t <= 3; t++) dx->DrawRect(t * 67 - 1, 24, 1, 22, 0xFFFFFFFFu);

    // The same in figures, averaged over half a second so a camera can read them:
    // pictures a second, the game's work a frame, and the slowest frame of the stretch.
    static uint32_t sumFrame = 0, sumWork = 0, worst = 0, count = 0;
    static char line[64] = "";
    if (frame != 0 && frame < 1000000) {
        sumFrame += frame; sumWork += work; count++;
        if (frame > worst) worst = frame;
    }
    if (sumFrame >= 500000 && count > 0) {
        const uint32_t fps10 = (uint32_t)((uint64_t)count * 10000000u / sumFrame);
        const uint32_t work10 = sumWork / count / 100, worst10 = worst / 100;
        // The line holds 39 characters. VM is the video memory left, in KB.
        snprintf(line, sizeof(line), "FPS %lu.%lu WORK %lu.%lu WORST %lu.%lu VM %lu",
                 (unsigned long)(fps10 / 10), (unsigned long)(fps10 % 10),
                 (unsigned long)(work10 / 10), (unsigned long)(work10 % 10),
                 (unsigned long)(worst10 / 10), (unsigned long)(worst10 % 10),
                 (unsigned long)(pvr_mem_available() / 1024));
        // Only when it has happened: textures that found no video memory (drawn white),
        // and the chip dropping triangles for want of bin blocks.
        if (s_textureFailures != 0 || s_textureShrunk != 0 || s_goneDraws != 0) {
            // NO TEX: textures that could not be made. SMALL: made at a reduced size.
            // GONE: draws of a texture that had been freed.
            snprintf(line, sizeof(line), "VM %lu  NO TEX %lu  SMALL %lu  GONE %lu",
                     (unsigned long)(pvr_mem_available() / 1024), (unsigned long)s_textureFailures,
                     (unsigned long)s_textureShrunk, s_goneDraws);
        }
        sumFrame = sumWork = worst = count = 0;
    }
    if (line[0] != 0) dc_meter_text(0, line);

    // Sound, since the game started: GAP breaks in a streamed sound / the longest, in ms;
    // DRY refills too late to keep the chip's buffer from running out / the longest wait, in ms
    char snd[64];
    snprintf(snd, sizeof(snd), "SND GAP %lu/%lu DRY %lu/%lu",
             (unsigned long)dc_snd_gaps, (unsigned long)dc_snd_gap_max_ms,
             (unsigned long)dc_snd_under, (unsigned long)dc_snd_wait_max_ms);
    dc_meter_text(1, snd);
    // Sound RAM, since the game started: XFER stream refills that took over 100 ms to land / the
    // longest, in ms; UP sound copied in, in KB / the longest copy, in ms; EV stored sounds thrown
    // out to make room / sounds that found none; C or F = SOUND LOADING careful or fast
    snprintf(snd, sizeof(snd), "XFER %u/%u UP %lu/%lu EV %lu/%lu %c",
             kos_stream_dma_slow, kos_stream_dma_max_ms,
             (unsigned long)(dc_snd_up_bytes / 1024), (unsigned long)dc_snd_up_max_ms,
             (unsigned long)dc_snd_evicted, (unsigned long)dc_snd_no_room, dc_snd_careful ? 'C' : 'F');
    dc_meter_text(2, snd);
}

// Frame pacing (trace builds): the game draws every tick it runs, so an animation is only as
// smooth as the frames are even. Once a second: frames shown, how many took longer than a 30 Hz
// frame (a hitch you can see), the worst, and how many characters were drawn a frame on average.
int dc_pace_entities = 0;
extern volatile uint32_t dc_atmos_us;
static void PaceTrace(void)
{
#ifdef RE1_DC_TRACE
    static uint64_t last = 0, since = 0;
    static uint32_t frames = 0, late = 0, hitch = 0, worst = 0, ents = 0, lateWork = 0, lateWait = 0, atmos = 0;
    atmos += dc_atmos_us;
    static uint32_t workSum = 0;
    workSum += dc_meter_loop_us > dc_meter_wait_us ? dc_meter_loop_us - dc_meter_wait_us : 0;
    const uint64_t now = timer_us_gettime64();
    if (last != 0) {
        const uint32_t d = (uint32_t)(now - last);
        frames++;
        if (d > 34500) {
            late++;
            // the game's own work, or the wait for the graphics chip's last frame
            const uint32_t work = dc_meter_loop_us > dc_meter_wait_us ? dc_meter_loop_us - dc_meter_wait_us : 0;
            if (work > dc_meter_wait_us) lateWork++; else lateWait++;
        }
        if (d > 45000) hitch++;
        if (d > worst) worst = d;
    }
    ents += (uint32_t)dc_pace_entities;
    last = now;
    if (since == 0) since = now;
    if (now - since >= 1000000 && frames > 0) {
        printf("[PACE] %lu frames, %lu late (%lu work, %lu chip), %lu over 45 ms, worst %lu.%lu ms, %lu.%lu characters, atmosphere %lu us, work %lu us\n",
               (unsigned long)frames, (unsigned long)late, (unsigned long)lateWork, (unsigned long)lateWait,
               (unsigned long)hitch, (unsigned long)(worst / 1000), (unsigned long)(worst / 100 % 10),
               (unsigned long)(ents / frames), (unsigned long)(ents * 10 / frames % 10), (unsigned long)(atmos / frames), (unsigned long)(workSum / frames));
        since = now; frames = late = hitch = worst = ents = lateWork = lateWait = atmos = workSum = 0;
    }
#endif
    dc_pace_entities = 0;
    dc_atmos_us = 0;
}

void MarniDX::Present()
{
    Impl* p = m_pImpl;
    if (p == nullptr || !p->ready) return;
    PaceTrace();

    s_zoomOff = true;
    if (g_dcSet.meter) DrawMeter(this);
    dc_subs_draw();
    dc_notice_draw();
    s_zoomOff = false;
    AssignDepth(p);
#ifdef RE1_DC_TRACE
    TraceTileBins(p);
#endif

    {
        unsigned long sent = 0;
        for (int i = 0; i < LIST_COUNT; ++i) sent += (unsigned long)p->lists[i].count * 32;
        if (sent > s_vtxPeak) s_vtxPeak = sent;
    }
    const uint64_t waitStart = timer_us_gettime64();
    pvr_wait_ready();
    dc_meter_wait_us = (uint32_t)(timer_us_gettime64() - waitStart);

    for (int i = 0; i < p->freeNowCount; ++i) pvr_mem_free(p->freeNow[i]);
    memcpy(p->freeNow, p->freeNext, sizeof(pvr_ptr_t) * p->freeNextCount);
    p->freeNowCount = p->freeNextCount;
    p->freeNextCount = 0;

    pvr_scene_begin();

    pvr_list_begin(PVR_LIST_OP_POLY);
    if (p->lists[LIST_OP].count > 0) {
        pvr_prim(p->lists[LIST_OP].buf, (size_t)p->lists[LIST_OP].count * 32);
    }
    pvr_list_finish();

    // KOS takes the lists in this order: opaque, translucent, punch-through.
    pvr_list_begin(PVR_LIST_TR_POLY);
    if (p->lists[LIST_TR].count > 0) {
        pvr_prim(p->lists[LIST_TR].buf, (size_t)p->lists[LIST_TR].count * 32);
    }
    pvr_list_finish();

    pvr_list_begin(PVR_LIST_PT_POLY);
    if (p->lists[LIST_PT].count > 0) {
        pvr_prim(p->lists[LIST_PT].buf, (size_t)p->lists[LIST_PT].count * 32);
    }
    pvr_list_finish();

    pvr_scene_finish();

    p->ResetFrame();
}

// ---------------------------------------------------------------------------
// Textures
// ---------------------------------------------------------------------------

static int NextPow2(int v)
{
    int p = 8;
    while (p < v) p <<= 1;
    return p;
}

// Port-added fast formats (camera changes rebuild a room background and its mask page every
// time; through 32-bit RGBA that cost ~90 ms a cut on the console):
//   bpp 16 = PlayStation 15-bit colour as the TIMs store it (r in the low bits), opaque
//   bpp 8  = palette indices, the palette given beforehand by dc_texture_palette (PlayStation
//            colours; 0x0000 exactly is see-through, the GPU's rule, as LoadEffectTextureSheet)
// They make the same texels the 32-bit road made from the same picture.
static const uint16_t* s_nextPalette;

void dc_texture_palette(const uint16_t* ps1Palette)
{
    s_nextPalette = ps1Palette;
}

// 5-bit channel -> what the 32-bit road gave it: (c * 255 / 31) >> 2 for green's 6 bits.
static const uint8_t kG6[32] = {
    0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30,
    32, 34, 37, 39, 41, 43, 45, 47, 49, 51, 53, 55, 57, 59, 61, 63 };

static inline uint16_t Ps1To565(uint16_t p)
{
    return (uint16_t)(((p & 31) << 11) | (kG6[(p >> 5) & 31] << 5) | ((p >> 10) & 31));
}

static inline uint16_t Ps1To1555(uint16_t p)
{
    return p == 0 ? 0 : (uint16_t)(0x8000 | ((p & 31) << 10) | (p & 0x3E0) | ((p >> 10) & 31));
}

// Pad a w x h image in dst (rows potW apart) out to potW x potH with its edge texels.
static void PadEdges(uint16_t* dst, int w, int h, int potW, int potH)
{
    if (w < potW) {
        for (int y = 0; y < h; ++y) {
            uint16_t* row = dst + (size_t)y * potW;
            const uint16_t edge = row[w - 1];
            for (int x = w; x < potW; ++x) row[x] = edge;
        }
    }
    for (int y = h; y < potH; ++y) memcpy(dst + (size_t)y * potW, dst + (size_t)(h - 1) * potW, (size_t)potW * 2);
}

static int ConvertFast(const unsigned char* src, int w, int h, int bpp, uint16_t* dst, int potW, int potH)
{
    if (bpp == 16) {
        const uint16_t* s = (const uint16_t*)src;
        for (int y = 0; y < h; ++y) {
            uint16_t* row = dst + (size_t)y * potW;
            const uint16_t* in = s + (size_t)y * w;
            for (int x = 0; x < w; ++x) row[x] = Ps1To565(in[x]);
        }
        PadEdges(dst, w, h, potW, potH);
        return PVR_TXRFMT_RGB565;
    }
    // bpp 8
    uint16_t pal[256];
    bool clear[256];
    for (int c = 0; c < 256; ++c) {
        const uint16_t p = s_nextPalette != nullptr ? s_nextPalette[c] : (uint16_t)0x7FFF;
        clear[c] = (p == 0);
        pal[c] = p;
    }
    bool anyClear = false;
    for (int i = 0; i < w * h && !anyClear; ++i) anyClear = clear[src[i]];
    for (int c = 0; c < 256; ++c) pal[c] = anyClear ? Ps1To1555(pal[c]) : Ps1To565(pal[c]);
    for (int y = 0; y < h; ++y) {
        uint16_t* row = dst + (size_t)y * potW;
        const unsigned char* in = src + (size_t)y * w;
        for (int x = 0; x < w; ++x) row[x] = pal[in[x]];
    }
    PadEdges(dst, w, h, potW, potH);
    if (anyClear) {
        // the same see-through neighbour colouring as ConvertPixels (PICTURE SMOOTHING)
        for (int y = 0; y < h; ++y) {
            uint16_t* row = dst + (size_t)y * potW;
            for (int x = 0; x < w; ++x) {
                if (row[x] & 0x8000) continue;
                uint16_t n = 0;
                if (x > 0 && (row[x - 1] & 0x8000)) n = row[x - 1];
                else if (x + 1 < w && (row[x + 1] & 0x8000)) n = row[x + 1];
                else if (y > 0 && (row[x - potW] & 0x8000)) n = row[x - potW];
                else if (y + 1 < h && (row[x + potW] & 0x8000)) n = row[x + potW];
                if (n) row[x] = (uint16_t)(n & 0x7FFF);
            }
        }
        return PVR_TXRFMT_ARGB1555;
    }
    return PVR_TXRFMT_RGB565;
}

// Convert host pixels (32-bit RGBA, r in the lowest byte, or 24-bit BGR) into
// a 16-bit PVR image padded to potW x potH. The padding repeats the edge
// texels so bilinear sampling at the border stays clean. Returns the format.
static int ConvertPixels(const unsigned char* src, int w, int h, int bpp,
                         uint16_t* dst, int potW, int potH)
{
    bool anyTransparent = false, anyPartial = false;
    if (bpp == 32) {
        for (int i = 0; i < w * h; ++i) {
            unsigned char a = src[i * 4 + 3];
            if (a != 0xFF) {
                anyTransparent = true;
                if (a != 0) { anyPartial = true; break; }
            }
        }
    }
    int fmt = anyPartial ? PVR_TXRFMT_ARGB4444
            : anyTransparent ? PVR_TXRFMT_ARGB1555 : PVR_TXRFMT_RGB565;

    for (int y = 0; y < potH; ++y) {
        int sy = (y < h) ? y : h - 1;
        for (int x = 0; x < potW; ++x) {
            int sx = (x < w) ? x : w - 1;
            unsigned r, g, b, a;
            if (bpp == 32) {
                const unsigned char* s = src + ((size_t)sy * w + sx) * 4;
                r = s[0]; g = s[1]; b = s[2]; a = s[3];
            } else {
                const unsigned char* s = src + ((size_t)sy * w + sx) * 3;
                b = s[0]; g = s[1]; r = s[2]; a = 0xFF;
            }
            uint16_t px;
            if (fmt == PVR_TXRFMT_ARGB4444) {
                px = (uint16_t)(((a >> 4) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4));
            } else if (fmt == PVR_TXRFMT_ARGB1555) {
                px = (uint16_t)(((a >> 7) << 15) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
            } else {
                px = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
            }
            dst[(size_t)y * potW + x] = px;
        }
    }
    // A see-through texel next to a solid one takes its neighbour's colour (and stays
    // see-through). Unfiltered it is never shown. With PICTURE SMOOTHING the filter blends it
    // into the solid texel beside it, and the black it would otherwise hold draws a dark,
    // stepped outline around every room mask cut from the background.
    if (fmt == PVR_TXRFMT_ARGB1555) {
        for (int y = 0; y < h; ++y) {
            uint16_t* row = dst + (size_t)y * potW;
            for (int x = 0; x < w; ++x) {
                if (row[x] & 0x8000) continue;
                uint16_t n = 0;
                if (x > 0 && (row[x - 1] & 0x8000)) n = row[x - 1];
                else if (x + 1 < w && (row[x + 1] & 0x8000)) n = row[x + 1];
                else if (y > 0 && (row[x - potW] & 0x8000)) n = row[x - potW];
                else if (y + 1 < h && (row[x + potW] & 0x8000)) n = row[x + potW];
                if (n) row[x] = (uint16_t)(n & 0x7FFF);
            }
        }
    }
    return fmt;
}

// Keep every (1 << shift)-th texel of a potW x potH image each way, in place.
static void ShrinkImage(uint16_t* img, int potW, int potH, int shift)
{
    const int w = potW >> shift, h = potH >> shift;
    for (int y = 0; y < h; ++y) {
        const uint16_t* src = img + (size_t)(y << shift) * potW;
        uint16_t* dst = img + (size_t)y * w;
        for (int x = 0; x < w; ++x) dst[x] = src[x << shift];
    }
}

// Twiddled textures. The chip reads a texture fastest in its own order, where the texels of every
// 2x2 block (and of every block of blocks) sit together; the row-by-row order this file normally
// uses keeps memory (CreateTexture's trimmed rows and 352-texel stride) but makes a smoothed
// (bilinear) read fetch from two rows at once. Smoothed backgrounds at SMOOTH EDGES' 1280 columns
// held a room at 20 frames a second on a console (Brian, disc 9, the 2F dining room). So what is
// drawn smoothed is stored twiddled: the room picture and its masks while PICTURE SMOOTHING is on,
// everything at ALL, and ATMOSPHERE's glows always (dc_tex_twiddle_next, set by the caller).
int dc_tex_twiddle_next = 0;
static uint32_t s_twid[1024];
static inline uint32_t TwidBits(uint32_t v)
{
    uint32_t r = 0;
    for (int b = 0; b < 10; ++b) r |= ((v >> b) & 1u) << (2 * b);
    return r;
}
// Where texel (x, y) of a w x h (powers of two) texture sits in twiddled order: a run of min x min
// squares, each twiddled, y in the even bits and x in the odd ones (KOS pvr_txr_load_ex's order).
static inline size_t TwidIndex(int x, int y, int w, int h)
{
    const int m = w < h ? w : h, mask = m - 1;
    return (size_t)((s_twid[x & mask] << 1) | s_twid[y & mask]) + (size_t)(x / m + y / m) * m * m;
}
// A column's part and a row's part of every index, worked out once: the inner loop is a load, a
// table read and a store (no division - the SH4 has none in hardware - and no bit shuffling), so a
// room picture twiddles in a few milliseconds.
static void Twiddle(const uint16_t* in, uint16_t* out, int w, int h)
{
    if (s_twid[1] == 0) for (uint32_t i = 0; i < 1024; ++i) s_twid[i] = TwidBits(i);
    static uint32_t col[1024];
    const int m = w < h ? w : h, mask = m - 1;
    int lg = 0;
    while ((1 << lg) < m) ++lg;
    const uint32_t square = (uint32_t)m * (uint32_t)m;
    for (int x = 0; x < w; ++x) col[x] = (s_twid[x & mask] << 1) + (uint32_t)(x >> lg) * square;
    for (int y = 0; y < h; ++y) {
        uint16_t* dst = out + s_twid[y & mask] + (uint32_t)(y >> lg) * square;
        const uint16_t* src = in + (size_t)y * w;
        for (int x = 0; x < w; ++x) dst[col[x]] = src[x];
    }
}

void dc_load_breath(void);      // platform/dreamcast/platform.cpp
void* dc_tex_maker = nullptr;   // trace: MarniCreateTexture's caller, for the texture being made

// Video memory for `bytes`, letting parked frees go first when short (see CreateTexture).
static pvr_ptr_t AllocVram(MarniDX::Impl* p, size_t bytes)
{
    pvr_ptr_t vram = pvr_mem_malloc(bytes);
    if (vram == nullptr && p->freeNowCount + p->freeNextCount > 0) {
        pvr_wait_ready();
        for (int i = 0; i < p->freeNowCount; ++i) pvr_mem_free(p->freeNow[i]);
        p->freeNowCount = 0;
        vram = pvr_mem_malloc(bytes);
        if (vram == nullptr && p->freeNextCount > 0) {
            for (int i = 0; i < p->freeNextCount; ++i) pvr_mem_free(p->freeNext[i]);
            p->freeNextCount = 0;
            vram = pvr_mem_malloc(bytes);
        }
    }
    return vram;
}

// SHARP PICTURES: the armed VQ texture goes up for this w x h picture as it is (dc_sharp.cpp). The
// slot keeps the game's size, so every draw's coordinates stay the game's; `up` scales them to
// the texture. No video memory: the game's own picture is made instead.
static MarniHandle CreateSharp(MarniDX::Impl* p, int width, int height)
{
    const DcSharpTexture& t = dc_sharp_next;
    MarniHandle handle = MARNI_NULL_HANDLE;
    for (MarniHandle h = 1; h < MARNI_MAX_TEXTURES; ++h) {
        if (p->slots[h].ptr == nullptr) { handle = h; break; }
    }
    if (handle == MARNI_NULL_HANDLE) return MARNI_NULL_HANDLE;
    pvr_ptr_t vram = AllocVram(p, (size_t)t.size);
    if (vram == nullptr) {
        printf("[PVR] no video memory for a sharp %dx%d picture (%lu free): the game's own instead\n",
               t.texW, t.texH, (unsigned long)pvr_mem_available());
        return MARNI_NULL_HANDLE;
    }
    { const unsigned long left = pvr_mem_available(); if (left < s_vmLow) s_vmLow = left; }
    pvr_txr_load(t.data, vram, (uint32_t)t.size);
    MarniDX::Impl::TexSlot& s = p->slots[handle];
    s = MarniDX::Impl::TexSlot();
    s.ptr = vram;
    s.w = width;
    s.h = height;
    s.potW = t.texW;
    s.potH = t.texH;
    s.pitch = t.texW;
    s.rows = t.size / (2 * t.texW);    // what it holds, for the memory lists (pitch x rows x 2 bytes)
    s.fmt = t.alpha ? PVR_TXRFMT_ARGB1555 : PVR_TXRFMT_RGB565;
    s.vq = true;
    s.twiddled = true;
    s.up = t.scale;
    s.smooth = t.smooth != 0;
    s.from = __builtin_return_address(0);
    dc_tex_maker = nullptr;
#ifdef RE1_DC_TRACE
    printf("[TEX] + %u %dx%d sharp %dx%d (%d bytes)\n", (unsigned)handle, width, height, t.texW, t.texH, t.size);
#endif
    return handle;
}

MarniHandle MarniDX::CreateTexture(int width, int height, int bpp,
                                   const void* pixelData,
                                   int* outWidth, int* outHeight)
{
    Impl* p = m_pImpl;
    dc_load_breath();
    if (p == nullptr || width <= 0 || height <= 0 || pixelData == nullptr) {
        return MARNI_NULL_HANDLE;
    }
    if (dc_sharp_next.data == nullptr) dc_sharp_from_file(pixelData, width, height);
    if (dc_sharp_next.data != nullptr && width == dc_sharp_next.w && height == dc_sharp_next.h) {
        const MarniHandle sharp = CreateSharp(p, width, height);
        dc_sharp_disarm();
        if (sharp != MARNI_NULL_HANDLE) {
            dc_tex_twiddle_next = 0;
            s_nextPalette = nullptr;
            if (outWidth)  *outWidth  = width;
            if (outHeight) *outHeight = height;
            return sharp;
        }
    }
    if (bpp != 32 && bpp != 24 && bpp != 16 && bpp != 8) return MARNI_NULL_HANDLE;

    int potW = NextPow2(width), potH = NextPow2(height);
    if (potW > 1024 || potH > 1024) {
        printf("[PVR] texture %dx%d is too large\n", width, height);
        return MARNI_NULL_HANDLE;
    }

    MarniHandle handle = MARNI_NULL_HANDLE;
    for (MarniHandle h = 1; h < MARNI_MAX_TEXTURES; ++h) {
        if (p->slots[h].ptr == nullptr) { handle = h; break; }
    }
    if (handle == MARNI_NULL_HANDLE) return MARNI_NULL_HANDLE;

    // Video memory holds only what can be sampled: the image's rows and DC_TEX_SPARE_ROWS
    // more (edge copies for smoothing at the bottom edge and a sprite that grazes it; draws
    // never reach further, and the chip clamps at the power-of-two size it is told), and a
    // 320-wide image (room backgrounds, title and menu pictures) in rows of DC_TEX_STRIDE
    // texels instead of 512. A background went from 256 KB to 170 KB, the weapon effect
    // sheets from 360 KB to 275 KB.
    // twiddled: the whole power-of-two square layout (see Twiddle)
    const bool twiddle = dc_tex_twiddle_next != 0 || g_dcSet.smooth >= 2;
    dc_tex_twiddle_next = 0;
    int pitch = potW, rows = potH;
    if (!twiddle && width == 320 && potW == 512) pitch = DC_TEX_STRIDE;
    if (!twiddle && height + DC_TEX_SPARE_ROWS < potH) rows = height + DC_TEX_SPARE_ROWS;
    size_t bytes = (size_t)pitch * rows * 2;
    uint16_t* converted = (uint16_t*)memalign(32, (size_t)potW * potH * 2);
    if (converted == nullptr) return MARNI_NULL_HANDLE;

    pvr_ptr_t vram = pvr_mem_malloc(bytes);
    if (vram == nullptr && p->freeNowCount + p->freeNextCount > 0) {
        // Short of video memory with freed textures still parked (a room load
        // frees and creates dozens with no frame presented in between). Let
        // the frame in flight finish, release them now, and try again. The
        // ones a collected draw may still use stay parked.
        pvr_wait_ready();
        for (int i = 0; i < p->freeNowCount; ++i) pvr_mem_free(p->freeNow[i]);
        p->freeNowCount = 0;
        vram = pvr_mem_malloc(bytes);
        if (vram == nullptr && p->freeNextCount > 0) {
            // Those released since the last frame too, even with draws of this frame
            // collected. They were kept back in case one of those draws still used them,
            // and that left a load running beside the picture (a door, the status screen)
            // with the old room's textures parked and none to be had: the new ones failed
            // and drew white for good, on a console with SMOOTH EDGES on (465 KB less
            // video memory). At worst a draw of this one frame shows the wrong texels.
            for (int i = 0; i < p->freeNextCount; ++i) pvr_mem_free(p->freeNext[i]);
            p->freeNextCount = 0;
            vram = pvr_mem_malloc(bytes);
        }
    }
    // Still none: store it at half the size each way (a quarter of the memory), or a quarter.
    // A texture a little soft is a small thing; one that is missing is a white model.
    // (Shrunk ones keep the plain power-of-two layout.)
    int shift = 0;
    if (vram == nullptr) { pitch = potW; rows = potH; bytes = (size_t)potW * potH * 2; }
    while (vram == nullptr && shift < 2 && (potW >> (shift + 1)) >= 8 && (potH >> (shift + 1)) >= 8) {
        ++shift;
        vram = pvr_mem_malloc(bytes >> (2 * shift));
    }
    if (vram != nullptr && shift != 0) {
        ++s_textureShrunk;
        printf("[PVR] short of video memory: a %dx%d texture stored at 1/%d size (%lu free)\n",
               potW, potH, 1 << shift, (unsigned long)pvr_mem_available());
    }
    if (vram == nullptr) {
        ++s_textureFailures;
        printf("[PVR] out of video memory for a %dx%d texture (%lu free)\n",
               potW, potH, (unsigned long)pvr_mem_available());
#ifdef RE1_DC_TRACE
        // What is holding the memory: live textures by size, once per shortage.
        static bool s_listed = false;
        if (!s_listed) {
            s_listed = true;
            struct { int w, h, pw, ph, n; } kinds[24];
            int kindCount = 0;
            unsigned long total = 0;
            for (MarniHandle h = 1; h < MARNI_MAX_TEXTURES; ++h) {
                const Impl::TexSlot& t = p->slots[h];
                if (t.ptr == nullptr) continue;
                total += (unsigned long)t.pitch * t.rows * 2;
                int k = 0;
                for (; k < kindCount; ++k) if (kinds[k].w == t.w && kinds[k].h == t.h) break;
                if (k == kindCount && kindCount < 24) { kinds[k] = { t.w, t.h, t.potW, t.potH, 0 }; kindCount++; }
                if (k < kindCount) kinds[k].n++;
            }
            for (int k = 0; k < kindCount; ++k) {
                printf("[PVR]   %3d x %dx%d (stored %dx%d) = %lu KB\n", kinds[k].n, kinds[k].w, kinds[k].h,
                       kinds[k].pw, kinds[k].ph, (unsigned long)kinds[k].n * kinds[k].pw * kinds[k].ph * 2 / 1024);
            }
            printf("[PVR]   textures hold %lu KB, %d waiting to be freed\n", total / 1024,
                   p->freeNowCount + p->freeNextCount);
        }
#endif
        free(converted);
        return MARNI_NULL_HANDLE;
    }

    { const unsigned long left = pvr_mem_available(); if (left < s_vmLow) s_vmLow = left; }
    int fmt = (bpp == 16 || bpp == 8)
        ? ConvertFast((const unsigned char*)pixelData, width, height, bpp, converted, pitch, rows)
        : ConvertPixels((const unsigned char*)pixelData, width, height, bpp, converted, pitch, rows);
    s_nextPalette = nullptr;
    uint32_t traceHash = 2166136261u;
#ifdef RE1_DC_TRACE
    for (size_t i = 0; i < bytes / 2; ++i) traceHash = (traceHash ^ converted[i]) * 16777619u;
#endif
    (void)traceHash;
    if (shift != 0) {
        ShrinkImage(converted, potW, potH, shift);
        potW >>= shift;
        potH >>= shift;
        pitch = potW;
        rows = potH;
        bytes >>= 2 * shift;
    }
    if (twiddle) {
        uint16_t* tw = (uint16_t*)memalign(32, (size_t)potW * potH * 2);
        if (tw != nullptr) {
            Twiddle(converted, tw, potW, potH);
            free(converted);
            converted = tw;
        }
    }
    pvr_txr_load(converted, vram, bytes);
    free(converted);

    Impl::TexSlot& s = p->slots[handle];
    s.ptr = vram;
    s.w = width;
    s.h = height;
    s.potW = potW;
    s.potH = potH;
    s.pitch = pitch;
    s.rows = rows;
    s.shift = shift;
    s.fmt = fmt;
    s.twiddled = twiddle && pitch == potW && rows == potH;
    s.drawn = false;
    s.from = dc_tex_maker != nullptr ? dc_tex_maker : __builtin_return_address(0);
#ifdef RE1_DC_TRACE
    { extern char dc_tex_file[16]; memcpy(s.file, dc_tex_file, sizeof(s.file)); }
#endif
    dc_tex_maker = nullptr;
#ifdef RE1_DC_TRACE
    printf("[TEX] + %u %dx%d from %p hash %08lx\n", (unsigned)handle, width, height, s.from, (unsigned long)traceHash);
#endif

    if (outWidth)  *outWidth  = width;
    if (outHeight) *outHeight = height;
    return handle;
}

// The knock-out twin of a model texture (MarniSystem.cpp, VTable_CreateTextureHandle): the
// same image with the texels marked in `mask` (one bit a texel, row by row, w x h) made
// see-through. The PC builds one beside every texture that has such texels, and only the
// glass display cases ever draw it; that was up to 900 KB of video memory held for nothing,
// and on a console the textures made after them (enemies, items) then found none and drew
// white. Here the twin is made from the texture's own copy in video memory, the first time
// a draw asks for it.
MarniHandle dc_texture_knock_twin(MarniHandle src, const unsigned char* mask)
{
    MarniDX::Impl* p = s_statsImpl;
    if (p == nullptr || mask == nullptr || src == MARNI_NULL_HANDLE || src >= MARNI_MAX_TEXTURES) return MARNI_NULL_HANDLE;
    if (p->slots[src].ptr == nullptr || p->slots[src].vq) return MARNI_NULL_HANDLE;
    const MarniDX::Impl::TexSlot from = p->slots[src];

    MarniHandle handle = MARNI_NULL_HANDLE;
    for (MarniHandle h = 1; h < MARNI_MAX_TEXTURES; ++h) {
        if (p->slots[h].ptr == nullptr) { handle = h; break; }
    }
    if (handle == MARNI_NULL_HANDLE) return MARNI_NULL_HANDLE;

    const size_t bytes = (size_t)from.pitch * from.rows * 2;
    uint16_t* converted = (uint16_t*)memalign(32, bytes);
    if (converted == nullptr) return MARNI_NULL_HANDLE;
    pvr_ptr_t vram = pvr_mem_malloc(bytes);
    if (vram == nullptr) {
        ++s_textureFailures;
        printf("[PVR] out of video memory for a %dx%d twin (%lu free)\n", from.potW, from.potH,
               (unsigned long)pvr_mem_available());
        free(converted);
        return MARNI_NULL_HANDLE;
    }
    { const unsigned long left = pvr_mem_available(); if (left < s_vmLow) s_vmLow = left; }

    const uint16_t* in = (const uint16_t*)from.ptr;
    if (from.twiddled && s_twid[1] == 0) for (uint32_t i = 0; i < 1024; ++i) s_twid[i] = TwidBits(i);
    for (int y = 0; y < from.rows; ++y) {
        for (int x = 0; x < from.pitch; ++x) {
            const size_t at = from.twiddled ? TwidIndex(x, y, from.pitch, from.rows) : (size_t)y * from.pitch + x;
            uint16_t px = in[at];
            bool cut = false;
            const int fx = x << from.shift, fy = y << from.shift;
            if (fx < from.w && fy < from.h) {
                const size_t bit = (size_t)fy * from.w + fx;
                cut = (mask[bit >> 3] >> (bit & 7)) & 1;
            }
            if (from.fmt == PVR_TXRFMT_RGB565) {
                px = (uint16_t)(0x8000 | ((px >> 1) & 0x7FE0) | (px & 0x001F));
                if (cut) px &= 0x7FFF;
            } else if (from.fmt == PVR_TXRFMT_ARGB1555) {
                if (cut) px &= 0x7FFF;
            } else {
                if (cut) px &= 0x0FFF;
            }
            converted[at] = px;
        }
    }
    pvr_txr_load(converted, vram, bytes);
    free(converted);

    MarniDX::Impl::TexSlot& s = p->slots[handle];
    s = from;
    s.ptr = vram;
    s.fmt = (from.fmt == PVR_TXRFMT_RGB565) ? PVR_TXRFMT_ARGB1555 : from.fmt;
    s.drawn = false;
    s.from = __builtin_return_address(0);
#ifdef RE1_DC_TRACE
    printf("[TEX] + %u %dx%d from %p hash 0 (twin of %u)\n", (unsigned)handle, from.w, from.h, s.from, (unsigned)src);
#endif
    return handle;
}

// Raw drawing inside a scene the caller opened itself (the movie player, video.cpp, which
// draws its picture straight to the chip): dc_raw_begin puts the texture's header in the
// translucent list the caller has open, dc_raw_quad one quad of it. UVs are 0..1 of the
// image as the game uploaded it; the picture position and size settings apply.
static float s_rawSu = 1.0f, s_rawSv = 1.0f;
bool dc_raw_begin(MarniHandle tex)
{
    MarniDX::Impl* p = s_statsImpl;
    if (p == nullptr || tex == MARNI_NULL_HANDLE || tex >= MARNI_MAX_TEXTURES || p->slots[tex].ptr == nullptr) return false;
    const MarniDX::Impl::TexSlot& s = p->slots[tex];
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t hdr;
    pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY,
                     s.fmt | (s.vq ? PVR_TXRFMT_VQ_ENABLE : 0) |
                         (s.twiddled ? 0 : PVR_TXRFMT_NONTWIDDLED | (s.pitch != s.potW ? PVR_TXRFMT_X32_STRIDE : 0)),
                     s.potW, s.potH, s.ptr, PVR_FILTER_NEAREST);
    cxt.gen.culling = PVR_CULLING_NONE;
    cxt.txr.uv_clamp = PVR_UVCLAMP_UV;
    // in the order sent (a shadow, then the letter over it at the same depth)
    cxt.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    cxt.depth.write = PVR_DEPTHWRITE_DISABLE;
    pvr_poly_compile(&hdr, &cxt);
    pvr_prim(&hdr, sizeof(hdr));
    s_rawSu = (float)(s.w << s.up) / (float)(s.potW << s.shift);
    s_rawSv = (float)(s.h << s.up) / (float)(s.potH << s.shift);
    return true;
}

void dc_raw_quad(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t argb)
{
    pvr_vertex_t v[4];
    const float xs[4] = { x, x, x + w, x + w }, ys[4] = { y + h, y, y + h, y };
    const float us[4] = { u0, u0, u1, u1 }, vs[4] = { v1, v0, v1, v0 };
    for (int i = 0; i < 4; i++) {
        v[i].flags = i == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        v[i].x = xs[i]; v[i].y = ys[i]; v[i].z = 2.0f;
        v[i].u = us[i] * s_rawSu; v[i].v = vs[i] * s_rawSv;
        v[i].argb = argb; v[i].oargb = 0;
        dc_picture_xform(&v[i].x, &v[i].y);
    }
    pvr_prim(v, sizeof(v));
}

MarniHandle MarniDX::CreateTextureFromBits(CMarniBits* bits)
{
    if (bits == nullptr || bits->m_pPixelData == nullptr) return MARNI_NULL_HANDLE;
    return CreateTexture((int)bits->m_width, (int)bits->m_height,
                         (int)bits->m_bitDepth, bits->m_pPixelData, nullptr, nullptr);
}

BOOL MarniDX::UpdateTexturePixels(MarniHandle tex, const void* pixelData,
                                  int width, int height, int bpp)
{
    Impl* p = m_pImpl;
    if (p == nullptr || tex == MARNI_NULL_HANDLE || tex >= MARNI_MAX_TEXTURES) return FALSE;
    Impl::TexSlot& s = p->slots[tex];
    if (s.ptr == nullptr || pixelData == nullptr || s.vq) return FALSE;
    if (width != s.w || height != s.h || bpp != 32) return FALSE;

    const int fullW = s.potW << s.shift, fullH = s.potH << s.shift;
    size_t bytes = (size_t)s.pitch * s.rows * 2;
    uint16_t* converted = (uint16_t*)memalign(32, (size_t)fullW * fullH * 2);
    if (converted == nullptr) return FALSE;
    // The format may change with the new pixels; headers are compiled per
    // frame, so the next draw picks it up. (A shrunk texture is in the plain
    // power-of-two layout; any other in its own pitch x rows.)
    s.fmt = ConvertPixels((const unsigned char*)pixelData, width, height, bpp, converted,
                          s.shift != 0 ? fullW : s.pitch, s.shift != 0 ? fullH : s.rows);
    if (s.shift != 0) ShrinkImage(converted, fullW, fullH, s.shift);
    if (s.twiddled) {
        uint16_t* tw = (uint16_t*)memalign(32, (size_t)s.potW * s.potH * 2);
        if (tw == nullptr) { free(converted); return FALSE; }
        Twiddle(converted, tw, s.potW, s.potH);
        free(converted);
        converted = tw;
    }
    pvr_txr_load(converted, s.ptr, bytes);
    free(converted);
    return TRUE;
}

void MarniDX::GetTextureSize(MarniHandle tex, int* outWidth, int* outHeight) const
{
    Impl* p = m_pImpl;
    if (outWidth)  *outWidth  = 0;
    if (outHeight) *outHeight = 0;
    if (p == nullptr || tex == MARNI_NULL_HANDLE || tex >= MARNI_MAX_TEXTURES) return;
    if (outWidth)  *outWidth  = p->slots[tex].w;
    if (outHeight) *outHeight = p->slots[tex].h;
}

void MarniDX::DestroyTexture(MarniHandle tex)
{
    if (m_pImpl != nullptr) m_pImpl->ReleaseSlot(tex);
}

MarniHandle MarniDX::WhiteTexture() const
{
    return (m_pImpl != nullptr) ? m_pImpl->whiteHandle : MARNI_NULL_HANDLE;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

void MarniDX::DrawSprite(float x, float y, float w, float h,
                         float u0, float v0, float u1, float v1,
                         DWORD color, MarniHandle tex,
                         MarniSampler sampler, MarniBlend blend)
{
    float r = ((color >> 16) & 0xFF) / 255.0f;
    float g = ((color >> 8)  & 0xFF) / 255.0f;
    float b = ( color        & 0xFF) / 255.0f;
    float a = ((color >> 24) & 0xFF) / 255.0f;

    // A sprite cut from a shared page samples only its own texels (EdgeInset): point sampled,
    // its coordinates drawn in a little; filtered, its outer half texel drawn from its edge texel.
    // A small one (a letter: under 16 texels across) is drawn in by the half texel instead, not
    // cut in nine - a page of text would have filled the display list.
    float xs[4] = { x, x + w }, us[4] = { u0, u1 }, ys[4] = { y, y + h }, vs[4] = { v0, v1 };
    int nx = 2, ny = 2;
    float du, dv;
    bool filtered = EdgeInset(tex, sampler, &du, &dv);
    const float spanU = fabsf(u1 - u0), spanV = fabsf(v1 - v0);
    if (filtered && (spanU < 32.0f * du || spanV < 32.0f * dv)) filtered = false;
    if (spanU > 2.0f * du) {
        const float k = u1 > u0 ? du : -du;
        if (filtered) {
            const float px = du * w / spanU;
            xs[1] = x + px; xs[2] = x + w - px; xs[3] = x + w;
            us[0] = us[1] = u0 + k; us[2] = us[3] = u1 - k;
            nx = 4;
        } else {
            us[0] = u0 + k; us[1] = u1 - k;
        }
    }
    if (spanV > 2.0f * dv) {
        const float k = v1 > v0 ? dv : -dv;
        if (filtered) {
            const float px = dv * h / spanV;
            ys[1] = y + px; ys[2] = y + h - px; ys[3] = y + h;
            vs[0] = vs[1] = v0 + k; vs[2] = vs[3] = v1 - k;
            ny = 4;
        } else {
            vs[0] = v0 + k; vs[1] = v1 - k;
        }
    }
    float verts[9 * 6 * 8];
    float* o = verts;
    int count = 0;
    for (int j = 0; j + 1 < ny; j++) {
        for (int i = 0; i + 1 < nx; i++) {
            const float c[4][4] = {
                { xs[i],     ys[j],     us[i],     vs[j] },
                { xs[i + 1], ys[j],     us[i + 1], vs[j] },
                { xs[i],     ys[j + 1], us[i],     vs[j + 1] },
                { xs[i + 1], ys[j + 1], us[i + 1], vs[j + 1] },
            };
            static const int kOrder[6] = { 0, 1, 2, 2, 1, 3 };
            for (int k = 0; k < 6; k++) {
                const float* q = c[kOrder[k]];
                o[0] = q[0]; o[1] = q[1]; o[2] = q[2]; o[3] = q[3];
                o[4] = r; o[5] = g; o[6] = b; o[7] = a;
                o += 8;
            }
            count += 6;
        }
    }
    const float* expanded = ExpandBatch(verts, count, false);
    if (expanded != nullptr) {
        DrawBatch(m_pImpl, expanded, count, tex, sampler, blend, false, false, false);
    }
}

void MarniDX::DrawRect(int x, int y, int w, int h, DWORD color)
{
    DrawSprite((float)x, (float)y, (float)w, (float)h,
               0.0f, 0.0f, 1.0f, 1.0f, color,
               (m_pImpl != nullptr) ? m_pImpl->whiteHandle : MARNI_NULL_HANDLE,
               MARNI_SAMPLER_POINT, MARNI_BLEND_ALPHA);
}

void MarniDX::DrawLine(float x0, float y0, float x1, float y1,
                       float thickness, DWORD color)
{
    float dx = x1 - x0;
    float dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len <= 0.0f) return;

    // Perpendicular offset of half the thickness.
    float nx = -dy / len * (thickness * 0.5f);
    float ny =  dx / len * (thickness * 0.5f);

    float r = ((color >> 16) & 0xFF) / 255.0f;
    float g = ((color >> 8)  & 0xFF) / 255.0f;
    float b = ( color        & 0xFF) / 255.0f;
    float a = ((color >> 24) & 0xFF) / 255.0f;

    float ax = x0 + nx, ay = y0 + ny;
    float bx = x1 + nx, by = y1 + ny;
    float cx = x1 - nx, cy = y1 - ny;
    float ex = x0 - nx, ey = y0 - ny;

    const float verts[6 * 8] = {
        ax, ay, 0.0f, 0.0f, r, g, b, a,
        bx, by, 1.0f, 0.0f, r, g, b, a,
        ex, ey, 0.0f, 1.0f, r, g, b, a,
        ex, ey, 0.0f, 1.0f, r, g, b, a,
        bx, by, 1.0f, 0.0f, r, g, b, a,
        cx, cy, 1.0f, 1.0f, r, g, b, a,
    };
    const float* expanded = ExpandBatch(verts, 6, false);
    if (expanded != nullptr) {
        DrawBatch(m_pImpl, expanded, 6,
                  (m_pImpl != nullptr) ? m_pImpl->whiteHandle : MARNI_NULL_HANDLE,
                  MARNI_SAMPLER_POINT, MARNI_BLEND_ALPHA, false, false, false);
    }
}

void MarniDX::DrawTriangles(const float* verts, int triCount, MarniHandle tex,
                            MarniSampler sampler, MarniBlend blend)
{
    if (verts == nullptr || triCount <= 0) return;
    const float* expanded = ExpandBatch(verts, triCount * 3, false);
    if (expanded != nullptr) {
        DrawBatch(m_pImpl, expanded, triCount * 3, tex, sampler, blend, false, false, false);
    }
}

void MarniDX::DrawTrianglesPersp(const float* verts, int triCount, MarniHandle tex,
                                 MarniSampler sampler, MarniBlend blend,
                                 bool depthTest)
{
    // Input is already { x, y, z, w, u, v, r, g, b, a }. Test only, never
    // write: translucent geometry must not hide the fade polys behind it.
    if (verts == nullptr || triCount <= 0) return;
    DrawBatch(m_pImpl, verts, triCount * 3, tex, sampler, blend, depthTest, false, true);
}

void MarniDX::DrawTriangles3D(const float* verts, int triCount, MarniHandle tex,
                              MarniSampler sampler, MarniBlend blend,
                              bool depthWrite)
{
    if (verts == nullptr || triCount <= 0) return;
    DrawBatch(m_pImpl, verts, triCount * 3, tex, sampler, blend, true, depthWrite, true);
}

// ---------------------------------------------------------------------------
// Readback - not available on this backend yet.
// ---------------------------------------------------------------------------

BOOL MarniDX::CaptureBackbufferToRGBA(void**, DWORD*, DWORD*) { return FALSE; }
BOOL MarniDX::ReadTextureRGBA(MarniHandle, void**, int*, int*) { return FALSE; }
// HD textures (PC only): never configured on the Dreamcast.
BOOL MarniDX::ReplaceTexture(MarniHandle, int, int, const void*) { return FALSE; }
unsigned int MarniDX::TextureSerial(MarniHandle) const { return 0; }

// ---------------------------------------------------------------------------
// Font texture
// ---------------------------------------------------------------------------

void MarniDX::SetFontTexture(MarniHandle tex, int width, int height)
{
    if (m_pImpl == nullptr) return;
    m_pImpl->fontHandle = tex;
    m_pImpl->fontW = width;
    m_pImpl->fontH = height;
}

MarniHandle MarniDX::FontTexture() const
{
    return (m_pImpl != nullptr) ? m_pImpl->fontHandle : MARNI_NULL_HANDLE;
}

int MarniDX::FontTextureWidth() const
{
    return (m_pImpl != nullptr) ? m_pImpl->fontW : 0;
}

int MarniDX::FontTextureHeight() const
{
    return (m_pImpl != nullptr) ? m_pImpl->fontH : 0;
}

// ---------------------------------------------------------------------------
// Globals
// ---------------------------------------------------------------------------

MarniDX* MarniDX_Create()
{
    if (g_pDX != nullptr) return g_pDX;
    g_pDX = new MarniDX();
    return g_pDX;
}

void MarniDX_DestroyGlobal()
{
    if (g_pDX != nullptr) {
        g_pDX->Destroy();
        delete g_pDX;
        g_pDX = nullptr;
    }
}
