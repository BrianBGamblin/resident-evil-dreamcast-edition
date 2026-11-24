// dc_atmos.cpp - ATMOSPHERE (Dreamcast Options): light and air for the pre-rendered rooms.
//
// The rooms are pictures, so nothing here relights them; it works over and around them.
//   LIGHT  the lamps in the picture glow (and dip, rarely: an old house's wiring, a lab's
//          tubes, a cave's bare bulbs; a tube that dips throws sparks), fires burn, water
//          throws its light on the walls; a shot's flash lights the room around the gun and
//          leaves smoke. The characters take their light from the picture where they stand,
//          the nearest lamp lights the side of them that faces it and throws their shadow
//          away from it, and they fade a little with distance, so they sit in the room
//          instead of on it.
//   FULL   and the air: moonlight through the big windows, mist outdoors, damp haze in the
//          caves and below, moths at the lamps outside (no floating dust or spores: Brian 10/17,
//          "they kind of look like fireflies"); a tint for each area, darker edges that beat red in
//          DANGER.
//
// Cost: the picture is looked over once as it is shown (timed in the [ATMOS] trace line); a
// frame adds a handful of sprites and one full-screen multiply (FULL), and per model one
// look-up in a 20x15 grid and one more light.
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
#include "dc_reverb_prog.h"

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
    /* MANSION */ { 4, 0.66f, F_WIRE,  P_NONE,    0, { 1.00f, 0.94f, 0.86f }, 0.66f },
    /* COLD    */ { 4, 0.66f, F_WIRE,  P_NONE,    0, { 0.88f, 0.94f, 1.00f }, 0.66f },
    /* GUARD   */ { 4, 0.66f, F_WIRE,  P_NONE,    0, { 1.00f, 0.92f, 0.82f }, 0.62f },
    /* ATTIC   */ { 2, 0.66f, F_WIRE,  P_NONE,    0, { 1.00f, 0.93f, 0.84f }, 0.60f },
    /* PLANT   */ { 3, 0.66f, F_WIRE,  P_NONE,    0, { 0.90f, 1.00f, 0.84f }, 0.64f },
    /* OUTDOOR */ { 2, 0.60f, F_NONE,  P_MIST,    6, { 0.86f, 0.94f, 1.00f }, 0.70f },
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
        if (room == 0x07 || room == 0x11) return COLD;          // the gallery, the dressing room
        if (room == 0x0C) return PLANT;
        if (room == 0x14) return OUTDOOR;                       // the boiler's open walk
        return MANSION;
    case 1:
        if (room == 0x13 || room == 0x14 || room == 0x1A || room == 0x1B) return COLD;   // the cold corridors, B1
        if (room == 0x10) return ATTIC;
        if (room == 0x12) return OUTDOOR;                       // the terrace
        if (room == 0x1C) return UNDER;                         // the kitchen's tubes
        return MANSION;
    case 2:
        if (room <= 0x05 || room == 0x11) return OUTDOOR;      // the garden, the gates, the falls, the fountain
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

