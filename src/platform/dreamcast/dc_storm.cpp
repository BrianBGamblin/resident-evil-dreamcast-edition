// dc_storm.cpp - the living house (ATMOSPHERE ULTRA): a storm outside, the old building settling.
//
// Now and then one sound of the house plays, chosen for where the player is
// (dc_atmos_place): indoors a creak from another room, wind at the windows, thunder rolling far
// off, rarely a groan through the wall; where this shot shows a big window, sometimes a strike -
// the window blazes (dc_atmos_lightning) and its thunder follows a second or two later; outdoors
// the wind and the strikes light the whole sky; below ground only the deepest thunder, faint.
// The labs are sealed: nothing. Never during a cutscene, a line of dialogue, a menu or a door.
//
// The storm is heard best where no music plays (Brian, disc 12): there the house speaks more
// often, and in a room open to it (dc_atmos_open: out in it, or big windows onto it - the main
// hall, upstairs and down) the wind outside is heard all the time - the window gusts one after
// another, on a channel of their own - and the thunder comes every 12-30 s. Under music the house
// keeps quiet, 50-100 s apart. The wind goes for a menu, a door, a movie or music, and comes back
// after. (A steady 10 s wind loop came first: on the TV it read as rain - Brian: "lets also get rid
// of the rain sfx it does not work like i thought it would".) Nothing speaks in the first seconds
// of a room.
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
int dc_atmos_open(void);
int dc_audio_music_audible(void);
void dc_atmos_lightning(void);
void dc_atmos_lightning_hold(int ms);

