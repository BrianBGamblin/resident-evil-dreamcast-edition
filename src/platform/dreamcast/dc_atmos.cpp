// dc_atmos.cpp - ATMOSPHERE (Dreamcast Options): light and air for the pre-rendered rooms.
//
// The rooms are pictures, so nothing here relights them; it works over and around them.
//   LIGHT  the lamps in the picture glow and flicker (an old house's wiring, a lab's tubes,
//          a cave's bare bulbs), a shot's flash lights the room around the gun, and the
//          characters take their light from the picture where they stand and fade a little
//          with distance, so they sit in the room instead of on it.
//   FULL   and the air: dust that shows where the light is, mist outdoors, damp haze in the
//          caves and below, spores where the plants grow; a tint for each area and darker edges.
//
// The lamps are found in each picture as it is shown (dc_atmos_capture): small, near-white,
// compact blobs much brighter than what is around them. A short list below turns the finder
// off, or keeps only its small finds, on the cameras where a painting or a railing fooled it;
// each area says how many lamps it may have and how far down the picture they may sit (the
// labs' lights are on the ceiling, their bright panels lower down are not lamps).
#include <kos.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../Globals.h"
#include "../../marni/MarniDX.h"
#include "dc_settings.h"

namespace {

// ---- areas -----------------------------------------------------------------------------
enum Area { MANSION, COLD, GUARD, ATTIC, PLANT, OUTDOOR, CAVE, UNDER, LAB, POWER, AREA_COUNT };
enum Flick { F_NONE, F_WIRE, F_FLUOR, F_BULB };
enum Parts { P_NONE, P_DUST, P_SPORES, P_MIST, P_HAZE };

struct Look {
    int spots;          // lamps it may have
    float spotMaxY;     // how far down the picture a lamp may sit (0..1)
    int flick, parts, count;
    float tint[3];      // FULL: the picture times this
    float edge;         // FULL: the corners' brightness
};
// The tints go with each area's own light: the mansion's lamps are amber, its gallery and
// basement moonlit blue; the guardhouse is brown wood, the caves moss under bare bulbs, the
// labs cold steel and their power rooms orange.
const Look kLooks[AREA_COUNT] = {
    /* MANSION */ { 4, 0.66f, F_WIRE,  P_DUST,   14, { 1.00f, 0.94f, 0.86f }, 0.66f },
    /* COLD    */ { 4, 0.66f, F_WIRE,  P_DUST,   14, { 0.88f, 0.94f, 1.00f }, 0.66f },
    /* GUARD   */ { 4, 0.66f, F_WIRE,  P_DUST,   22, { 1.00f, 0.92f, 0.82f }, 0.62f },
    /* ATTIC   */ { 2, 0.66f, F_WIRE,  P_DUST,   34, { 1.00f, 0.93f, 0.84f }, 0.60f },
    /* PLANT   */ { 3, 0.66f, F_WIRE,  P_SPORES, 22, { 0.90f, 1.00f, 0.84f }, 0.64f },
    /* OUTDOOR */ { 2, 0.60f, F_NONE,  P_MIST,    9, { 0.86f, 0.94f, 1.00f }, 0.70f },
    /* CAVE    */ { 1, 0.70f, F_BULB,  P_HAZE,    6, { 0.96f, 0.98f, 0.84f }, 0.56f },
    /* UNDER   */ { 3, 0.45f, F_FLUOR, P_HAZE,    4, { 0.92f, 0.98f, 0.94f }, 0.68f },
    /* LAB     */ { 4, 0.40f, F_FLUOR, P_NONE,    0, { 0.90f, 0.96f, 1.00f }, 0.72f },
    /* POWER   */ { 3, 0.50f, F_FLUOR, P_HAZE,    4, { 1.00f, 0.90f, 0.80f }, 0.64f },
};

// stage: the files' stage, 0 = mansion 1F ... 4 = the laboratory (the revisits use 0 and 1)
int AreaOf(int stage, int room)
{
    switch (stage) {
    case 0:
        if (room == 0x07 || room == 0x11) return COLD;          // the gallery, the tiger statue room
        if (room == 0x0C) return PLANT;
        if (room == 0x14 || room == 0x44) return OUTDOOR;       // the balcony walk
        return MANSION;
    case 1:
        if (room == 0x13 || room == 0x14 || room == 0x1A || room == 0x1B) return COLD;   // the cold corridors, B1
        if (room == 0x10) return ATTIC;
        if (room == 0x12) return OUTDOOR;                       // the terrace
        if (room == 0x1C) return UNDER;                         // the kitchen's tubes
        return MANSION;
    case 2:
        if (room <= 0x01 || room == 0x03 || room == 0x05 || room == 0x11 || room == 0x13) return OUTDOOR;
        return CAVE;                                            // the waterway, the tunnels, the caves
    case 3:
        if (room == 0x08 || room == 0x0C) return PLANT;         // the vines, Plant 42
        if (room >= 0x0D) return UNDER;                         // below the guardhouse
        return GUARD;
    default:
        if (room >= 0x0F && room <= 0x11) return POWER;
        return LAB;
    }
}

// Cameras where the lamp finder is wrong (looked at, picture by picture).
enum { SPOTS_NONE = 1, SPOTS_SMALL = 2 };
const struct { uint8_t stage, room; uint16_t cams; uint8_t mode; } kSpotFix[] = {
    { 0, 0x02, 1 << 3, SPOTS_NONE },
    { 0, 0x06, (1 << 1) | (1 << 2) | (1 << 5) | (1 << 6) | (1 << 7), SPOTS_SMALL },   // the main hall's arches
    { 0, 0x06, (1 << 3) | (1 << 4), SPOTS_NONE },
    { 0, 0x07, 1 << 1, SPOTS_SMALL },                                                // the gallery's paintings
    { 0, 0x07, (1 << 2) | (1 << 3) | (1 << 4), SPOTS_NONE },
    { 0, 0x09, 1 << 4, SPOTS_SMALL },
    { 0, 0x0C, 0xFFFF, SPOTS_NONE },
    { 0, 0x0D, 0xFFFF, SPOTS_NONE },
    { 0, 0x0F, (1 << 1) | (1 << 4), SPOTS_NONE },
    { 0, 0x10, 1 << 2, SPOTS_SMALL },
    { 0, 0x12, 0xFFFF, SPOTS_NONE },
    { 0, 0x17, 1 << 2, SPOTS_NONE },
    { 0, 0x17, 1 << 3, SPOTS_SMALL },
    { 0, 0x19, 1 << 1, SPOTS_NONE },
    { 0, 0x22, (1 << 0) | (1 << 1) | (1 << 3), SPOTS_NONE },                         // the balcony's banisters
    { 1, 0x00, 1 << 0, SPOTS_NONE },
    { 1, 0x03, (1 << 0) | (1 << 1) | (1 << 3) | (1 << 4) | (1 << 5), SPOTS_NONE },
    { 1, 0x0A, (1 << 2) | (1 << 4) | (1 << 5), SPOTS_SMALL },
    { 1, 0x0C, 1 << 0, SPOTS_SMALL },
    { 1, 0x0C, 1 << 2, SPOTS_NONE },
    { 1, 0x0F, (1 << 3) | (1 << 4), SPOTS_NONE },
    { 1, 0x14, 1 << 1, SPOTS_SMALL },
    { 1, 0x17, 0xFFFF, SPOTS_SMALL },                                                // the library's books
    { 1, 0x19, 1 << 2, SPOTS_NONE },
    { 1, 0x1C, 0xFFFF, SPOTS_NONE },
    { 2, 0x07, 0xFFFF, SPOTS_NONE },                                                 // the streaked shots
    { 2, 0x0B, 0xFFFF, SPOTS_NONE },
    { 2, 0x0F, 0xFFFF, SPOTS_NONE },
    { 3, 0x03, 1 << 1, SPOTS_NONE },
    { 3, 0x04, 1 << 2, SPOTS_SMALL },
    { 3, 0x08, (1 << 5) | (1 << 9), SPOTS_NONE },                                    // the keypads
    { 3, 0x0C, 1 << 7, SPOTS_SMALL },
    { 4, 0x01, 1 << 9, SPOTS_NONE },
    { 4, 0x06, 0xFFFF, SPOTS_SMALL },
    { 4, 0x08, 1 << 4, SPOTS_NONE },
    { 4, 0x0A, (1 << 3) | (1 << 7), SPOTS_NONE },
    { 4, 0x0D, 0xFFFF, SPOTS_NONE },
    { 4, 0x15, 0xFFFF, SPOTS_NONE },
};

// ---- the picture -----------------------------------------------------------------------
#define LW 80           // lamp grid: 4x4 pixel cells, each its brightest pixel
#define LH 60
#define CW 20           // colour grid: 16x16 pixel cells, each its mean, then blurred
#define CH 15
#define MAX_SPOTS 6

struct Spot { float x, y, r; float col[3]; float strength; float phase; };

float s_lum[LH][LW];
uint16_t s_lumPix[LH][LW];
float s_col[CH][CW][3];
float s_meanLum = 0.2f;
Spot s_spots[MAX_SPOTS];
int s_spotCount = 0;
const Look* s_look = &kLooks[MANSION];
bool s_roomPicture = false;     // what is shown is a room's picture
bool s_bgThisFrame = false;     // and it went down this frame

inline void Ps1Rgb(uint16_t p, float* r, float* g, float* b)
{
    *r = (float)(p & 31) * (1.0f / 31.0f);
    *g = (float)((p >> 5) & 31) * (1.0f / 31.0f);
    *b = (float)((p >> 10) & 31) * (1.0f / 31.0f);
}

inline float Lum(float r, float g, float b) { return 0.3f * r + 0.59f * g + 0.11f * b; }

void FindSpots(int maxSpots, float maxY, bool smallOnly)
{
    static uint8_t taken[LH][LW];
    static uint16_t stack[LW * LH];
    static uint16_t blob[160];
    memset(taken, 0, sizeof(taken));
    struct Cand { float score; Spot s; } cand[24];
    int candCount = 0;
    const int yLimit = (int)(maxY * LH);

    for (int pass = 0; pass < 64; pass++) {
        // the brightest cell not yet looked at
        float best = 0.74f; int bx = -1, by = -1;
        for (int y = 0; y < yLimit; y++)
            for (int x = 0; x < LW; x++)
                if (!taken[y][x] && s_lum[y][x] >= best) { best = s_lum[y][x]; bx = x; by = y; }
        if (bx < 0) break;
        const float l = best;
        // its blob: cells over 60% of it, joined side to side
        int n = 0, sp = 0;
        bool tooBig = false;
        stack[sp++] = (uint16_t)(by * LW + bx);
        taken[by][bx] = 1;
        while (sp > 0) {
            const int c = stack[--sp], cx = c % LW, cy = c / LW;
            if (n < 160) blob[n] = (uint16_t)c;
            if (++n > 150) tooBig = true;
            const int nb[4][2] = { { cx + 1, cy }, { cx - 1, cy }, { cx, cy + 1 }, { cx, cy - 1 } };
            for (int k = 0; k < 4; k++) {
                const int x = nb[k][0], y = nb[k][1];
                if (x < 0 || y < 0 || x >= LW || y >= LH || taken[y][x] || s_lum[y][x] <= l * 0.6f) continue;
                taken[y][x] = 1;
                stack[sp++] = (uint16_t)(y * LW + x);
            }
        }
        if (tooBig) continue;                                    // a lit wall, the sky
        int x0 = LW, x1 = 0, y0 = LH, y1 = 0;
        for (int i = 0; i < n; i++) {
            const int x = blob[i] % LW, y = blob[i] / LW;
            if (x < x0) x0 = x; if (x > x1) x1 = x;
            if (y < y0) y0 = y; if (y > y1) y1 = y;
        }
        const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
        const int lo = bw < bh ? bw : bh, hi = bw < bh ? bh : bw;
        if ((float)hi > 3.5f * lo + 1.0f || (float)n < 0.3f * bw * bh) continue;   // a line, a railing
        if (smallOnly && n > 30) continue;
        float r, g, b;
        Ps1Rgb(s_lumPix[by][bx], &r, &g, &b);
        const float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b));
        if (mn < mx * 0.62f) continue;                           // a lamp's core is near white
        if (n > 30 && (mn < mx * 0.82f || l < 0.9f)) continue;   // a big one must be white-hot
        // what is around it: dark enough, and its colour is the glow's
        float ring = 0.0f, rr = 0.0f, rg = 0.0f, rb = 0.0f;
        int rn = 0;
        for (int y = y0 - 4; y <= y1 + 4; y++) {
            for (int x = x0 - 4; x <= x1 + 4; x++) {
                if (x >= x0 - 2 && x <= x1 + 2 && y >= y0 - 2 && y <= y1 + 2) continue;
                if (x < 0 || y < 0 || x >= LW || y >= LH) continue;
                ring += s_lum[y][x];
                float cr, cg, cb;
                Ps1Rgb(s_lumPix[y][x], &cr, &cg, &cb);
                rr += cr; rg += cg; rb += cb;
                rn++;
            }
        }
        if (rn == 0) continue;
        ring /= rn;
        if (ring > l * 0.55f) continue;
        if (candCount == 24) break;
        Cand& c = cand[candCount++];
        c.score = (l - ring) * sqrtf((float)n);
        // in the 640x480 picture
        c.s.x = (float)(x0 + x1 + 1) * 4.0f;
        c.s.y = (float)(y0 + y1 + 1) * 4.0f;
        c.s.r = 2.0f * (14.0f + 6.0f * sqrtf((float)n));
        // the glow's colour: the light it throws on what is around it, at full strength
        const float m = fmaxf(rr, fmaxf(rg, rb));
        const float k = m > 0.0f ? 1.0f / m : 1.0f;
        c.s.col[0] = 0.35f + 0.65f * rr * k;
        c.s.col[1] = 0.35f + 0.65f * rg * k;
        c.s.col[2] = 0.35f + 0.65f * rb * k;
        c.s.strength = fminf(0.26f, fmaxf(0.08f, (l - ring) * 0.36f));
        c.s.phase = (float)(rand() % 1000) * 0.0063f;
    }
    // the strongest first
    for (int i = 0; i < candCount; i++)
        for (int j = i + 1; j < candCount; j++)
            if (cand[j].score > cand[i].score) { Cand t = cand[i]; cand[i] = cand[j]; cand[j] = t; }
    s_spotCount = 0;
    for (int i = 0; i < candCount && s_spotCount < maxSpots && s_spotCount < MAX_SPOTS; i++)
        s_spots[s_spotCount++] = cand[i].s;
}