// ROOM ECHO (dc_reverb.cpp): what the room sounds like - its area's material, then its size.
int EchoOf(int stage, int room, int area)
{
    switch (stage) {
    case 0:
        if (room == 0x05 || room == 0x06 || room == 0x17) return DC_REVERB_HALL;      // dining room, main hall, large gallery
        if ((room >= 0x11 && room <= 0x13) || room == 0x1B || room == 0x1C) return DC_REVERB_CLOSET;   // dressing room,
        if (room == 0x1A) return DC_REVERB_OUTDOOR;                                   // wardrobe, bathroom, shed; roofed passage
        break;
    case 1:
        if (room == 0x02 || room == 0x03 || room == 0x16) return DC_REVERB_HALL;      // the halls from above, the large library
        if (room == 0x00 || room == 0x19) return DC_REVERB_CLOSET;                    // the B1 elevator, the shed
        if (room == 0x1A || room == 0x1B) return DC_REVERB_STONE;                     // the B1 passages
        if (room == 0x18) return DC_REVERB_OUTDOOR;                                   // the heliport lookout
        break;
    case 2:
        if (room == 0x10) return DC_REVERB_METAL;                                     // the lift down to the lab
        break;
    case 3:
        if (room == 0x02 || room == 0x07 || room == 0x0B || room == 0x09 || room == 0x10) return DC_REVERB_CLOSET;
        break;                                                                        // bathrooms, storehouses
    case 4:
        if (room == 0x01) return DC_REVERB_STONE;                                     // the emergency tunnel
        break;
    }
    switch (area) {
    case OUTDOOR: return DC_REVERB_OUTDOOR;
    case CAVE: case UNDER: return DC_REVERB_STONE;
    case LAB: case POWER: return DC_REVERB_METAL;
    default: return DC_REVERB_ROOM;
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

struct Spot { float x, y, r; float col[3]; float strength; float phase; bool fire; };

uint16_t s_lumI[LH][LW];        // the cell's brightest pixel's luminance, 0..7936
uint16_t s_lumPix[LH][LW];
float s_col[CH][CW][3];
float s_meanLum = 0.2f;
Spot s_spots[MAX_SPOTS];
int s_spotCount = 0;
int s_area = MANSION;
int s_stage = -1, s_room = -1;  // the room shown (dc_atmos_open)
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
inline float LumAt(int y, int x) { return (float)s_lumI[y][x] * (1.0f / 7936.0f); }

void FindSpots(int maxSpots, float maxY, bool smallOnly, bool fires)
{
    static uint8_t taken[LH][LW];
    static uint16_t stack[LW * LH];     // y << 7 | x
    static uint16_t blob[160];
    static uint16_t order[LW * LH];
    memset(taken, 0, sizeof(taken));
    struct Cand { float score; Spot s; } cand[24];
    int candCount = 0;
    const int yLimit = (int)(maxY * LH);
    // fires sit low (a hearth, a candle on a table); the lamps' limit does not hold for them
    const int scanRows = fires ? LH * 9 / 10 : yLimit;

    // the cells bright enough to start from, brightest first: 32 buckets by brightness (the
    // order inside a bucket does not matter), no sorting and no division
    static uint16_t bucket[32][160];
    int bucketN[32];
    memset(bucketN, 0, sizeof(bucketN));
    const uint16_t floorI = (uint16_t)(0.5f * 7936.0f);
    for (int y = 0; y < scanRows; y++)
        for (int x = 0; x < LW; x++) {
            const uint16_t l = s_lumI[y][x];
            if (l < floorI) continue;
            const int b = 31 - ((l - floorI) * 32) / (7937 - floorI);
            if (bucketN[b] < 160) bucket[b][bucketN[b]++] = (uint16_t)(y << 7 | x);
        }
    int orderCount = 0;
    for (int b = 0; b < 32 && orderCount < 600; b++)
        for (int i = 0; i < bucketN[b] && orderCount < 600; i++) order[orderCount++] = bucket[b][i];

    for (int o = 0; o < orderCount && candCount < 24; o++) {
        const int bx = order[o] & 127, by = order[o] >> 7;
        if (taken[by][bx]) continue;
        const float l = LumAt(by, bx);
        float r, g, b;
        Ps1Rgb(s_lumPix[by][bx], &r, &g, &b);
        const float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b));
        // a lamp: near white, bright; a fire: orange, a little less bright
        const bool lamp = l >= 0.74f && mn >= mx * 0.62f && by < yLimit;
        const bool fire = fires && !lamp && r >= 0.75f && g >= 0.3f * r && g <= 0.7f * r && b <= 0.35f * r && l >= 0.5f;
        // its blob: cells over 60% of it, joined side to side
        int n = 0, sp = 0;
        bool tooBig = false;
        const uint16_t edgeI = (uint16_t)(s_lumI[by][bx] * 0.6f);
        stack[sp++] = (uint16_t)(by << 7 | bx);
        taken[by][bx] = 1;
        while (sp > 0) {
            const int c = stack[--sp], cx = c & 127, cy = c >> 7;
            if (n < 160) blob[n] = (uint16_t)c;
            if (++n > 150) tooBig = true;
            const int nb[4][2] = { { cx + 1, cy }, { cx - 1, cy }, { cx, cy + 1 }, { cx, cy - 1 } };
            for (int k = 0; k < 4; k++) {
                const int x = nb[k][0], y = nb[k][1];
                if (x < 0 || y < 0 || x >= LW || y >= LH || taken[y][x] || s_lumI[y][x] <= edgeI) continue;
                taken[y][x] = 1;
                stack[sp++] = (uint16_t)(y << 7 | x);
            }
        }
        if (!lamp && !fire) continue;
        if (tooBig) continue;                                    // a lit wall, the sky
        int x0 = LW, x1 = 0, y0 = LH, y1 = 0;
        for (int i = 0; i < n && i < 160; i++) {
            const int x = blob[i] & 127, y = blob[i] >> 7;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
        const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
        const int lo = bw < bh ? bw : bh, hi = bw < bh ? bh : bw;
        if ((float)hi > 3.5f * lo + 1.0f || (float)n < 0.3f * bw * bh) continue;   // a line, a railing
        if (smallOnly && n > 30) continue;
        if (fire && n > 60) continue;
        if (lamp && n > 30 && (mn < mx * 0.82f || l < 0.9f)) continue;   // a big lamp must be white-hot
        // what is around it: dark enough, and its colour is the glow's
        float ring = 0.0f, rr = 0.0f, rg = 0.0f, rb = 0.0f;
        int rn = 0;
        for (int y = y0 - 4; y <= y1 + 4; y++) {
            for (int x = x0 - 4; x <= x1 + 4; x++) {
                if (x >= x0 - 2 && x <= x1 + 2 && y >= y0 - 2 && y <= y1 + 2) continue;
                if (x < 0 || y < 0 || x >= LW || y >= LH) continue;
                ring += LumAt(y, x);
                float cr, cg, cb;
                Ps1Rgb(s_lumPix[y][x], &cr, &cg, &cb);
                rr += cr; rg += cg; rb += cb;
                rn++;
            }
        }
        if (rn == 0) continue;
        ring /= rn;
        if (ring > l * 0.55f) continue;
        Cand& c = cand[candCount++];
        c.score = (l - ring) * sqrtf((float)n);
        // in the 640x480 picture
        c.s.x = (float)(x0 + x1 + 1) * 4.0f;
        c.s.y = (float)(y0 + y1 + 1) * 4.0f;
        // the halo stays close to the lamp: a big lamp's glow spread over half a wall washed the lit
        // side of Capcom's own hard shadows brighter and made their edges starker (the cave door)
        c.s.r = fminf(2.0f * (14.0f + 6.0f * sqrtf((float)n)), 80.0f);
        c.s.fire = fire;
        if (fire) {
            c.s.col[0] = 1.0f; c.s.col[1] = 0.62f; c.s.col[2] = 0.30f;
        } else {
            // the glow's colour: the light it throws on what is around it, at full strength
            const float m = fmaxf(rr, fmaxf(rg, rb));
            const float k = m > 0.0f ? 1.0f / m : 1.0f;
            c.s.col[0] = 0.35f + 0.65f * rr * k;
            c.s.col[1] = 0.35f + 0.65f * rg * k;
            c.s.col[2] = 0.35f + 0.65f * rb * k;
        }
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

// ---- moonlight: the big windows, placed by eye (640x480 picture) ---------------------------
// stage, room, camera; the window's lower edge (tx0..tx1 at ty) and where the light lands (bx0..bx1 at by).
struct Beam { uint8_t stage, room, cam; int16_t tx0, tx1, ty, bx0, bx1, by; };
const Beam kBeams[] = {
    { 0, 0x06, 0, 236, 404, 112, 214, 400, 330 },     // the main hall's fan window, onto the landing
    { 0, 0x05, 2, 258, 302, 150, 214, 354, 330 },     // the dining room's stained glass, onto the table
    { 0, 0x0B, 1, 298, 358, 148, 246, 372, 400 },     // the east stairs' window
    { 1, 0x02, 1, 208, 252, 160, 176, 300, 330 },     // the dining room seen from the gallery above
    { 1, 0x02, 2, 234, 294, 234, 196, 336, 420 },
    { 1, 0x02, 4, 556, 618, 280, 478, 622, 470 },
    { 1, 0x03, 0, 318, 398, 140, 262, 420, 380 },     // the 2F hall's stained glass, down the stairs
};
int s_beam = -1;
float s_beamCol[3];

// ---- lightning (ULTRA, dc_storm.cpp): a strike's light through the windows, or the whole sky
// outdoors. Two flashes and a faint third, as a real strike flickers along its channel.
uint32_t s_boltMs = 0;          // when the strike began (0 = none)
float s_boltK = 1.0f;           // how bright: a near strike 1, a far one's faint glow 0.3
uint32_t s_boltHold = 0;        // a test script's held strike (to photograph): full until then

float Bolt(uint32_t now)
{
    if (s_boltHold != 0) {
        if ((int32_t)(now - s_boltHold) < 0) return 1.0f;
        s_boltHold = 0;
    }
    if (s_boltMs == 0) return 0.0f;
    const float t = (float)(now - s_boltMs) * 0.001f;
    if (t > 0.9f) { s_boltMs = 0; return 0.0f; }
    if (t < 0.04f) return s_boltK * t / 0.04f;
    if (t < 0.13f) return s_boltK * (1.0f - (t - 0.04f) / 0.09f * 0.85f);
    if (t < 0.19f) return s_boltK * 0.15f;
    if (t < 0.23f) return s_boltK * (0.15f + (t - 0.19f) / 0.04f * 0.6f);
    if (t < 0.50f) return s_boltK * 0.75f * (1.0f - (t - 0.23f) / 0.27f);
    if (t < 0.58f) return 0.0f;
    if (t < 0.62f) return s_boltK * 0.3f;
    return s_boltK * 0.3f * (1.0f - (t - 0.62f) / 0.28f);
}

// ---- water: where it throws its light on the walls ----------------------------------------
const struct { uint8_t stage, room; uint16_t cams; } kWater[] = {
    { 1, 0x0A, 0xFFFF },        // the study's aquarium
    { 2, 0x01, 0xFFFF },        // the water gate
    { 2, 0x02, 0xFFFF },        // the falls
    { 2, 0x05, (1 << 2) | (1 << 4) | (1 << 6) | (1 << 7) },   // the fountain's pool
    { 3, 0x0D, 0xFFFF },        // the water tank
    { 3, 0x0E, 0xFFFF },
};
bool s_water = false;

// ---- flicker ---------------------------------------------------------------------------
float s_spotLevel[MAX_SPOTS];   // this frame
float s_dim = 1.0f;             // the whole picture, this frame (a brown-out)
float s_lightAvg = 1.0f;        // the lamps' mean level, for the models
uint32_t s_eventFrom = 0, s_eventTo = 0, s_nextEvent = 0;
int s_eventSpot = -1;
bool s_eventSparked = false;

float Wobble(float t)           // smooth, never repeating
{
    return 0.5f * sinf(t * 1.0f) + 0.3f * sinf(t * 2.7f + 1.3f) + 0.2f * sinf(t * 6.1f + 4.1f);
}

uint32_t RandMs(uint32_t lo, uint32_t hi) { return lo + (uint32_t)rand() % (hi - lo); }
float Frand(float lo, float hi) { return lo + (hi - lo) * (float)(rand() % 10000) * 0.0001f; }

void SparksAt(float x, float y);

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
        if (s_eventSpot >= 0 && s_spots[s_eventSpot].fire) s_eventSpot = -1;
        s_eventSparked = false;
        s_nextEvent = s_eventTo + RandMs(120000, 300000);
    }
    const bool event = now >= s_eventFrom && now < s_eventTo;
    // a failing tube spits a few sparks as it goes
    if (event && kind == F_FLUOR && s_eventSpot >= 0 && !s_eventSparked) {
        s_eventSparked = true;
        SparksAt(s_spots[s_eventSpot].x, s_spots[s_eventSpot].y);
    }
    const bool off = event && (rand() % 100) < 40;
    s_dim = 1.0f;
    float sum = 0.0f;
    for (int i = 0; i < s_spotCount; i++) {
        const float ph = s_spots[i].phase;
        float v = 1.0f;
        if (s_spots[i].fire) {
            // flame moves all the time: that is what makes it read as fire
            v = 1.0f + 0.10f * Wobble(t * 6.0f + ph) + 0.05f * sinf(t * 21.0f + ph * 3.0f);
        } else {
            switch (kind) {
            case F_WIRE: v = 1.0f + 0.025f * Wobble(t * 1.3f + ph); break;
            case F_BULB: v = 1.0f + 0.04f * sinf(t * 0.9f + ph); break;
            default: break;
            }
            // an old house's wiring takes every lamp with it; a tube or a bulb goes on its own
            if (off && (kind == F_WIRE || i == s_eventSpot)) v = 0.4f;
        }
        s_spotLevel[i] = v;
        sum += v;
    }
    if (off) s_dim = kind == F_WIRE ? 0.93f : 0.97f;
    s_lightAvg = s_spotCount > 0 ? sum / (float)s_spotCount : 1.0f;
}

// ---- moving things ---------------------------------------------------------------------
#define MAX_PARTS 40
struct Part { float x, y, vx, vy, size, phase, life; };
Part s_parts[MAX_PARTS];
int s_partCount = 0;
int s_partsKind = -1;

// smoke from a shot, sparks from a tube: short-lived, each its own age
#define MAX_PUFFS 16
struct Puff { float x, y, vx, vy, age, life, size; bool spark; };
Puff s_puffs[MAX_PUFFS];
int s_puffNext = 0;

void AddPuff(const Puff& p)
{
    s_puffs[s_puffNext] = p;
    s_puffNext = (s_puffNext + 1) % MAX_PUFFS;
}

void SparksAt(float x, float y)
{
    for (int i = 0; i < 7; i++)
        AddPuff({ x + Frand(-12.0f, 12.0f), y + 6.0f, Frand(-70.0f, 70.0f), Frand(-40.0f, 30.0f), 0.0f,
                  Frand(0.35f, 0.7f), Frand(2.0f, 3.5f), true });
}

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
    if (gx < 0.0f) gx = 0.0f;
    if (gx > CW - 1.001f) gx = CW - 1.001f;
    if (gy < 0.0f) gy = 0.0f;
    if (gy > CH - 1.001f) gy = CH - 1.001f;
    const int ix = (int)gx, iy = (int)gy;
    const float fx = gx - ix, fy = gy - iy;
    for (int k = 0; k < 3; k++) {
        const float a = s_col[iy][ix][k] * (1 - fx) + s_col[iy][ix + 1][k] * fx;
        const float b = s_col[iy + 1][ix][k] * (1 - fx) + s_col[iy + 1][ix + 1][k] * fx;
        c[k] = a * (1 - fy) + b * fy;
    }
}

