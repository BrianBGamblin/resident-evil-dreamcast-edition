# patch_persp.ps1 - one-off: rework MarniDX_PVR.cpp's depth scheme for perspective-correct 3D.
$f = 'A:\DC Projects\RE1-GODA\port\src\marni\MarniDX_PVR.cpp'
$t = [IO.File]::ReadAllText($f).Replace("`r`n", "`n")
function Rep([string]$a, [string]$b) {
    if (-not $script:t.Contains($a)) { throw "missing: $($a.Substring(0, [Math]::Min(70, $a.Length)))" }
    $script:t = $script:t.Replace($a, $b)
}
$i = $t.IndexOf("// The game draws in painter's order"); $j = $t.IndexOf("// Draws are collected per list during the frame")
if ($i -lt 0 -or $j -lt 0) { throw 'hdr' }
$hdr = @'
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
//
'@
$t = $t.Substring(0, $i) + $hdr.Replace("`r`n", "`n") + $t.Substring($j)

Rep "#define Z_START      1.0f`n#define Z_STEP       (1.0f / 8192.0f)   // between two consecutive 2D draws`n#define Z_BAND       0.5f               // depth range shared by a run of 3D draws" "#define Z_START      1e-12f     // 1/w of the first draw of a frame`n#define Z_STEP_2D    1.0005f    // each 2D draw is this much nearer than the last`n#define Z_GAP        2.0f       // between a band and its neighbours`n#define Z_LIMIT      1e30f"

$state = @'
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
'@
Rep "    DrawList lists[LIST_COUNT];`n`n    float curZ = Z_START;`n    float bandBase = Z_START;`n    bool  inBand = false;`n" $state.Replace("`r`n", "`n")
Rep "        for (int i = 0; i < LIST_COUNT; ++i) lists[i].Reset();`n        curZ = Z_START;`n        bandBase = Z_START;`n        inBand = false;" "        for (int i = 0; i < LIST_COUNT; ++i) lists[i].Reset();`n        segCount = 0;`n        bandCount = 0;`n        inBand = false;"

$i = $t.IndexOf("// Collect a triangle list. ``verts`` is in the internal 10-float layout"); $j = $t.IndexOf("// Expand caller vertices into the internal 10-float layout")
if ($i -lt 0 -or $j -lt 0) { throw 'db' }
$db = @'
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
        tex = p->whiteHandle;
    }
    if (tex == MARNI_NULL_HANDLE) return;
    const MarniDX::Impl::TexSlot& s = p->slots[tex];
    const float su = (float)s.w / (float)s.potW;
    const float sv = (float)s.h / (float)s.potH;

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

    float wMin = 1e30f, wMax = 0.0f;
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
        out[i].flags = ((i % 3) == 2) ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        out[i].x = v[0];
        out[i].y = v[1];
        dc_picture_xform(&out[i].x, &out[i].y);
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

'@
$t = $t.Substring(0, $i) + $db.Replace("`r`n", "`n") + $t.Substring($j)

$t = $t.Replace("DrawBatch(m_pImpl, expanded, 6, tex, sampler, blend, false, false);", "DrawBatch(m_pImpl, expanded, 6, tex, sampler, blend, false, false, false);")
$t = $t.Replace("MARNI_SAMPLER_POINT, MARNI_BLEND_ALPHA, false, false);", "MARNI_SAMPLER_POINT, MARNI_BLEND_ALPHA, false, false, false);")
$t = $t.Replace("DrawBatch(m_pImpl, expanded, triCount * 3, tex, sampler, blend, false, false);", "DrawBatch(m_pImpl, expanded, triCount * 3, tex, sampler, blend, false, false, false);")
$t = $t.Replace("DrawBatch(m_pImpl, verts, triCount * 3, tex, sampler, blend, depthTest, false);", "DrawBatch(m_pImpl, verts, triCount * 3, tex, sampler, blend, depthTest, false, true);")
$t = $t.Replace("DrawBatch(m_pImpl, verts, triCount * 3, tex, sampler, blend, true, depthWrite);", "DrawBatch(m_pImpl, verts, triCount * 3, tex, sampler, blend, true, depthWrite, true);")
Rep "    if (g_dcSet.meter) DrawMeter(this);`n" "    if (g_dcSet.meter) DrawMeter(this);`n    AssignDepth(p);`n"
[IO.File]::WriteAllText($f, $t)
"DrawBatch mentions: " + (Select-String -Path $f -Pattern 'DrawBatch\(' | Measure-Object).Count
Select-String -Path $f -Pattern 'curZ|bandBase|Z_BAND|Z_STEP\b|false, false\);|depthWrite\);' | ForEach-Object { "$($_.LineNumber): $($_.Line.Trim())" }