// ---- flicker ---------------------------------------------------------------------------
float s_spotLevel[MAX_SPOTS];   // this frame
float s_dim = 1.0f;             // the whole picture, this frame (a brown-out)
float s_lightAvg = 1.0f;        // the lamps' mean level, for the models
uint32_t s_eventFrom = 0, s_eventTo = 0, s_nextEvent = 0;
int s_eventSpot = -1;

float Wobble(float t)           // smooth, never repeating
{
    return 0.5f * sinf(t * 1.0f) + 0.3f * sinf(t * 2.7f + 1.3f) + 0.2f * sinf(t * 6.1f + 4.1f);
}

uint32_t RandMs(uint32_t lo, uint32_t hi) { return lo + (uint32_t)rand() % (hi - lo); }

void Flicker(uint32_t now)
{
    const float t = (float)now * 0.001f;
    const int kind = s_look->flick;
    // A lamp that keeps flickering looks like a fault in the picture; one that dips now and
    // then is an old house's wiring. So: rarely, briefly, and never right out.
    if (s_nextEvent == 0) s_nextEvent = now + RandMs(60000, 150000);
    if (kind != F_NONE && now >= s_nextEvent) {
        s_eventFrom = now;
        s_eventTo = now + RandMs(200, 450);
        s_eventSpot = s_spotCount > 0 ? rand() % s_spotCount : -1;
        s_nextEvent = s_eventTo + RandMs(120000, 300000);
    }
    const bool event = now >= s_eventFrom && now < s_eventTo;
    // in a stutter the lamp is out on some frames: which ones, by chance
    const bool off = event && (rand() % 100) < 40;
    s_dim = 1.0f;
    float sum = 0.0f;
    for (int i = 0; i < s_spotCount; i++) {
        const float ph = s_spots[i].phase;
        float v = 1.0f;
        switch (kind) {
        case F_WIRE:  v = 1.0f + 0.025f * Wobble(t * 1.3f + ph); break;
        case F_FLUOR: v = 1.0f; break;
        case F_BULB:  v = 1.0f + 0.04f * sinf(t * 0.9f + ph); break;
        default: break;
        }
        // an old house's wiring takes every lamp with it; a tube or a bulb goes on its own
        if (off && (kind == F_WIRE || i == s_eventSpot)) v = 0.4f;
        s_spotLevel[i] = v;
        sum += v;
    }
    if (off) s_dim = kind == F_WIRE ? 0.93f : 0.97f;
    s_lightAvg = s_spotCount > 0 ? sum / (float)s_spotCount : 1.0f;
}