// The lamp that lights a point of the picture most, and how much (which = -1: none near).
float NearestLamp(float x, float y, int* which, float reach)
{
    float best = 0.0f;
    *which = -1;
    for (int i = 0; i < s_spotCount; i++) {
        const float dx = x - s_spots[i].x, dy = y - s_spots[i].y;
        const float d = sqrtf(dx * dx + dy * dy);
        if (d >= reach) continue;
        const float f = 1.0f - d / reach;
        const float w = f * f * (s_spots[i].strength / 0.26f) * s_spotLevel[i];
        if (w > best) { best = w; *which = i; }
    }
    return best;
}

// ---- drawing ---------------------------------------------------------------------------
}  // namespace
extern int dc_tex_twiddle_next;     // MarniDX_PVR.cpp: the next texture made is twiddled (drawn smoothed)
namespace {
MarniHandle s_glowTex = MARNI_NULL_HANDLE;    // white, a soft round alpha
MarniHandle s_edgeTex = MARNI_NULL_HANDLE;    // white, alpha growing towards the corners
MarniHandle s_vigTex = MARNI_NULL_HANDLE;     // grey: 1 in the middle, the area's edge value at the corners
MarniHandle s_waterTex = MARNI_NULL_HANDLE;   // a tiling net of soft bright lines
MarniHandle s_whiteTex = MARNI_NULL_HANDLE;
float s_vigEdge = -1.0f;

float EdgeRamp(int x, int y)
{
    // an ellipse over the 4:3 picture: 0 in the middle, 1 at the corners
    const float dx = (x + 0.5f) / 32.0f - 1.0f, dy = (y + 0.5f) / 32.0f - 1.0f;
    const float d = sqrtf(dx * dx + dy * dy) * 0.7071f;
    float a = (d - 0.42f) / 0.58f;
    if (a < 0.0f) a = 0.0f;
    if (a > 1.0f) a = 1.0f;
    return a * a * (3.0f - 2.0f * a);
}

void MakeTextures(void)
{
    static uint8_t px[64 * 64 * 4];
    if (s_glowTex == MARNI_NULL_HANDLE) {
        for (int y = 0; y < 64; y++) {
            for (int x = 0; x < 64; x++) {
                const float dx = (x + 0.5f) / 32.0f - 1.0f, dy = (y + 0.5f) / 32.0f - 1.0f;
                const float d2 = dx * dx + dy * dy;
                const float a = d2 >= 1.0f ? 0.0f : expf(-d2 * 3.2f) * (1.0f - d2);
                uint8_t* p = px + (y * 64 + x) * 4;
                p[0] = p[1] = p[2] = 255;
                p[3] = (uint8_t)(a * 255.0f);
            }
        }
        s_glowTex = (dc_tex_twiddle_next = 1, Marni_DX()->CreateTexture(64, 64, 32, px, NULL, NULL));
        for (int y = 0; y < 64; y++) {
            for (int x = 0; x < 64; x++) {
                uint8_t* p = px + (y * 64 + x) * 4;
                p[0] = p[1] = p[2] = 255;       // white: the draw's colour is what shows
                p[3] = (uint8_t)(EdgeRamp(x, y) * 255.0f);
            }
        }
        s_edgeTex = (dc_tex_twiddle_next = 1, Marni_DX()->CreateTexture(64, 64, 32, px, NULL, NULL));
        // water light: two crossing wavy line sets, period 64 both ways so it tiles
        for (int y = 0; y < 64; y++) {
            for (int x = 0; x < 64; x++) {
                const float u = x / 64.0f * 6.2832f, v = y / 64.0f * 6.2832f;
                const float a1 = fabsf(sinf(3.0f * u + 0.9f * sinf(2.0f * v)));
                const float a2 = fabsf(sinf(3.0f * v + 0.9f * sinf(2.0f * u + 1.0f)));
                float a = 1.0f - fminf(a1, a2);
                a = a * a * a * a;
                uint8_t* p = px + (y * 64 + x) * 4;
                p[0] = p[1] = p[2] = 255;
                p[3] = (uint8_t)(a * 255.0f);
            }
        }
        s_waterTex = (dc_tex_twiddle_next = 1, Marni_DX()->CreateTexture(64, 64, 32, px, NULL, NULL));
        s_whiteTex = Marni_DX()->WhiteTexture();
    }
    if (s_vigEdge != s_look->edge) {
        // one multiply does the area's tint and the darker edges together
        s_vigEdge = s_look->edge;
        if (s_vigTex != MARNI_NULL_HANDLE) Marni_DX()->DestroyTexture(s_vigTex);
        for (int y = 0; y < 64; y++) {
            for (int x = 0; x < 64; x++) {
                const uint8_t g = (uint8_t)((1.0f - EdgeRamp(x, y) * (1.0f - s_vigEdge)) * 255.0f);
                uint8_t* p = px + (y * 64 + x) * 4;
                p[0] = p[1] = p[2] = g;
                p[3] = 255;
            }
        }
        s_vigTex = (dc_tex_twiddle_next = 1, Marni_DX()->CreateTexture(64, 64, 32, px, NULL, NULL));
    }
}

inline uint32_t Argb(float a, float r, float g, float b)
{
    auto c = [](float v) { return (uint32_t)(v <= 0.0f ? 0 : v >= 1.0f ? 255 : (int)(v * 255.0f)); };
    return (c(a) << 24) | (c(r) << 16) | (c(g) << 8) | c(b);
}

// The soft blob (s_glowTex) drawn as an eight-sided shape, not a square. The blob is round and
// its outer ring is empty: stored with 16 levels of alpha, nothing is left of it past 0.84 of
// its radius. A console's chip still blends every pixel of the square, corners and ring and
// all, and outdoors nine mist patches of 340 to 540 pixels across lay three and a half screens
// of that over the picture (Brian's video: 20 frames a second with the work done in 25 ms).
// The octagon around 0.86 of the radius shows the same blob on 61% of the pixels.
void Blob(float x, float y, float hw, float hh, float a, const float* col, MarniBlend blend)
{
    static const float kx[8] = {  0.8601f,  0.3563f, -0.3563f, -0.8601f, -0.8601f, -0.3563f,  0.3563f,  0.8601f };
    static const float ky[8] = {  0.3563f,  0.8601f,  0.8601f,  0.3563f, -0.3563f, -0.8601f, -0.8601f, -0.3563f };
    float v[18][8];
    for (int t = 0; t < 6; t++) {
        const int c[3] = { 0, t + 1, t + 2 };
        for (int k = 0; k < 3; k++) {
            float* o = v[t * 3 + k];
            o[0] = x + kx[c[k]] * hw; o[1] = y + ky[c[k]] * hh;
            o[2] = 0.5f + 0.5f * kx[c[k]]; o[3] = 0.5f + 0.5f * ky[c[k]];
            o[4] = col[0]; o[5] = col[1]; o[6] = col[2]; o[7] = a;
        }
    }
    Marni_DX()->DrawTriangles(&v[0][0], 6, s_glowTex, MARNI_SAMPLER_LINEAR, blend);
}

void Dot(float x, float y, float r, float a, const float* col, MarniBlend blend)
{
    if (a <= 0.004f) return;
    if (r >= 24.0f) { Blob(x, y, r, r, a, col, blend); return; }
    Marni_DX()->DrawSprite(x - r, y - r, 2.0f * r, 2.0f * r, 0.0f, 0.0f, 1.0f, 1.0f,
                           Argb(a, col[0], col[1], col[2]), s_glowTex, MARNI_SAMPLER_LINEAR, blend);
}

void Glow(float x, float y, float r, float a, const float* col) { Dot(x, y, r, a, col, MARNI_BLEND_ADD_ALPHA); }

void DrawBeam(const Beam& b, float a)
{
    // a soft-sided band from the window to the floor: the glow texture's middle row across it,
    // full at the window, still most of it halfway, gone where it lands
    const float* c = s_beamCol;
    const float mx0 = (b.tx0 + b.bx0) * 0.5f, mx1 = (b.tx1 + b.bx1) * 0.5f, my = (b.ty + b.by) * 0.5f;
    const float am = a * 0.7f;
    const float v[12][8] = {
        { (float)b.tx0, (float)b.ty, 0.0f, 0.5f, c[0], c[1], c[2], a },
        { (float)b.tx1, (float)b.ty, 1.0f, 0.5f, c[0], c[1], c[2], a },
        { mx0, my, 0.0f, 0.5f, c[0], c[1], c[2], am },
        { mx0, my, 0.0f, 0.5f, c[0], c[1], c[2], am },
        { (float)b.tx1, (float)b.ty, 1.0f, 0.5f, c[0], c[1], c[2], a },
        { mx1, my, 1.0f, 0.5f, c[0], c[1], c[2], am },
        { mx0, my, 0.0f, 0.5f, c[0], c[1], c[2], am },
        { mx1, my, 1.0f, 0.5f, c[0], c[1], c[2], am },
        { (float)b.bx0, (float)b.by, 0.0f, 0.5f, c[0], c[1], c[2], 0.0f },
        { (float)b.bx0, (float)b.by, 0.0f, 0.5f, c[0], c[1], c[2], 0.0f },
        { mx1, my, 1.0f, 0.5f, c[0], c[1], c[2], am },
        { (float)b.bx1, (float)b.by, 1.0f, 0.5f, c[0], c[1], c[2], 0.0f },
    };
    Marni_DX()->DrawTriangles(&v[0][0], 4, s_glowTex, MARNI_SAMPLER_LINEAR, MARNI_BLEND_ADD_ALPHA);
}

void DrawWater(float t)
{
    // ONE layer of the net, drifting, its tile corners swaying so the lines bend, and brighter
    // and fainter in slow patches so the eye does not find the tiles.
    // (It was two flat layers crossing: two whole screens of see-through pixels. Outdoors, on
    // top of the mist, the tint and the pool's own surface, that was 4.7 screens at the water
    // gate and a real console's chip fell to 20 pictures a second: the [FILL] trace line.)
    static const float kCol[3] = { 0.75f, 0.95f, 1.0f };
    const float sz = 200.0f;
    float ox = fmodf(t * 9.0f, sz), oy = fmodf(t * 4.0f, sz);
    if (ox > 0.0f) ox -= sz;
    if (oy > 0.0f) oy -= sz;
    const float a = 0.13f + 0.03f * sinf(t * 0.7f);
    static float v[20 * 6][8];
    int n = 0;
    for (float y = oy; y < 480.0f && n < 20 * 6; y += sz)
        for (float x = ox; x < 640.0f && n < 20 * 6; x += sz) {
            float c[4][3];
            for (int k = 0; k < 4; k++) {
                const float px = x + (k & 1) * sz, py = y + (k >> 1) * sz;
                c[k][0] = px + 26.0f * sinf(t * 0.9f + py * 0.013f) + 10.0f * sinf(t * 1.7f + px * 0.019f);
                c[k][1] = py + 22.0f * sinf(t * 0.7f + px * 0.011f) + 9.0f * sinf(t * 1.3f + py * 0.017f);
                c[k][2] = a * (0.62f + 0.38f * sinf(t * 0.5f + px * 0.0061f - py * 0.0047f) + 0.30f * sinf(t * 0.8f - px * 0.0033f + py * 0.0079f));
                if (c[k][2] < 0.0f) c[k][2] = 0.0f;
            }
            static const int kOrder[6] = { 0, 1, 2, 2, 1, 3 };
            for (int k = 0; k < 6; k++, n++) {
                const int q = kOrder[k];
                v[n][0] = c[q][0]; v[n][1] = c[q][1];
                v[n][2] = (float)(q & 1); v[n][3] = (float)(q >> 1);
                v[n][4] = kCol[0]; v[n][5] = kCol[1]; v[n][6] = kCol[2]; v[n][7] = c[q][2];
            }
        }
    Marni_DX()->DrawTriangles(&v[0][0], n / 3, s_waterTex, MARNI_SAMPLER_LINEAR, MARNI_BLEND_ADD_ALPHA);
}

float s_flashX = 0.0f, s_flashY = 0.0f, s_flashK = 0.0f;
uint32_t s_flashMs = 0;
uint32_t s_lastMs = 0;

bool Danger(void)
{
    // the status screen's DANGER (as the memory card's heartbeat reads it, vmu_lcd.cpp)
    const int health = g_playerEntity.health, quarter = g_playerEntity.maxHealth >> 2;
    return health > 0 && quarter > 0 && (health - 1) / quarter == 0;
}

}  // namespace

