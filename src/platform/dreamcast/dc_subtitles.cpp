// dc_subtitles.cpp - SUBTITLES (Dreamcast Options): the spoken lines shown at the foot of the
// picture while a voice clip plays.
//
// The words are not in the source: they live in the disc's voice\subs.txt, made from the
// player's own voice files (tools/subs_transcribe.py, read through by hand, tools/subs_build.py).
// One cue a line, tab-separated:   <clip name> <start s> <end s> <text>
// The clip name is the voice file's name without ".wav" (v001_00, P0_063, kyle01); a "|" in
// the text breaks the line; '#' starts a comment. The file is read the first time a clip
// plays with the option on, and kept.

#include <kos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "dc_settings.h"
#include "../platform.h"
#include "../../system/AssetPath.h"
#include "../../marni/MarniDX.h"
#include "../../Globals.h"           // g_pMarniDirect3D
#include "../../marni/MarniSystem.h"   // CMarniDirect3D
#include "../../game/PrintText.h"    // encodeChar


bool dc_raw_begin(MarniHandle tex);     // MarniDX_PVR.cpp
void dc_raw_quad(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t argb);

namespace {

struct Cue { const char* name; float start, end; const char* text; };

char* s_file;           // subs.txt, cut up in place
Cue* s_cues;
int s_cueCount;
bool s_loaded;          // tried (found or not)

int s_first = -1, s_last = -1;   // the playing clip's cues
uint32_t s_startMs;

void Load(void)
{
    s_loaded = true;
    char resolved[260], normalized[260];
    const char* path = ResolveAssetRoot(GAME_DATA_ROOT "voice\\subs.txt", resolved, sizeof(resolved));
    path = plat_normalize_path(path, normalized, sizeof(normalized));
    FILE* f = fopen(path, "rb");
    if (f == NULL) { printf("[SUBS] no %s\n", path); return; }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    s_file = (char*)malloc((size_t)size + 1);
    if (s_file == NULL || fread(s_file, 1, (size_t)size, f) != (size_t)size) {
        fclose(f); free(s_file); s_file = NULL; return;
    }
    fclose(f);
    s_file[size] = '\0';

    int lines = 1;
    for (long i = 0; i < size; i++) if (s_file[i] == '\n') lines++;
    s_cues = (Cue*)malloc(sizeof(Cue) * (size_t)lines);
    if (s_cues == NULL) return;
    for (char* line = s_file; line != NULL && *line != '\0';) {
        char* next = strchr(line, '\n');
        if (next != NULL) *next++ = '\0';
        char* cr = strchr(line, '\r');
        if (cr != NULL) *cr = '\0';
        char* f1 = strchr(line, '\t');
        char* f2 = f1 ? strchr(f1 + 1, '\t') : NULL;
        char* f3 = f2 ? strchr(f2 + 1, '\t') : NULL;
        if (line[0] != '#' && f3 != NULL) {
            *f1 = *f2 = *f3 = '\0';
            for (char* c = line; *c; c++) *c = (char)tolower((unsigned char)*c);
            s_cues[s_cueCount++] = { line, (float)atof(f1 + 1), (float)atof(f2 + 1), f3 + 1 };
        }
        line = next;
    }
    printf("[SUBS] %d lines\n", s_cueCount);
}

// The cue on screen now, or -1 (and the clip is over once its last line has gone).
int Current(void)
{
    if (s_first < 0 || !g_dcSet.subtitles) return -1;
    const float t = (float)((uint32_t)timer_ms_gettime64() - s_startMs) / 1000.0f;
    if (t > s_cues[s_last].end + 0.5f) { s_first = s_last = -1; return -1; }
    for (int i = s_first; i <= s_last; i++) {
        const Cue& c = s_cues[i];
        if (strcmp(c.name, s_cues[s_first].name) == 0 && t >= c.start && t < c.end) return i;
    }
    return -1;
}

// Up to three rows of 38 characters, broken at "|" or else at spaces.
int Rows(const char* text, const char* rows[3], int lens[3])
{
    int count = 0;
    const char* p = text;
    while (*p && count < 3) {
        while (*p == ' ') p++;
        const char* bar = strchr(p, '|');
        int len = bar ? (int)(bar - p) : (int)strlen(p);
        if (len > 38) {
            int cut = 38;
            while (cut > 0 && p[cut] != ' ') cut--;
            len = cut > 0 ? cut : 38;
        }
        rows[count] = p; lens[count] = len; count++;
        p += len;
        if (*p == '|') p++;
    }
    return count;
}

// One row in the game's message font (fontus: 8x14 glyphs, 18 a row from row 2, as
// PrintFormattedText and AddTintSprite pick them), twice size, centred; a dark copy 2 pixels down-right first so it reads over
// a bright background.
void Row(int y, const char* text, int len, bool raw)
{
    CMarniDirect3D* d3d = (CMarniDirect3D*)g_pMarniDirect3D;
    if (d3d == NULL) return;
    const MarniHandle tex = d3d->m_FontTexHandle;
    const float tw = (float)d3d->m_FontTexWidth, th = (float)d3d->m_FontTexHeight;
    if (tex == MARNI_NULL_HANDLE || tw <= 0.0f || th <= 0.0f) return;
    MarniDX* dx = Marni_DX();
    const int x0 = 320 - len * 8;
    if (raw && !dc_raw_begin(tex)) return;
    for (int pass = 0; pass < 2; pass++) {
        const uint32_t color = pass == 0 ? 0xFF000000u : 0xFFFFFFFFu;
        const int off = pass == 0 ? 2 : 0;
        for (int i = 0; i < len; i++) {
            const unsigned char b = pft_detail::encodeChar((unsigned char)text[i]);
            if (b == 0) continue;
            const float u = (float)((b % 18) * 8), v = (float)((b / 18 + 2) * 14);
            if (raw) dc_raw_quad((float)(x0 + i * 16 + off), (float)(y + off), 16.0f, 28.0f,
                                 u / tw, v / th, (u + 8.0f) / tw, (v + 14.0f) / th, color);
            else dx->DrawSprite((float)(x0 + i * 16 + off), (float)(y + off), 16.0f, 28.0f,
                                u / tw, v / th, (u + 8.0f) / tw, (v + 14.0f) / th,
                                color, tex, MARNI_SAMPLER_POINT, MARNI_BLEND_ALPHA);
        }
    }
}

}  // namespace