// ---- the air ---------------------------------------------------------------------------
#define MAX_PARTS 40
struct Part { float x, y, vx, vy, size, phase, life; };
Part s_parts[MAX_PARTS];
int s_partCount = 0;
int s_partsKind = -1;

float Frand(float lo, float hi) { return lo + (hi - lo) * (float)(rand() % 10000) * 0.0001f; }

void SeedPart(Part& p, int kind, bool anywhere)
{
    switch (kind) {
    case P_DUST:
    case P_SPORES:
        p.x = Frand(0.0f, 640.0f);
        p.y = Frand(0.0f, 480.0f);
        p.vx = Frand(-7.0f, 7.0f);
        p.vy = kind == P_SPORES ? Frand(-10.0f, -4.0f) : Frand(-3.0f, 5.0f);
        p.size = kind == P_SPORES ? Frand(5.0f, 9.0f) : Frand(3.5f, 7.0f);
        break;
    case P_MIST:
        p.size = Frand(170.0f, 270.0f);
        p.x = anywhere ? Frand(-100.0f, 740.0f) : -p.size;
        p.y = Frand(260.0f, 470.0f);
        p.vx = Frand(7.0f, 15.0f);
        p.vy = 0.0f;
        break;
    case P_HAZE:
        p.size = Frand(200.0f, 320.0f);
        p.x = anywhere ? Frand(-100.0f, 740.0f) : -p.size;
        p.y = Frand(60.0f, 440.0f);
        p.vx = Frand(3.0f, 8.0f);
        p.vy = Frand(-2.0f, 2.0f);
        break;
    }
    p.phase = Frand(0.0f, 6.28f);
    p.life = 0.0f;
}