// ---- the hooks -------------------------------------------------------------------------
void dc_atmos_capture(const uint16_t* ps1, int w, int h, int stage, int room, int camera)
{
    if (ps1 == NULL || w < 320 || h < 240) { s_roomPicture = false; return; }
    const uint64_t t0 = timer_us_gettime64();
    stage %= 5;
    // one pass: each 4x4 cell's brightest pixel, each 16x16 cell's colour sum (integers)
    static uint32_t sum[CH][CW][3];
    memset(sum, 0, sizeof(sum));
    memset(s_lumI, 0, sizeof(s_lumI));
    // every other pixel each way: a lamp's bright core is wider than a pixel, and a quarter of
    // the reads keeps the camera change quick
    for (int y = 0; y < 240; y += 2) {
        const uint16_t* row = ps1 + y * w;
        uint16_t* lrow = s_lumI[y >> 2];
        uint16_t* prow = s_lumPix[y >> 2];
        uint32_t* srow = sum[y >> 4][0];
        for (int x = 0; x < 320; x += 2) {
            const uint16_t p = row[x];
            const uint32_t r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
            const uint16_t l = (uint16_t)(77 * r + 150 * g + 29 * b);     // 0..7936
            if (l >= lrow[x >> 2]) { lrow[x >> 2] = l; prow[x >> 2] = p; }
            uint32_t* s = srow + (x >> 4) * 3;
            s[0] += r; s[1] += g; s[2] += b;
        }
    }
    float total = 0.0f;
    for (int y = 0; y < CH; y++) {
        for (int x = 0; x < CW; x++) {
            for (int k = 0; k < 3; k++) {
                uint32_t v = 0;
                int n = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        const int yy = y + dy, xx = x + dx;
                        if (yy < 0 || xx < 0 || yy >= CH || xx >= CW) continue;
                        v += sum[yy][xx][k];
                        n++;
                    }
                s_col[y][x][k] = (float)v / (n * 64.0f * 31.0f);
            }
            total += Lum(s_col[y][x][0], s_col[y][x][1], s_col[y][x][2]);
        }
    }
    s_meanLum = total / (CW * CH);

    s_area = AreaOf(stage, room);
    s_stage = stage;
    s_room = room;
    s_look = &kLooks[s_area];
    dc_reverb_kind(EchoOf(stage, room, s_area));
    int mode = 0;
    for (size_t i = 0; i < sizeof(kSpotFix) / sizeof(kSpotFix[0]); i++)
        if (kSpotFix[i].stage == stage && kSpotFix[i].room == room && (kSpotFix[i].cams >> camera & 1)) mode = kSpotFix[i].mode;
    s_spotCount = 0;
    const bool fires = s_area == MANSION || s_area == COLD || s_area == GUARD || s_area == ATTIC;
    if (mode != SPOTS_NONE && s_look->spots > 0) FindSpots(s_look->spots, s_look->spotMaxY, mode == SPOTS_SMALL, fires);
    for (int i = 0; i < s_spotCount; i++) s_spotLevel[i] = 1.0f;
    if (s_partsKind != s_look->parts) {
        s_partsKind = s_look->parts;
        s_partCount = s_look->count < MAX_PARTS ? s_look->count : MAX_PARTS;
        for (int i = 0; i < s_partCount; i++) SeedPart(s_parts[i], s_partsKind, true);
    }
    s_beam = -1;
    for (size_t i = 0; i < sizeof(kBeams) / sizeof(kBeams[0]); i++) {
        if (kBeams[i].stage != stage || kBeams[i].room != room || kBeams[i].cam != camera) continue;
        s_beam = (int)i;
        // moonlight, coloured by the glass it comes through
        float c[3];
        ColourAt((kBeams[i].tx0 + kBeams[i].tx1) * 0.5f, kBeams[i].ty - 20.0f, c);
        const float m = fmaxf(c[0], fmaxf(c[1], c[2]));
        for (int k = 0; k < 3; k++) {
            const float moon = k == 0 ? 0.70f : k == 1 ? 0.82f : 1.0f;
            s_beamCol[k] = 0.55f * moon + 0.45f * (m > 0.01f ? c[k] / m : moon);
        }
    }
    s_water = false;
    for (size_t i = 0; i < sizeof(kWater) / sizeof(kWater[0]); i++)
        if (kWater[i].stage == stage && kWater[i].room == room && (kWater[i].cams >> camera & 1)) s_water = true;
    s_roomPicture = true;
    int fireCount = 0;
    for (int i = 0; i < s_spotCount; i++) fireCount += s_spots[i].fire;
    printf("[ATMOS] stage %d room %02X camera %d: area %d, %d lamps (%d fires)%s%s, mean %.2f, %lu us\n", stage, room,
           camera, s_area, s_spotCount, fireCount, s_beam >= 0 ? ", moonlight" : "", s_water ? ", water" : "",
           (double)s_meanLum, (unsigned long)(timer_us_gettime64() - t0));
}