// A voice clip starts: show its lines (file name without the folder or ".wav").
void dc_subs_start(const char* clip) { dc_subs_start_at(clip, 0); }

// The same, `fromMs` into it already (a movie played from the middle).
void dc_subs_start_at(const char* clip, int fromMs)
{
    s_first = s_last = -1;
    if (!g_dcSet.subtitles) return;
    if (!s_loaded) Load();
    char name[24];
    const char* base = clip;
    for (const char* c = clip; *c; c++) if (*c == '\\' || *c == '/') base = c + 1;
    size_t n = 0;
    for (; base[n] != '\0' && base[n] != '.' && n < sizeof(name) - 1; n++) name[n] = (char)tolower((unsigned char)base[n]);
    name[n] = '\0';
    for (int i = 0; i < s_cueCount; i++) {
        if (strcmp(s_cues[i].name, name) != 0) continue;
        if (s_first < 0) s_first = i;
        s_last = i;
    }
    s_startMs = (uint32_t)timer_ms_gettime64() - (uint32_t)fromMs;
}

// The movie's clock has started: its time zero was at `zeroMs` (timer ms). The lines were timed from
// the moment the file opened, before the drive's seek and the first picture; the sound is heard later.
void dc_subs_anchor(uint32_t zeroMs) { s_startMs = zeroMs; }

void dc_subs_stop(void) { s_first = s_last = -1; }

// Called by the renderer at the end of a frame, over the game's picture and outside the
// close-up zoom (MarniDX::Present); with raw, by the movie player inside its own scene.
void dc_subs_draw_mode(bool raw)
{
    const int i = Current();
    if (i < 0) return;
    const char* rows[3]; int lens[3];
    const int count = Rows(s_cues[i].text, rows, lens);
    int y = 456 - count * 30;
    for (int k = 0; k < count; k++, y += 30) Row(y, rows[k], lens[k], raw);
}

void dc_subs_draw(void) { dc_subs_draw_mode(false); }
void dc_subs_draw_raw(void) { dc_subs_draw_mode(true); }