void ColourAt(float x, float y, float* c)
{
    // bilinear in the blurred colour grid
    float gx = x * (CW / 640.0f) - 0.5f, gy = y * (CH / 480.0f) - 0.5f;
    if (gx < 0.0f) gx = 0.0f; if (gx > CW - 1.001f) gx = CW - 1.001f;
    if (gy < 0.0f) gy = 0.0f; if (gy > CH - 1.001f) gy = CH - 1.001f;
    const int ix = (int)gx, iy = (int)gy;
    const float fx = gx - ix, fy = gy - iy;
    for (int k = 0; k < 3; k++) {
        const float a = s_col[iy][ix][k] * (1 - fx) + s_col[iy][ix + 1][k] * fx;
        const float b = s_col[iy + 1][ix][k] * (1 - fx) + s_col[iy + 1][ix + 1][k] * fx;
        c[k] = a * (1 - fy) + b * fy;
    }
}

// ---- drawing ---------------------------------------------------------------------------
MarniHandle s_glowTex = MARNI_NULL_HANDLE;    // white, a soft round alpha
MarniHandle s_edgeTex = MARNI_NULL_HANDLE;    // black, alpha growing towards the corners
MarniHandle s_whiteTex = MARNI_NULL_HANDLE;

void MakeTextures(void)
{
    if (s_glowTex != MARNI_NULL_HANDLE) return;
    static uint8_t px[64 * 64 * 4];
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 64; x++) {
            const float dx = (x + 0.5f) / 32.0f - 1.0f, dy = (y + 0.5f) / 32.0f - 1.0f;
            const float d2 = dx * dx + dy * dy;
            float a = d2 >= 1.0f ? 0.0f : expf(-d2 * 3.2f) * (1.0f - d2);
            uint8_t* p = px + (y * 64 + x) * 4;
            p[0] = p[1] = p[2] = 255;
            p[3] = (uint8_t)(a * 255.0f);
        }
    }
    s_glowTex = Marni_DX()->CreateTexture(64, 64, 32, px, NULL, NULL);
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 64; x++) {
            // an ellipse over the 4:3 picture: 0 in the middle, 1 at the corners
            const float dx = (x + 0.5f) / 32.0f - 1.0f, dy = (y + 0.5f) / 32.0f - 1.0f;
            const float d = sqrtf(dx * dx + dy * dy) * 0.7071f;
            float a = (d - 0.42f) / 0.58f;
            if (a < 0.0f) a = 0.0f; if (a > 1.0f) a = 1.0f;
            a = a * a * (3.0f - 2.0f * a);
            uint8_t* p = px + (y * 64 + x) * 4;
            p[0] = p[1] = p[2] = 0;
            p[3] = (uint8_t)(a * 255.0f);
        }
    }
    s_edgeTex = Marni_DX()->CreateTexture(64, 64, 32, px, NULL, NULL);
    s_whiteTex = Marni_DX()->WhiteTexture();
}