void dc_atmos_picture(void) { s_roomPicture = false; }
void dc_atmos_bg_drawn(void) { s_bgThisFrame = s_roomPicture; }

// A model's light: the picture's colour where it stands (mul), and the nearest lamp as one
// more light (dir: the way its light travels, view space; col). Returns 1 when there is a lamp.
// view: the model's position in view space; (cx, cy) the picture's centre, kx / ky the
// projection's scale each way (picture x = cx + vx * kx / vz).
int dc_atmos_object(const float view[3], float cx, float cy, float kx, float ky, float mul[3], float dir[3], float col[3])
{
    mul[0] = mul[1] = mul[2] = 1.0f;
    if (g_dcSet.atmos == 0 || !s_bgThisFrame) return 0;
    const float vz = view[2];
    const float sx = cx + view[0] * kx / vz, sy = cy - view[1] * ky / vz;
    // the light around where they stand: the picture about them and the floor below, not only
    // what is right behind them (a dark doorway at their back cut them out of the room)
    float c[3] = { 0.0f, 0.0f, 0.0f };
    static const float kAround[5][2] = { { 0, 0 }, { -70, 0 }, { 70, 0 }, { -40, 70 }, { 40, 70 } };
    for (int a = 0; a < 5; a++) {
        float ca[3];
        ColourAt(sx + kAround[a][0], sy + kAround[a][1], ca);
        c[0] += ca[0] * 0.2f; c[1] += ca[1] * 0.2f; c[2] += ca[2] * 0.2f;
    }
    // brighter or darker than the picture as a whole, there: a softened share of it
    const float l = Lum(c[0], c[1], c[2]);
    float k = sqrtf((l + 0.04f) / (s_meanLum + 0.04f));
    if (k < 0.78f) k = 0.78f;
    if (k > 1.18f) k = 1.18f;
    k = 1.0f + (k - 1.0f) * 0.5f;
    // and its colour, a little
    const float m = l > 0.02f ? 1.0f / l : 0.0f;
    // distance: the far side of the room takes them into its darkness
    float haze = (vz - 4000.0f) * (1.0f / 16000.0f);
    if (haze < 0.0f) haze = 0.0f;
    if (haze > 1.0f) haze = 1.0f;
    const float light = k * (1.0f - 0.2f * haze) * s_dim * (1.0f + 0.35f * (s_lightAvg - 1.0f));
    // a strike: the whole of them lit a moment, cold white (more outdoors than through a window)
    const float bolt = Bolt((uint32_t)timer_ms_gettime64()) * (s_area == OUTDOOR ? 0.9f : s_beam >= 0 ? 0.5f : 0.0f);
    for (int i = 0; i < 3; i++) {
        float t = 1.0f + (c[i] * m - 1.0f) * 0.12f;
        if (t < 0.85f) t = 0.85f;
        if (t > 1.15f) t = 1.15f;
        mul[i] = light * t + bolt * (i == 2 ? 1.0f : 0.85f);
    }
    // the lamp: taken to hang at the model's own depth, where the picture shows it, so its
    // light comes from that side (and from above, for a lamp up a wall)
    int best = -1;
    float bestW = 0.0f, bestD[2] = { 0.0f, 0.0f };
    for (int i = 0; i < s_spotCount; i++) {
        const Spot& s = s_spots[i];
        // how near, measured on the picture (as the shadows are); which way, in view space
        const float px = sx - s.x, py = sy - s.y;
        const float dp = sqrtf(px * px + py * py);
        const float reach = s.fire ? 380.0f : 320.0f;
        if (dp >= reach) continue;
        const float lx = (s.x - cx) * vz / kx, ly = -(s.y - cy) * vz / ky;
        const float dx = view[0] - lx, dy = view[1] - ly;
        const float d = sqrtf(dx * dx + dy * dy);
        if (d < 1.0f) continue;
        const float f = 1.0f - dp / reach;
        const float w = f * (s.strength / 0.26f) * s_spotLevel[i];
        if (w > bestW) { bestW = w; best = i; bestD[0] = dx / d; bestD[1] = dy / d; }
    }
    if (best < 0) return 0;
    const float g = 0.85f * bestW;
#ifdef RE1_DC_TRACE
    static uint32_t s_traceMs = 0;
    const uint32_t nowMs = (uint32_t)timer_ms_gettime64();
    if (nowMs - s_traceMs > 1000) { s_traceMs = nowMs; printf("[ATMOS] lamp %d lights a model at %d,%d: %.2f\n", best, (int)sx, (int)sy, (double)g); }
#endif
    dir[0] = bestD[0]; dir[1] = bestD[1]; dir[2] = 0.0f;
    for (int i = 0; i < 3; i++) col[i] = s_spots[best].col[i] * g;
    return 1;
}

