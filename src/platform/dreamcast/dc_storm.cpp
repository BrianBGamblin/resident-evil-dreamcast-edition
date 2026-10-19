// dc_storm.cpp - the living house (ATMOSPHERE ULTRA): a storm outside, the old building settling.
//
// Now and then (40-90 s apart) one sound of the house plays, chosen for where the player is
// (dc_atmos_place): indoors a creak from another room, wind at the windows, thunder rolling far
// off, rarely a groan through the wall; where this shot shows a big window, sometimes a strike -
// the window blazes (dc_atmos_lightning) and its thunder follows a second or two later; outdoors
// the wind and the strikes light the whole sky; below ground only the deepest thunder, faint.
// The labs are sealed: nothing. Never during a cutscene, a line of dialogue, a menu or a door.
//
// The sounds are CC0 recordings, cut and treated by tools/atmos_sfx.py (sources in
// docs/atmos_sounds_sources.txt), in Sound/atmos/ on the disc; the groans are the game's own.
// They load on the sound thread like the dialogue (audio.cpp: "/atmos/"), one at a time, each
// read once whole onto the sound chip (the thunder at 4.41 kHz, the wind at 7.35 kHz: under its
// 65534 frames), never streamed: nothing held in main RAM, no reads racing the music's.
#include <kos.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../Globals.h"
#include "../../marni/MarniSound.h"
#include "../../system/AssetPath.h"
#include "dc_settings.h"

int dc_atmos_place(void);
void dc_atmos_lightning(void);
void dc_atmos_lightning_hold(int ms);

namespace {

enum { FAR, NEAR, WIND, CREAK, MOAN, KINDS };
struct Kind { const char* stem; int count; int vol; };      // vol: millibels under full scale
const Kind kKinds[KINDS] = {
    { "thf", 3,  -700 },    // thunder through the walls
    { "thn", 4,  -600 },    // a strike's thunder through the glass (peaks near -11 dBFS: under the dialogue)
    { "wnd", 4, -1000 },    // a gust at the windows
    { "crk", 5, -1200 },    // the house settling
    { "mon", 2, -1500 },    // a groan next door
};

int s_bank = 0;             // the sound playing (0 = none)
uint32_t s_next = 0;        // when the next one is due
uint32_t s_thunderAt = 0;   // a strike's thunder, waiting for its sound to cross the distance
int s_last[KINDS];          // the one each kind played last (never twice running)

int Rand(int lo, int hi) { return lo + rand() % (hi - lo + 1); }

void Play(int kind, int vol)
{
    const Kind& k = kKinds[kind];
    int n = Rand(1, k.count);
    if (k.count > 1 && n == s_last[kind]) n = n % k.count + 1;
    s_last[kind] = n;
    char path[64];
    snprintf(path, sizeof(path), GAME_DATA_ROOT "sound\\atmos\\%s%d.wav", k.stem, n);
    s_bank = g_pDirectSound->CreateSound(path);
    if (s_bank == 0) return;
    g_pDirectSound->SetVol(s_bank, vol);
    g_pDirectSound->SetPan(s_bank, Rand(-2500, 2500));
    g_pDirectSound->PlaySound(s_bank, 0);
    printf("[STORM] %s%d at %d mB\n", k.stem, n, vol);
}

// A moment the house may speak in: the game running, nobody talking, no scene, menu or door.
bool Quiet(void)
{
    const uint32_t busy = MSF_DOOR_TRANSITION | MSF_ROOM_TRANSITION | MSF_MENU_PENDING | MSF_MENU_ACTIVE |
                          MSF_VOICE_PLAYING | MSF_FMV_REQUEST | MSF_CAMERA_LOCK | MSF_PLAYER_DEAD;
    return (g_main_state_flags & MSF_GAMEPLAY_ACTIVE) != 0 && (g_main_state_flags & busy) == 0;
}

int Pick(int place)
{
    // the zombies groan in the first mansion and the guardhouse; later the house is emptier
    const int stage = (int)get_stage_id() % 7;
    const bool groans = stage == 0 || stage == 1 || stage == 3;
    const int r = Rand(0, 99);
    switch (place) {
    case 1:     // indoors, no window in view
        if (r < 35) return CREAK;
        if (r < 60) return WIND;
        if (r < 88 || !groans) return FAR;
        return MOAN;
    case 2:     // indoors, a big window in this shot
        if (r < 30) return NEAR;
        if (r < 50) return CREAK;
        if (r < 72) return WIND;
        if (r < 92 || !groans) return FAR;
        return MOAN;
    case 3:     // outdoors
        if (r < 45) return WIND;
        if (r < 85) return NEAR;
        return FAR;
    case 4:     // below ground: the storm overhead, felt more than heard
        return r < 50 ? FAR : -1;
    }
    return -1;
}

}  // namespace

// Each drawn frame of a room (dc_atmos.cpp).
void dc_storm_tick(uint32_t now)
{
    if (g_dcSet.atmos < 3 || g_pDirectSound == NULL) {
        s_next = 0;
        return;
    }
    if (s_bank != 0 && g_pDirectSound->GetStatus(s_bank) == 0) {
        g_pDirectSound->DestroySound(s_bank);
        s_bank = 0;
    }
    if (s_thunderAt != 0 && (int32_t)(now - s_thunderAt) >= 0) {
        s_thunderAt = 0;
        if (s_bank == 0) Play(NEAR, kKinds[NEAR].vol + Rand(-200, 100));
    }
    if (s_next == 0) {
        s_next = now + (uint32_t)Rand(20000, 40000);       // the first a little while after ULTRA comes on
        return;
    }
    if ((int32_t)(now - s_next) < 0 || s_bank != 0 || s_thunderAt != 0) return;
    if (!Quiet()) {
        s_next = now + 4000;
        return;
    }
    const int place = dc_atmos_place();
    const int kind = Pick(place);
    s_next = now + (uint32_t)Rand(40000, 90000);
    if (kind < 0) return;
    if (kind == NEAR) {
        dc_atmos_lightning();
        s_thunderAt = now + (uint32_t)Rand(700, 2200);      // a second or two away
        printf("[STORM] lightning\n");
        return;
    }
    // below ground the thunder is far and faint
    Play(kind, kKinds[kind].vol + Rand(-300, 150) - (place == 4 ? 900 : 0));
}

// A test script's "STORM <kind>": that event now (0 far, 1 strike, 2 wind, 3 creak, 4 groan;
// 9 a strike's light held for 30 s, to photograph).
void dc_storm_test(int kind)
{
    if (kind == 9) {
        dc_atmos_lightning_hold(30000);
    } else if (kind == NEAR) {
        dc_atmos_lightning();
        s_thunderAt = (uint32_t)timer_ms_gettime64() + 1200;
    } else if (kind >= 0 && kind < KINDS && g_pDirectSound != NULL && s_bank == 0) {
        Play(kind, kKinds[kind].vol);
    }
}