inline uint32_t Argb(float a, float r, float g, float b)
{
    auto c = [](float v) { return (uint32_t)(v <= 0.0f ? 0 : v >= 1.0f ? 255 : (int)(v * 255.0f)); };
    return (c(a) << 24) | (c(r) << 16) | (c(g) << 8) | c(b);
}

void Glow(float x, float y, float r, float a, const float* col)
{
    if (a <= 0.004f) return;
    Marni_DX()->DrawSprite(x - r, y - r, 2.0f * r, 2.0f * r, 0.0f, 0.0f, 1.0f, 1.0f,
                           Argb(a, col[0], col[1], col[2]), s_glowTex, MARNI_SAMPLER_LINEAR, MARNI_BLEND_ADD_ALPHA);
}

float s_flashX = 0.0f, s_flashY = 0.0f, s_flashK = 0.0f;
uint32_t s_lastMs = 0;

}  // namespace

// ---- the hooks -------------------------------------------------------------------------
void dc_atmos_capture(const uint16_t* ps1, int w, int h, int stage, int room, int camera)
{
    if (ps1 == NULL || w < 320 || h < 240) { s_roomPicture = false; return; }
    stage %= 5;
    static float sum[CH][CW][3];
    memset(sum, 0, sizeof(sum));
    for (int y = 0; y < 240; y++) {
        const uint16_t* row = ps1 + y * w;
        for (int x = 0; x < 320; x++) {
            float r, g, b;
            Ps1Rgb(row[x], &r, &g, &b);
            const float l = Lum(r, g, b);
            float& cell = s_lum[y >> 2][x >> 2];
            if (((x & 3) | (y & 3)) == 0 || l > cell) { cell = l; s_lumPix[y >> 2][x >> 2] = row[x]; }
            float* s = sum[y >> 4][x >> 4];
            s[0] += r; s[1] += g; s[2] += b;
        }
    }
    float total = 0.0f;
    for (int y = 0; y < CH; y++) {
        for (int x = 0; x < CW; x++) {
            for (int k = 0; k < 3; k++) {
                float v = 0.0f; int n = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        const int yy = y + dy, xx = x + dx;
                        if (yy < 0 || xx < 0 || yy >= CH || xx >= CW) continue;
                        v += sum[yy][xx][k]; n++;
                    }
                s_col[y][x][k] = v / (n * 256.0f);
            }
            total += Lum(s_col[y][x][0], s_col[y][x][1], s_col[y][x][2]);
        }
    }
    s_meanLum = total / (CW * CH);

    const int area = AreaOf(stage, room);
    s_look = &kLooks[area];
    int mode = 0;
    for (size_t i = 0; i < sizeof(kSpotFix) / sizeof(kSpotFix[0]); i++)
        if (kSpotFix[i].stage == stage && kSpotFix[i].room == room && (kSpotFix[i].cams >> camera & 1)) mode = kSpotFix[i].mode;
    s_spotCount = 0;
    if (mode != SPOTS_NONE && s_look->spots > 0) FindSpots(s_look->spots, s_look->spotMaxY, mode == SPOTS_SMALL);
    if (s_partsKind != s_look->parts) {
        s_partsKind = s_look->parts;
        s_partCount = s_look->count < MAX_PARTS ? s_look->count : MAX_PARTS;
        for (int i = 0; i < s_partCount; i++) SeedPart(s_parts[i], s_partsKind, true);
    }
    s_roomPicture = true;
    printf("[ATMOS] stage %d room %02X camera %d: area %d, %d lamps, mean %.2f\n", stage, room, camera, area,
           s_spotCount, (double)s_meanLum);
}

