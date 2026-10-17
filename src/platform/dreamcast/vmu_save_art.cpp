// vmu_save_art.cpp - how a save looks in the Dreamcast's own memory card screen.
//
// The icon is the Umbrella logo (an octagon of red and white wedges). A save also carries
// the 72x56 "eyecatch" the console shows when the file is picked: a thumbnail of the room
// the game was saved in, 16 colours (median cut, then Floyd-Steinberg), 4 VMU blocks. Its
// description reads like the game's own save list: who, where, and the time played.
//
// The thumbnail is taken from each room background as it is put on screen
// (dc_save_thumb_capture, Room.cpp load_room_bg_image): by the time the game writes a save
// the typewriter screen has replaced the picture.
#include <kos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "../../Globals.h"

#define TW 72
#define TH 56

static uint8_t s_thumb[TH][TW][3];
static bool s_thumbValid;

void dc_save_thumb_capture(const uint16_t* ps1, int w, int h)
{
    if (ps1 == NULL || w < TW || h < TH) return;
    for (int y = 0; y < TH; y++) {
        const int sy = y * h / TH, sy2 = (sy + 1 < h) ? sy + 1 : sy;
        for (int x = 0; x < TW; x++) {
            const int sx = x * w / TW, sx2 = (sx + 1 < w) ? sx + 1 : sx;
            const uint16_t p[4] = { ps1[sy * w + sx], ps1[sy * w + sx2], ps1[sy2 * w + sx], ps1[sy2 * w + sx2] };
            int r = 0, g = 0, b = 0;
            for (int k = 0; k < 4; k++) {
                r += (p[k] & 31);
                g += (p[k] >> 5) & 31;
                b += (p[k] >> 10) & 31;
            }
            s_thumb[y][x][0] = (uint8_t)(r * 255 / 124);
            s_thumb[y][x][1] = (uint8_t)(g * 255 / 124);
            s_thumb[y][x][2] = (uint8_t)(b * 255 / 124);
        }
    }
    s_thumbValid = true;
}

// ---- 16 colours by median cut -----------------------------------------------------------
static int s_sortChannel;
static int CmpChannel(const void* a, const void* b)
{
    const uint8_t* pa = &s_thumb[0][0][0] + *(const uint16_t*)a * 3;
    const uint8_t* pb = &s_thumb[0][0][0] + *(const uint16_t*)b * 3;
    return (int)pa[s_sortChannel] - (int)pb[s_sortChannel];
}

static void MedianCut(uint8_t pal[16][3])
{
    static uint16_t idx[TW * TH];
    int start[16], count[16], boxes = 1;
    for (int i = 0; i < TW * TH; i++) idx[i] = (uint16_t)i;
    start[0] = 0;
    count[0] = TW * TH;
    const uint8_t* px = &s_thumb[0][0][0];
    while (boxes < 16) {
        int best = -1, bestRange = 0, bestCh = 0;
        for (int b = 0; b < boxes; b++) {
            if (count[b] < 2) continue;
            for (int c = 0; c < 3; c++) {
                int lo = 255, hi = 0;
                for (int i = start[b]; i < start[b] + count[b]; i++) {
                    const int v = px[idx[i] * 3 + c];
                    if (v < lo) lo = v;
                    if (v > hi) hi = v;
                }
                if (hi - lo > bestRange) { bestRange = hi - lo; best = b; bestCh = c; }
            }
        }
        if (best < 0) break;
        s_sortChannel = bestCh;
        qsort(idx + start[best], (size_t)count[best], sizeof(uint16_t), CmpChannel);
        const int half = count[best] / 2;
        start[boxes] = start[best] + half;
        count[boxes] = count[best] - half;
        count[best] = half;
        boxes++;
    }
    for (int b = 0; b < 16; b++) {
        int sum[3] = { 0, 0, 0 };
        const int n = b < boxes ? count[b] : 0;
        for (int i = 0; i < n; i++)
            for (int c = 0; c < 3; c++) sum[c] += px[idx[start[b] + i] * 3 + c];
        for (int c = 0; c < 3; c++) pal[b][c] = n ? (uint8_t)(sum[c] / n) : 0;
    }
}