// A shadow on the floor at (x, y) of the picture: the way to stretch it (a unit vector on the
// picture) and by how much (a share of its length; 0 leaves the game's round shadow).
int dc_atmos_shadow(float x, float y, float* ux, float* uy, float* amount)
{
    *amount = 0.0f;
    if (g_dcSet.atmos == 0 || !s_roomPicture) return 0;
    float lx, ly, a;
    const uint32_t now = (uint32_t)timer_ms_gettime64();
    if (now - s_flashMs < 120) {
        // the shot's flash, for an instant, throws them all away from the gun
        lx = s_flashX; ly = s_flashY;
        a = 0.9f;
    } else {
        int which;
        const float w = NearestLamp(x, y, &which, 460.0f);
        if (which < 0) return 0;
        lx = s_spots[which].x; ly = s_spots[which].y;
        const float dx = x - lx, dy = y - ly, d = sqrtf(dx * dx + dy * dy);
        const float t = d / 460.0f;
        // short right under the lamp, longest a way off, gone where its light gives out
        a = (0.3f + 1.0f * t) * (1.0f - t * t) * fminf(1.0f, w * 3.0f + 0.4f);
    }
    const float dx = x - lx, dy = y - ly, d = sqrtf(dx * dx + dy * dy);
    if (d < 1.0f || a < 0.05f) return 0;
    *ux = dx / d; *uy = dy / d; *amount = a;
#ifdef RE1_DC_TRACE
    static uint32_t s_traceMs = 0;
    if (now - s_traceMs > 1000) { s_traceMs = now; printf("[ATMOS] shadow at %d,%d stretched %.2f\n", (int)x, (int)y, (double)a); }
#endif
    return 1;
}