void dc_atmos_picture(void) { s_roomPicture = false; }
void dc_atmos_bg_drawn(void) { s_bgThisFrame = s_roomPicture; }

void dc_atmos_object(float sx, float sy, float vz, float mul[3])
{
    mul[0] = mul[1] = mul[2] = 1.0f;
    if (g_dcSet.atmos == 0 || !s_bgThisFrame) return;
    float c[3];
    ColourAt(sx, sy, c);
    // brighter or darker than the picture as a whole, there: a softened share of it
    const float l = Lum(c[0], c[1], c[2]);
    float k = sqrtf((l + 0.04f) / (s_meanLum + 0.04f));
    if (k < 0.78f) k = 0.78f; if (k > 1.18f) k = 1.18f;
    k = 1.0f + (k - 1.0f) * 0.5f;
    // and its colour, a little
    const float m = l > 0.02f ? 1.0f / l : 0.0f;
    // distance: the far side of the room takes them into its darkness
    float haze = (vz - 4000.0f) * (1.0f / 16000.0f);
    if (haze < 0.0f) haze = 0.0f; if (haze > 1.0f) haze = 1.0f;
    const float light = k * (1.0f - 0.2f * haze) * s_dim * (1.0f + 0.35f * (s_lightAvg - 1.0f));
    for (int i = 0; i < 3; i++) {
        float t = 1.0f + (c[i] * m - 1.0f) * 0.18f;
        if (t < 0.85f) t = 0.85f; if (t > 1.15f) t = 1.15f;
        mul[i] = light * t;
    }
}