namespace {

enum { FAR, NEAR, WIND, CREAK, MOAN, KINDS };
struct Kind { const char* stem; int count; int vol; };      // vol: millibels under full scale
const Kind kKinds[KINDS] = {
    { "thf", 3,  -700 },    // thunder through the walls
    { "thn", 4,  -600 },    // a strike's thunder through the glass (peaks near -11 dBFS: under the dialogue)
    { "wnd", 4, -1000 },    // a gust at the windows
    { "crk", 3, -1200 },    // the house settling
    { "mon", 2, -1500 },    // a groan next door
};

int s_bank = 0;             // the sound playing (0 = none)
uint32_t s_next = 0;        // when the next one is due
uint32_t s_thunderAt = 0;   // a strike's thunder, waiting for its sound to cross the distance
int s_last[KINDS];          // the one each kind played last (never twice running)

// The wind outside, all the time (see the top): the gusts one after another, on a channel of their
// own. Levels in millibels; -10000 is off.
const int WIND_WINDOWS = -1300, WIND_OUTDOORS = -1050, WIND_UNDER_VOICE = -600, WIND_OFF = -10000;
int s_windWant = WIND_OFF;  // where the room wants it (dc_storm_tick)
uint32_t s_windSeen = 0;    // the last room frame that asked
int s_gust = 0;             // the gust playing (0 = none)
int s_gustTrim = 0;         // this gust a little up or down from the next
int s_gustLevel = WIND_OFF; // where it is now
int s_lastGust = 0;
uint32_t s_gustStart = 0, s_gustNext = 0, s_stepMs = 0;
int s_music = 0;            // dc_audio_music_audible, a few times a second
uint32_t s_musicMs = 0;
uint32_t s_quietSince = 0;  // when the game last became Quiet() (0 = it is not)
uint32_t s_enterMs = 0;     // when the room frames came back after a gap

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

// The game between doors: no scene, menu, door or death. MSF_GAMEPLAY_ACTIVE is not "playing":
// a door sets it (door_begin_transition) and the game loop clears it once the next room is up, so
// it is on only while a room comes up. Disc 12 asked for it ON, and the house spoke only as a room
// appeared (Brian: "when we first entered the dining hall ... some kind of sfx played on entry").
const uint32_t SCENE = MSF_GAMEPLAY_ACTIVE | MSF_DOOR_TRANSITION | MSF_ROOM_TRANSITION | MSF_MENU_PENDING |
                       MSF_MENU_ACTIVE | MSF_FMV_REQUEST | MSF_PLAYER_DEAD;

// A moment the house may speak in: the game between doors, nobody talking, no cutscene.
bool Quiet(void)
{
    return (g_main_state_flags & (SCENE | MSF_VOICE_PLAYING | MSF_CAMERA_LOCK)) == 0;
}

// open: dc_atmos_open() (1 big windows onto the storm, 2 out in it)
int Pick(int place, int open)
{
    // the zombies groan in the first mansion and the guardhouse; later the house is emptier
    const int stage = (int)get_stage_id() % 7;
    const bool groans = stage == 0 || stage == 1 || stage == 3;
    const int r = Rand(0, 99);
    if (open == 1 && (place == 1 || place == 2)) {     // the storm at the glass: mostly thunder
        if (r < 35) return NEAR;
        if (r < 72) return FAR;
        if (r < 86) return s_music ? WIND : FAR;    // with no music the gusts are running already
        if (r < 96 || !groans) return CREAK;
        return MOAN;
    }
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
    // a gap in the room frames (a door, a menu, a movie): a room coming up, its music still to start
    if (now - s_windSeen > 300) {
        s_enterMs = now;
        s_quietSince = 0;
    }
    if (now - s_musicMs >= 250) {
        s_musicMs = now;
        s_music = dc_audio_music_audible();
    }
    const int place = dc_atmos_place();
    const int open = dc_atmos_open();
    // the wind outside: where the room is open to the storm and nothing else is playing over it
    s_windWant = WIND_OFF;
    if (open != 0 && !s_music && now - s_enterMs >= 2000 && (g_main_state_flags & SCENE) == 0) {
        s_windWant = open == 2 ? WIND_OUTDOORS : WIND_WINDOWS;
        if (g_main_state_flags & (MSF_VOICE_PLAYING | MSF_CAMERA_LOCK)) s_windWant += WIND_UNDER_VOICE;
    }
    s_windSeen = now;
    // into such a room from a long wait set elsewhere: the storm does not keep it waiting
    if (open != 0 && !s_music && s_next != 0 && (int32_t)(s_next - now) > 30000) s_next = now + (uint32_t)Rand(6000, 15000);

    if (s_thunderAt != 0 && (int32_t)(now - s_thunderAt) >= 0) {
        s_thunderAt = 0;
        if (s_bank == 0) Play(NEAR, kKinds[NEAR].vol + Rand(-200, 100));
    }
    if (s_next == 0) {
        s_next = now + (uint32_t)Rand(20000, 40000);       // the first a little while after ULTRA comes on
        if (open != 0 && !s_music) s_next = now + (uint32_t)Rand(6000, 12000);
        return;
    }
    if (!Quiet()) s_quietSince = 0;
    else if (s_quietSince == 0) s_quietSince = now;
    if ((int32_t)(now - s_next) < 0 || s_bank != 0 || s_thunderAt != 0) return;
    if (!Quiet()) {
        s_next = now + 4000;
        return;
    }
    // never the moment a room comes up (disc 12 test: a creak as the dining room appeared, before its
    // music had started): it settles first, and the music is looked at again
    if (now - s_quietSince < 6000) return;
    s_music = dc_audio_music_audible();
    s_musicMs = now;
    const int kind = Pick(place, open);
    // heard best where no music plays: there more often, and all the time at the windows
    s_next = now + (s_music ? (uint32_t)Rand(50000, 100000) : open != 0 ? (uint32_t)Rand(12000, 30000) : (uint32_t)Rand(25000, 55000));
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

// Every pass of the main loop (main.cpp): the wind outside, gust after gust, which also has to go
// down when no room is drawn (a menu, a door, a movie: dc_storm_tick is not called then).
void dc_storm_frame(void)
{
    if (g_pDirectSound == NULL) return;
    const uint32_t now = (uint32_t)timer_ms_gettime64();
    if (now - s_stepMs < 50) return;
    s_stepMs = now;
    const int want = g_dcSet.atmos < 3 || now - s_windSeen > 300 ? WIND_OFF : s_windWant;
    if (s_gust != 0 && g_pDirectSound->GetStatus(s_gust) == 0) {
        g_pDirectSound->DestroySound(s_gust);
        s_gust = 0;
        // over; or, gone at once, there was no room on the chip for it: not again for a while
        s_gustNext = now + (now - s_gustStart < 1000 ? 20000u : (uint32_t)Rand(0, 2500));
    }
    if (s_gust != 0) {
        // with the room: away within a second when it no longer wants the wind, slowly under a voice
        const int target = want == WIND_OFF ? -4500 : want + s_gustTrim;
        const int down = want == WIND_OFF ? 150 : 30;
        const int was = s_gustLevel;
        if (s_gustLevel < target) s_gustLevel = s_gustLevel + 30 < target ? s_gustLevel + 30 : target;
        else if (s_gustLevel > target) s_gustLevel = s_gustLevel - down > target ? s_gustLevel - down : target;
        if (s_gustLevel != was) g_pDirectSound->SetVol(s_gust, s_gustLevel);
        if (want == WIND_OFF && s_gustLevel <= -4500) {
            g_pDirectSound->DestroySound(s_gust);
            s_gust = 0;
        }
        return;
    }
    if (want == WIND_OFF || (int32_t)(now - s_gustNext) < 0) return;
    // the next gust: never the one just heard (each swells in and dies away on its own)
    int n = Rand(1, kKinds[WIND].count);
    if (n == s_lastGust) n = n % kKinds[WIND].count + 1;
    s_lastGust = n;
    char path[64];
    snprintf(path, sizeof(path), GAME_DATA_ROOT "sound\\atmos\\wnd%d.wav", n);
    s_gust = g_pDirectSound->CreateSound(path);
    if (s_gust == 0) {
        s_gustNext = now + 20000;
        return;
    }
    s_gustStart = now;
    s_gustTrim = Rand(-250, 150);
    s_gustLevel = want + s_gustTrim;
    g_pDirectSound->SetVol(s_gust, s_gustLevel);
    g_pDirectSound->SetPan(s_gust, Rand(-3000, 3000));
    g_pDirectSound->PlaySound(s_gust, 0);
    printf("[STORM] wind outside: wnd%d at %d mB\n", n, s_gustLevel);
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