// For dc_storm.cpp: where the player is, as the storm hears it. 0 sealed (the labs: no weather),
// 1 indoors (a window in this shot: 2), 3 outdoors, 4 below ground (only the deepest thunder).
int dc_atmos_place(void)
{
    if (!s_roomPicture) return 0;
    switch (s_area) {
    case OUTDOOR: return 3;
    case CAVE: case UNDER: return 4;
    case LAB: case POWER: return 0;
    default: return s_beam >= 0 ? 2 : 1;
    }
}

// For dc_storm.cpp: a room open to the storm - out in it, or with big windows onto it - where the
// wind is heard all the time while no music plays (Brian, disc 12: "upstairs in the main entrance
// ... outside wind and thunder happening there all the time"; "areas where there is no music or if
// there are windows to the outside is where the atmosphere sfx work best"). 2 outdoors, 1 windows.
int dc_atmos_open(void)
{
    static const struct { uint8_t stage, room; } kOpen[] = {
        { 0, 0x06 },    // the main hall: the fan window over the door
        { 1, 0x03 },    // the main hall from the 2F landing: the stained glass over the stairs
        { 0, 0x05 },    // the dining room: its stained glass
        { 1, 0x02 },    // the dining room's gallery
        { 0, 0x08 },    // the L passage: the windows the dogs come through
        { 0, 0x0B },    // the east stairs' window
    };
    if (!s_roomPicture) return 0;
    if (s_area == OUTDOOR) return 2;
    for (size_t i = 0; i < sizeof(kOpen) / sizeof(kOpen[0]); i++)
        if (kOpen[i].stage == s_stage && kOpen[i].room == s_room) return 1;
    return 0;
}

// k: how bright, 1 a strike close by, down to 0.3 for a far one's glow on the clouds
void dc_atmos_lightning(float k)
{
    s_boltK = k;
    s_boltMs = (uint32_t)timer_ms_gettime64();
    if (s_boltMs == 0) s_boltMs = 1;
}
void dc_atmos_lightning_hold(int ms) { s_boltK = 1.0f; s_boltHold = (uint32_t)timer_ms_gettime64() + (uint32_t)ms; }

// For dc_storm.cpp: where a strike's thunder comes from - the window in this shot (pan, millibels),
// or the middle when none is
int dc_atmos_window_pan(void)
{
    if (s_beam < 0 || s_area == OUTDOOR) return 0;
    const Beam& b = kBeams[s_beam];
    return ((b.tx0 + b.tx1) / 2 - 320) * 3000 / 320;
}

void dc_atmos_muzzle(float sx, float sy, float k)
{
    const uint32_t now = (uint32_t)timer_ms_gettime64();
    if (k >= 0.99f && now - s_flashMs > 150 && g_dcSet.atmos != 0) {
        // a new shot: smoke where the gun was
        for (int i = 0; i < 4; i++)
            AddPuff({ sx + Frand(-6.0f, 6.0f), sy + Frand(-6.0f, 6.0f), Frand(-10.0f, 10.0f), Frand(-28.0f, -12.0f),
                      0.0f, Frand(1.2f, 2.0f), Frand(8.0f, 13.0f), false });
    }
    s_flashX = sx; s_flashY = sy;
    s_flashMs = now;
    if (k > s_flashK) s_flashK = k;
}

volatile uint32_t dc_atmos_us = 0;     // this frame's time in dc_atmos_draw (the PACE trace)
static void AtmosDraw(void);
void dc_storm_tick(uint32_t now);      // dc_storm.cpp: the living house (ULTRA)
void dc_atmos_draw(void)
{
    const uint64_t t0 = timer_us_gettime64();
    AtmosDraw();
    dc_atmos_us += (uint32_t)(timer_us_gettime64() - t0);
}