// The eyecatch in VMUPKG_EC_16COL form: 16 ARGB4444 colours, then 4 bits a pixel
// (left pixel in the high half of a byte). Returns false with no room seen yet.
bool dc_save_eyecatch(uint8_t* out /* 32 + 72 * 56 / 2 bytes */)
{
    if (!s_thumbValid) return false;
    uint8_t pal[16][3];
    MedianCut(pal);
    uint16_t* ec = (uint16_t*)out;
    for (int i = 0; i < 16; i++) {
        // stored as ARGB4444: round each to 4 bits, and dither against what is stored
        for (int c = 0; c < 3; c++) pal[i][c] = (uint8_t)(((pal[i][c] + 8) / 17) * 17);
        ec[i] = (uint16_t)(0xF000 | ((pal[i][0] / 17) << 8) | ((pal[i][1] / 17) << 4) | (pal[i][2] / 17));
    }
    static int err[TH + 1][TW + 2][3];
    memset(err, 0, sizeof(err));
    uint8_t* pix = out + 32;
    memset(pix, 0, TW * TH / 2);
    for (int y = 0; y < TH; y++) {
        for (int x = 0; x < TW; x++) {
            int want[3];
            for (int c = 0; c < 3; c++) {
                int v = s_thumb[y][x][c] + err[y][x + 1][c] / 16;
                want[c] = v < 0 ? 0 : v > 255 ? 255 : v;
            }
            int best = 0, bestD = 1 << 30;
            for (int i = 0; i < 16; i++) {
                const int dr = want[0] - pal[i][0], dg = want[1] - pal[i][1], db = want[2] - pal[i][2];
                const int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
                if (d < bestD) { bestD = d; best = i; }
            }
            pix[(y * TW + x) / 2] |= (x & 1) ? (uint8_t)best : (uint8_t)(best << 4);
            for (int c = 0; c < 3; c++) {
                const int e = want[c] - pal[best][c];
                err[y][x + 2][c] += e * 7;
                err[y + 1][x][c] += e * 3;
                err[y + 1][x + 1][c] += e * 5;
                err[y + 1][x + 2][c] += e * 1;
            }
        }
    }
    return true;
}

// ---- the icon: the Umbrella logo --------------------------------------------------------
void dc_save_icon(uint16_t pal[16], uint8_t icon[512])
{
    memset(pal, 0, 16 * sizeof(uint16_t));
    pal[0] = 0x0000;     // see-through
    pal[1] = 0xFE11;     // red
    pal[2] = 0xFFFF;     // white
    pal[3] = 0xF222;     // the dark rim
    memset(icon, 0, 512);
    const float R = 14.6f;
    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 32; x++) {
            const float dx = x - 15.5f, dy = 15.5f - y;
            const float ax = fabsf(dx), ay = fabsf(dy);
            float oct = ax > ay ? ax : ay;
            const float diag = (ax + ay) * 0.70710678f;
            if (diag > oct) oct = diag;
            uint8_t c = 0;
            if (oct <= R) {
                if (oct > R - 1.4f) {
                    c = 3;
                } else {
                    float deg = atan2f(dy, dx) * 57.29578f;
                    if (deg < 0) deg += 360.0f;
                    const int wedge = (int)((deg + 22.5f) / 45.0f) & 7;
                    c = (wedge & 1) ? 2 : 1;       // red wedges up, down and to the sides
                }
            }
            icon[y * 16 + x / 2] |= (x & 1) ? c : (uint8_t)(c << 4);
        }
    }
}

// ---- the description: "JILL  M.Hall 1F  1:23:45" (the game's own location names) --------
extern int GetSaveLocationIndex(int stageId, int roomId);   // SaveLoadScreen.cpp

void dc_save_description(char* out, int size)
{
    static const char* const kWhere[7] = {
        "M.Room 1F", "M.Hall 1F", "Courtyard Room B1", "Guardhouse 1F",
        "Laboratory B3", "M.Storeroom 1F", "Courtyard Path B1",
    };
    const char* who = (g_playerEntity.id & 1) ? "JILL" : "CHRIS";
    int where = GetSaveLocationIndex(g_stageId, g_roomId);
    if (where < 0 || where > 6) where = 0;
    const unsigned int secs = (unsigned int)Game_timer / 30;
    char played[16];
    snprintf(played, sizeof(played), "%u:%02u:%02u", secs / 3600, (secs / 60) % 60, secs % 60);
    // two spaces between the parts when the 31 characters allow it, one when not
    const bool roomy = strlen(who) + strlen(kWhere[where]) + strlen(played) + 4 < (size_t)size;
    snprintf(out, (size_t)size, roomy ? "%s  %s  %s" : "%s %s %s", who, kWhere[where], played);
}