void dc_atmos_muzzle(float sx, float sy, float k)
{
    s_flashX = sx; s_flashY = sy;
    if (k > s_flashK) s_flashK = k;
}

void dc_atmos_draw(void)
{
    const uint32_t now = (uint32_t)timer_ms_gettime64();
    const float dt = s_lastMs != 0 && now - s_lastMs < 200 ? (float)(now - s_lastMs) * 0.001f : 0.033f;
    s_lastMs = now;
    const bool on = g_dcSet.atmos != 0 && s_bgThisFrame && Marni_DX() != NULL;
    s_bgThisFrame = false;
    if (!on) { s_flashK = 0.0f; return; }
    MakeTextures();
    Flicker(now);
    const float t = (float)now * 0.001f;

    // the lamps
    for (int i = 0; i < s_spotCount; i++) {
        const Spot& s = s_spots[i];
        const float a = s.strength * s_spotLevel[i];
        Glow(s.x, s.y, s.r * 1.5f, a, s.col);
        Glow(s.x, s.y, s.r * 0.6f, a * 0.8f, s.col);
    }
    // a shot
    if (s_flashK > 0.0f) {
        static const float warm[3] = { 1.0f, 0.82f, 0.50f };
        Glow(s_flashX, s_flashY, 150.0f, 0.55f * s_flashK, warm);
        Glow(s_flashX, s_flashY, 420.0f, 0.22f * s_flashK, warm);
        s_flashK = 0.0f;
    }

    if (g_dcSet.atmos >= 2) {
        // the air
        for (int i = 0; i < s_partCount; i++) {
            Part& p = s_parts[i];
            p.life += dt;
            p.x += (p.vx + 4.0f * sinf(t * 0.7f + p.phase)) * dt;
            p.y += (p.vy + 3.0f * sinf(t * 0.5f + p.phase * 1.7f)) * dt;
            float c[3];
            ColourAt(p.x, p.y, c);
            if (s_partsKind == P_DUST || s_partsKind == P_SPORES) {
                if (p.x < -10.0f) p.x += 660.0f; if (p.x > 650.0f) p.x -= 660.0f;
                if (p.y < -10.0f) p.y += 500.0f; if (p.y > 490.0f) p.y -= 500.0f;
                // dust shows where the light is
                const float l = Lum(c[0], c[1], c[2]);
                const float tw = 0.6f + 0.4f * sinf(t * 1.9f + p.phase);
                float a, col[3];
                if (s_partsKind == P_DUST) {
                    a = (0.16f + 2.4f * l * l) * tw;
                    for (int k = 0; k < 3; k++) col[k] = 0.35f + c[k] * 1.2f;
                } else {
                    a = 0.30f * tw;
                    col[0] = 0.70f; col[1] = 0.95f; col[2] = 0.45f;
                }
                Glow(p.x, p.y, p.size, fminf(a, 0.6f), col);
            } else {
                if (p.x - p.size > 640.0f || p.y < -p.size || p.y > 480.0f + p.size) SeedPart(p, s_partsKind, false);
                // mist and haze: the picture's own colour, lighter, drifting across it
                const float fade = fminf(1.0f, p.life * 0.5f);
                float col[3];
                float a;
                if (s_partsKind == P_MIST) {
                    for (int k = 0; k < 3; k++) col[k] = fminf(1.0f, c[k] * 2.0f + 0.30f + (k == 2 ? 0.06f : 0.0f));
                    a = (0.17f + 0.05f * sinf(t * 0.4f + p.phase)) * fade;
                } else {
                    for (int k = 0; k < 3; k++) col[k] = fminf(1.0f, c[k] * 1.8f + 0.18f);
                    a = (0.085f + 0.03f * sinf(t * 0.3f + p.phase)) * fade;
                }
                Marni_DX()->DrawSprite(p.x - p.size, p.y - p.size * 0.6f, 2.0f * p.size, 1.2f * p.size, 0.0f, 0.0f, 1.0f, 1.0f,
                                       Argb(a, col[0], col[1], col[2]), s_glowTex, MARNI_SAMPLER_LINEAR, MARNI_BLEND_ALPHA);
            }
        }
        // the area's tint and a brown-out, then the edges
        const float* tn = s_look->tint;
        Marni_DX()->DrawSprite(0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                               Argb(1.0f, tn[0] * s_dim, tn[1] * s_dim, tn[2] * s_dim), s_whiteTex,
                               MARNI_SAMPLER_LINEAR, MARNI_BLEND_MULTIPLY);
        Marni_DX()->DrawSprite(0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                               Argb(1.0f - s_look->edge, 0.0f, 0.0f, 0.0f), s_edgeTex,
                               MARNI_SAMPLER_LINEAR, MARNI_BLEND_ALPHA);
    } else if (s_dim < 0.999f) {
        Marni_DX()->DrawSprite(0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                               Argb(1.0f, s_dim, s_dim, s_dim), s_whiteTex, MARNI_SAMPLER_LINEAR, MARNI_BLEND_MULTIPLY);
    }
}