static void AtmosDraw(void)
{
    const uint32_t now = (uint32_t)timer_ms_gettime64();
    const float dt = s_lastMs != 0 && now - s_lastMs < 200 ? (float)(now - s_lastMs) * 0.001f : 0.033f;
    s_lastMs = now;
    const bool on = g_dcSet.atmos != 0 && s_bgThisFrame && Marni_DX() != NULL;
    s_bgThisFrame = false;
    if (!on) { s_flashK = 0.0f; return; }
    dc_storm_tick(now);
    MakeTextures();
    Flicker(now);
    const float t = (float)now * 0.001f;
    const bool full = g_dcSet.atmos >= 2;

    // moonlight through the big windows
    if (full && s_beam >= 0) DrawBeam(kBeams[s_beam], 0.42f + 0.04f * sinf(t * 0.3f));
    // a lightning strike: the window's beam blazes white and the room lifts; outdoors the whole sky
    const float bolt = g_dcSet.atmos >= 3 ? Bolt(now) : 0.0f;
    if (bolt > 0.0f) {
#ifdef RE1_DC_TRACE
        static uint32_t s_boltTrace = 0;
        if (now - s_boltTrace > 1000) { s_boltTrace = now; printf("[ATMOS] strike %.2f (area %d, window %d)\n", (double)bolt, s_area, s_beam); }
#endif
        if (s_beam >= 0) {
            const float keep[3] = { s_beamCol[0], s_beamCol[1], s_beamCol[2] };
            s_beamCol[0] = 0.85f; s_beamCol[1] = 0.90f; s_beamCol[2] = 1.0f;
            DrawBeam(kBeams[s_beam], fminf(1.0f, 1.3f * bolt));
            s_beamCol[0] = keep[0]; s_beamCol[1] = keep[1]; s_beamCol[2] = keep[2];
        }
        // a room with big windows whose window this shot does not show still lifts a little: the
        // strike's light comes in somewhere (the thunder with it is close: dc_storm.cpp)
        const float lift = s_area == OUTDOOR ? 0.42f : s_beam >= 0 ? 0.16f : dc_atmos_open() == 1 ? 0.07f : 0.0f;
        if (lift > 0.0f)
            Marni_DX()->DrawSprite(0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                   Argb(1.0f, lift * bolt * 0.85f, lift * bolt * 0.9f, lift * bolt), s_whiteTex,
                                   MARNI_SAMPLER_LINEAR, MARNI_BLEND_ADD);
    }
    // water's light on the walls
    if (s_water) DrawWater(t);
    // the lamps and fires
    for (int i = 0; i < s_spotCount; i++) {
        const Spot& s = s_spots[i];
        const float a = s.strength * s_spotLevel[i] * (s.fire ? 1.25f : 1.0f);
        Glow(s.x, s.y, s.r * (s.fire ? 2.0f : 1.5f), a, s.col);
        Glow(s.x, s.y, s.r * 0.6f, a * 0.8f, s.col);
    }
    // a shot
    if (s_flashK > 0.0f) {
        static const float warm[3] = { 1.0f, 0.82f, 0.50f };
        Glow(s_flashX, s_flashY, 150.0f, 0.55f * s_flashK, warm);
        Glow(s_flashX, s_flashY, 420.0f, 0.22f * s_flashK, warm);
        s_flashK = 0.0f;
    }
    // smoke rising and spreading; sparks falling
    for (int i = 0; i < MAX_PUFFS; i++) {
        Puff& p = s_puffs[i];
        if (p.life <= 0.0f || p.age >= p.life) continue;
        p.age += dt;
        const float f = p.age / p.life;
        if (p.spark) {
            p.vy += 420.0f * dt;
            p.x += p.vx * dt; p.y += p.vy * dt;
            static const float hot[3] = { 1.0f, 0.92f, 0.6f };
            Glow(p.x, p.y, p.size, (1.0f - f) * 0.95f, hot);
        } else {
            p.vx *= 1.0f - 0.8f * dt;
            p.x += p.vx * dt; p.y += p.vy * dt;
            float c[3];
            ColourAt(p.x, p.y, c);
            const float grey[3] = { 0.45f + c[0] * 0.8f, 0.45f + c[1] * 0.8f, 0.45f + c[2] * 0.8f };
            Dot(p.x, p.y, p.size * (1.0f + 2.2f * f), 0.30f * (1.0f - f) * (1.0f - f), grey, MARNI_BLEND_ALPHA);
        }
    }

    if (full) {
        // the air
        for (int i = 0; i < s_partCount; i++) {
            Part& p = s_parts[i];
            p.life += dt;
            p.x += (p.vx + 4.0f * sinf(t * 0.7f + p.phase)) * dt;
            p.y += (p.vy + 3.0f * sinf(t * 0.5f + p.phase * 1.7f)) * dt;
            float c[3];
            ColourAt(p.x, p.y, c);
            if (s_partsKind == P_DUST || s_partsKind == P_SPORES) {
                if (p.x < -10.0f) p.x += 660.0f;
                if (p.x > 650.0f) p.x -= 660.0f;
                if (p.y < -10.0f) p.y += 500.0f;
                if (p.y > 490.0f) p.y -= 500.0f;
                // dust shows where the light is, the moonlight too
                float l = Lum(c[0], c[1], c[2]);
                if (s_beam >= 0) {
                    const Beam& b = kBeams[s_beam];
                    if (p.y > b.ty && p.y < b.by) {
                        const float f = (p.y - b.ty) / (float)(b.by - b.ty);
                        const float x0 = b.tx0 + (b.bx0 - b.tx0) * f, x1 = b.tx1 + (b.bx1 - b.tx1) * f;
                        if (p.x > x0 && p.x < x1) l += 0.35f * (1.0f - f);
                    }
                }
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
            } else if (s_partsKind == P_MIST || s_partsKind == P_HAZE) {
                if (p.x - p.size > 640.0f || p.y < -p.size || p.y > 480.0f + p.size) SeedPart(p, s_partsKind, false);
                // mist and haze: the picture's own colour, lighter, drifting across it
                const float fade = fminf(1.0f, p.life * 0.5f);
                float col[3];
                float a;
                if (s_partsKind == P_MIST) {
                    for (int k = 0; k < 3; k++) col[k] = fminf(1.0f, c[k] * 2.0f + 0.30f + (k == 2 ? 0.06f : 0.0f));
                    a = (0.21f + 0.05f * sinf(t * 0.4f + p.phase)) * fade;
                } else {
                    for (int k = 0; k < 3; k++) col[k] = fminf(1.0f, c[k] * 1.8f + 0.18f);
                    a = (0.085f + 0.03f * sinf(t * 0.3f + p.phase)) * fade;
                }
                // where water throws its light the mist stays out: the shimmer is that view's air,
                // and the two together are more see-through pixels than the chip draws in time
                if (s_water && s_partsKind == P_MIST) continue;
                Blob(p.x, p.y, p.size, p.size * 0.6f, a, col, MARNI_BLEND_ALPHA);
            }
        }
        // moths at the lamps outside and in the guardhouse
        if (s_area == OUTDOOR || s_area == GUARD || s_area == ATTIC) {
            for (int i = 0; i < s_spotCount && i < 2; i++) {
                const Spot& s = s_spots[i];
                if (s.fire) continue;
                for (int m = 0; m < 2; m++) {
                    const float ph = s.phase + m * 2.1f;
                    const float r = 14.0f + 10.0f * sinf(t * 1.3f + ph);
                    const float x = s.x + r * cosf(t * (2.6f + m) + ph) + 4.0f * sinf(t * 11.0f + ph);
                    const float y = s.y + 0.7f * r * sinf(t * (3.1f + m) + ph * 1.3f) + 3.0f * sinf(t * 13.0f + ph);
                    const float body[3] = { s.col[0] * 0.5f, s.col[1] * 0.45f, s.col[2] * 0.4f };
                    Dot(x, y, 2.6f, 0.85f, body, MARNI_BLEND_ALPHA);
                }
            }
        }
        // the area's tint, the darker edges and a brown-out: one multiply
        const float* tn = s_look->tint;
        Marni_DX()->DrawSprite(0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                               Argb(1.0f, tn[0] * s_dim, tn[1] * s_dim, tn[2] * s_dim), s_vigTex,
                               MARNI_SAMPLER_LINEAR, MARNI_BLEND_MULTIPLY);
        // DANGER: the edges beat red, with the heart
        if (Danger()) {
            const float beat = fmodf(t * 1.25f, 1.0f);
            const float pulse = expf(-beat * 9.0f) + 0.6f * expf(-fabsf(beat - 0.22f) * 14.0f);
            Marni_DX()->DrawSprite(0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                   Argb(0.22f + 0.38f * fminf(1.0f, pulse), 0.70f, 0.02f, 0.0f), s_edgeTex,
                                   MARNI_SAMPLER_LINEAR, MARNI_BLEND_ALPHA);
        }
    } else if (s_dim < 0.999f) {
        Marni_DX()->DrawSprite(0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                               Argb(1.0f, s_dim, s_dim, s_dim), s_whiteTex, MARNI_SAMPLER_LINEAR, MARNI_BLEND_MULTIPLY);
    }
}
