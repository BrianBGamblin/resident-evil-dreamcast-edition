// input.cpp - Dreamcast input backend (maple controller in port A).
//
// Counterpart of src/platform/linux/input.cpp. Publishes the same mask as the
// other backends (docs/GAMEPAD_INPUT.md) into joysticks[0]:
//   bits 0-3  = directions (up, down, left, right)
//   bits 8-19 = buttons (MARNI_XI_BTN_*)
#include <kos.h>

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "Globals.h"
#include "platform/platform.h"
#include "marni/MarniInput.h"
#include "marni/MarniXInput.h"
#include "platform/dreamcast/dc_settings.h"

int g_dcScriptJill = 0;     // input script "JILL 1": CharacterSelectionScreen.cpp starts the game as Jill
static const int kStickDeadzone = 40;   // of +-127

static bool s_padPresent = false;

// ---------------------------------------------------------------------------
// Test input script: /cd/input.txt, one press per line,
//   <seconds since boot> <button> [hold seconds, default 0.2]
//   f<tick> <button> [hold ticks, default 6]
// A tick is one input poll (30 a second while the game runs, none while it
// loads), so tick times land on the same game moment from run to run; seconds
// drift with how long the disc takes.
// Buttons: A B X Y START UP DOWN LEFT RIGHT L R. Lets a test run drive the
// game with no keyboard focus on the emulator. No file = no script.
// ---------------------------------------------------------------------------
#define SCRIPT_MAX 128
static struct { DWORD start, end, mask; bool ticks; } s_script[SCRIPT_MAX];
static DWORD s_tick = 0;
static int s_scriptCount = -1;   // -1 = not loaded yet

// "SAVE" in the script is not a button: it writes the game to save slot 1 through
// the debug quick save (the same file image the typewriter writes), to test saving.
// "DCOPT" opens Dreamcast Options, as L + R + START does on the pad.
// "<seconds> SUBS <0|1>" turns SUBTITLES off or on; "<seconds> ATMOS <0|1|2>" sets ATMOSPHERE.
#define SCRIPT_DCOPT 0x40000000u
#define SCRIPT_SAVE 0x80000000u
// "<seconds> ROOM <stage> <room>" jumps to a room (stage 0-based, room in hex
// as the game numbers it), through the debug menu's room change. For sweeps.
void DebugScript_RequestRoom(int stage, int room);
#define SCRIPT_ROOM 0x20000000u
static struct { DWORD atMs; int stage, room; bool done; } s_rooms[160];
static int s_roomCount = 0;
void DebugQuick_SaveSlot(int slot);
// "<seconds> HEALTH <n>" sets the player's health (999 = poison him instead), to
// test what follows from his condition, like the memory card's heartbeat.
static struct { DWORD atMs; int value; bool done; } s_healths[48];
static int s_healthCount = 0;
static struct { DWORD atMs; int x, z; bool done; } s_pos[8];
static int s_posCount = 0;
static volatile uint32_t s_crashSink = 0;
int dc_script_mortal = 0;
// "<seconds> ENDING <n>" ends the game as completed (n: 1 = partner lived, 2 = second
// survivor lived, 3 = both, 0 = alone), to test the ending movies, results and credits.
void DebugScript_RequestEnding(int survivors);
void DebugScript_Typewriter(void);      // "<seconds> TYPEWRITER": the save flow of a typewriter
extern "C" unsigned dc_sim_seeks;   // kos_fs_iso9660.c: seeks counted by the slow-drive test
extern int dc_sim_slow_movie_ms;    // video.cpp: "<any> SLOWMOVIE <ms>" slows the movie decoder
extern int dc_input_hold;           // dcopt.cpp: Dreamcast Options just closed
static DWORD s_endingAtMs = 0;
// "<seconds> STICK <y> <hold>": the analog stick held forward/back at y (-128..127) for hold
// seconds, as the controller would report it (tests ANALOG RUN).
static struct { DWORD fromMs, toMs; int y; } s_sticks[8];
static int s_stickCount = 0;
static int s_endingSurvivors = 0;

static DWORD ScriptButton(const char* name)
{
    static const struct { const char* name; DWORD mask; } kNames[] = {
        { "UP", 1 }, { "DOWN", 2 }, { "LEFT", 4 }, { "RIGHT", 8 },
        { "A", MARNI_XI_BTN_A }, { "B", MARNI_XI_BTN_B },
        { "X", MARNI_XI_BTN_X }, { "Y", MARNI_XI_BTN_Y },
        { "START", MARNI_XI_BTN_START },
        { "L", MARNI_XI_BTN_LB }, { "R", MARNI_XI_BTN_RB },
        { "SAVE", SCRIPT_SAVE },
        { "DCOPT", SCRIPT_DCOPT },
    };
    for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); i++) {
        if (strcmp(name, kNames[i].name) == 0) return kNames[i].mask;
    }
    return 0;
}

static DWORD ScriptMask(void)
{
    if (s_scriptCount < 0) {
        s_scriptCount = 0;
        FILE* f = fopen("/cd/input.txt", "r");
        if (f != NULL) {
            char line[96], name[16];
            while (fgets(line, sizeof(line), f) != NULL && s_scriptCount < SCRIPT_MAX) {
                {
                    float at = 0.0f; int stage = 0; unsigned room = 0;
                    if (sscanf(line, "%f ROOM %d %x", &at, &stage, &room) == 3) {
                        if (s_roomCount < 160) s_rooms[s_roomCount++] = { (DWORD)(at * 1000.0f), stage, (int)room, false };
                        continue;
                    }
                }
                {
                    float at = 0.0f; int value = 0;
                    if (sscanf(line, "%f SUBS %d", &at, &value) == 2) {         // SUBTITLES on (1) or off (0)
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 300000 + value, false };
                        continue;
                    }
                    if (sscanf(line, "%f CRASH %d", &at, &value) == 2) {        // test the crash report: 1 a bad read, 2 a hang
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 3000 + value, false };
                        continue;
                    }
                    float hold = 0.0f;
                    if (sscanf(line, "%f STICK %d %f", &at, &value, &hold) == 3) {
                        if (s_stickCount < 8) s_sticks[s_stickCount++] = { (DWORD)(at * 1000.0f), (DWORD)((at + hold) * 1000.0f), value };
                        continue;
                    }
                    if (sscanf(line, "%f INSPECT %d", &at, &value) == 2) {      // model close-up turntable (dc/Cameo.cpp)
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 200000 + value, false };
                        continue;
                    }
                    if (sscanf(line, "%f CAMEO %d", &at, &value) == 2) {        // cameo progress bits; +256 = Brian's note in a pocket
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 5000 + value, false };
                        continue;
                    }
                    if (sscanf(line, "%f FMV %d", &at, &value) == 2) {          // play a movie in the middle of the game
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 4000 + value, false };
                        continue;
                    }
                    if (sscanf(line, "%f VMEAT %d", &at, &value) == 2) {        // take KB of video memory away (test the shortage paths)
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 100000 + value, false };
                        continue;
                    }
                    if (sscanf(line, "%f JILL %d", &at, &value) == 2) {         // the character select picks Jill whatever is shown
                        g_dcScriptJill = value;
                        continue;
                    }
                    if (sscanf(line, "%f METER %d", &at, &value) == 2) {        // PERFORMANCE METER, from the start
                        g_dcSet.meter = (int8_t)(value != 0);
                        continue;
                    }
                    if (sscanf(line, "%f SATBATTLE %d", &at, &value) == 2) {    // the Battle Game open, from the start
                        g_dcSet.satBattle = (int8_t)(value != 0);
                        continue;
                    }
                    if (sscanf(line, "%f MUZZLE %d", &at, &value) == 2) {       // the shot's flash, from the start
                        if (g_dcSet.atmos == 0) g_dcSet.atmos = 1;
                        dc_muzzle_long = value > 1;            // 2: a second-long flash, to photograph
                        continue;
                    }
                    if (sscanf(line, "%f CLEAR %d", &at, &value) == 2) {        // the sound's clarity lift, from the start (audio.cpp)
                        extern int dc_audio_clear;
                        dc_audio_clear = value;
                        continue;
                    }
                    {   // "<seconds> FLAG <bank 0|1> <bit> <0|1>": a scenario flag, as the room scripts number them
                        int bank = 0, bit = 0;      // (bit 0 = the top bit of the first word), to start a scene directly
                        if (sscanf(line, "%f FLAG %d %d %d", &at, &bank, &bit, &value) == 4) {
                            if (s_healthCount < 48 && (bank == 0 || bank == 1) && bit >= 0 && bit < 256)
                                s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 600000 + bank * 1024 + bit * 2 + (value != 0), false };
                            continue;
                        }
                    }
                    if (sscanf(line, "%f ATMOS %d", &at, &value) == 2) {        // ATMOSPHERE 0/1/2 at a time (A/B in one run)
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 400000 + value, false };
                        continue;
                    }
                    {   // "<seconds> SE <bank> <id>": a game sound now, as play_sfx plays it (bank 2 = the room's 48)
                        int bank = 0;
                        if (sscanf(line, "%f SE %d %d", &at, &bank, &value) == 3) {
                            if (s_healthCount < 48 && bank >= 0 && bank < 5 && value >= 0 && value < 100)
                                s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 700000 + bank * 100 + value, false };
                            continue;
                        }
                    }
                    if (sscanf(line, "%f STORM %d", &at, &value) == 2) {        // ULTRA's house: that sound now (dc_storm.cpp)
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 500000 + value, false };
                        continue;
                    }
                    if (sscanf(line, "%f LOADDOORS %d", &at, &value) == 2) {    // the options switch, for A/B timing
                        g_dcSet.loadDoors = (int8_t)(value != 0);
                        continue;
                    }
                    if (sscanf(line, "%f TYPEWRITE%c", &at, name) == 2) {
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 2000, false };
                        continue;
                    }
                    if (sscanf(line, "%f SMOOTH %d", &at, &value) == 2) {       // PICTURE SMOOTHING, for comparisons
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 1000 + value, false };
                        continue;
                    }
                    if (sscanf(line, "%f SHARP %d", &at, &value) == 2) {        // SHARP PICTURES at a time (A/B; before a new game)
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 2100 + (value != 0), false };
                        continue;
                    }
                    if (sscanf(line, "%f METER %d", &at, &value) == 2) {        // PERFORMANCE METER at a time
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 2200 + (value != 0), false };
                        continue;
                    }
                    if (sscanf(line, "%f SLOWMOVIE %d", &at, &value) == 2) {    // from the start, whatever the time
                        dc_sim_slow_movie_ms = value;
                        continue;
                    }
                    if (sscanf(line, "%f ENDING %d", &at, &value) == 2) {
                        s_endingAtMs = (DWORD)(at * 1000.0f); s_endingSurvivors = value;
                        continue;
                    }
                    if (sscanf(line, "%f MORTAL %d", &at, &value) == 2) {       // a sweep that lets the player die
                        dc_script_mortal = value;
                        continue;
                    }
                    {   // "<seconds> NEAR <slot> <distance>": the player stands that far in front of enemy slot n
                        // (z less); "<seconds> HURT <slot> <health>": that enemy's health, to bring a death on
                        int slot = 0;
                        if (sscanf(line, "%f NEAR %d %d", &at, &slot, &value) == 3) {
                            if (s_healthCount < 48 && slot >= 0 && slot < 30)
                                s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 800000 + slot * 1000 + value / 16, false };
                            continue;
                        }
                        int px = 0, pz = 0;     // "<seconds> POS <x> <z>": the player stands there
                        if (sscanf(line, "%f POS %d %d", &at, &px, &pz) == 3) {
                            if (s_posCount < 8) s_pos[s_posCount++] = { (DWORD)(at * 1000.0f), px, pz, false };
                            continue;
                        }
                        if (sscanf(line, "%f BRING %d %d", &at, &slot, &value) == 3) {   // the enemy to the player instead
                            if (s_healthCount < 48 && slot >= 0 && slot < 30)
                                s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 1000000 + slot * 1000 + value / 16, false };
                            continue;
                        }
                        if (sscanf(line, "%f ARENA %d", &at, &value) == 2) {     // a Battle Game run: to that arena
                            if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 1100000 + value, false };
                            continue;
                        }
                        if (sscanf(line, "%f KILLAL%c", &at, name) == 2) {       // every enemy in the room dead now
                            if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 1200000, false };
                            continue;
                        }
                        if (sscanf(line, "%f HURT %d %d", &at, &slot, &value) == 3) {
                            if (s_healthCount < 48 && slot >= 0 && slot < 30 && value >= 0 && value < 1000)
                                s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), 900000 + slot * 1000 + value, false };
                            continue;
                        }
                    }
                    if (sscanf(line, "%f HEALTH %d", &at, &value) == 2) {
                        if (s_healthCount < 48) s_healths[s_healthCount++] = { (DWORD)(at * 1000.0f), value, false };
                        continue;
                    }
                }
                const bool ticks = (line[0] == 'f');
                float t = 0.0f, hold = ticks ? 6.0f : 0.2f;
                if (sscanf(line + (ticks ? 1 : 0), "%f %15s %f", &t, name, &hold) < 2) continue;
                DWORD mask = ScriptButton(name);
                if (mask == 0) continue;
                const float scale = ticks ? 1.0f : 1000.0f;
                s_script[s_scriptCount].start = (DWORD)(t * scale);
                s_script[s_scriptCount].end = (DWORD)((t + hold) * scale);
                s_script[s_scriptCount].mask = mask;
                s_script[s_scriptCount].ticks = ticks;
                s_scriptCount++;
            }
            fclose(f);
            printf("[PAD] input script: %d presses\n", s_scriptCount);
        }
    }

    DWORD now = plat_time_ms();
    DWORD mask = 0;
    for (int i = 0; i < s_scriptCount; i++) {
        const DWORD at = s_script[i].ticks ? s_tick : now;
        if (at >= s_script[i].start && at < s_script[i].end) mask |= s_script[i].mask;
    }
    if (mask & SCRIPT_SAVE) {
        static bool s_saved = false;
        if (!s_saved) { s_saved = true; DebugQuick_SaveSlot(0); }
        mask &= ~SCRIPT_SAVE;
    }
    for (int i = 0; i < s_roomCount; i++) {
        if (!s_rooms[i].done && now >= s_rooms[i].atMs) {
            s_rooms[i].done = true;
            printf("[SWEEP] stage %d room %02X\n", s_rooms[i].stage, s_rooms[i].room);
            printf("[LOAD] asked at %lu ms, %u drive seeks so far\n", (unsigned long)now, dc_sim_seeks);
            DebugScript_RequestRoom(s_rooms[i].stage, s_rooms[i].room);
        }
    }
    for (int i = 0; i < s_posCount; i++) {
        if (!s_pos[i].done && now >= s_pos[i].atMs) {
            s_pos[i].done = true;
            g_playerEntity.scaMatrixData.localMatrix.t[0] = s_pos[i].x;
            g_playerEntity.scaMatrixData.localMatrix.t[2] = s_pos[i].z;
            printf("[SCRIPT] player at %d,%d\n", s_pos[i].x, s_pos[i].z);
            for (int n = 0; n < 30; n++) {      // and who is in the room
                const Entity& e = g_EnemiesList[n];
                if (e.status_flags != 0)
                    printf("[SCRIPT]   enemy %d type %d health %d state %d at %d,%d\n", n, (int)e.id, (int)e.health,
                           (int)e.state, e.scaMatrixData.localMatrix.t[0], e.scaMatrixData.localMatrix.t[2]);
            }
        }
    }
    if (s_endingAtMs != 0 && now >= s_endingAtMs) {
        s_endingAtMs = 0;
        DebugScript_RequestEnding(s_endingSurvivors);
    }
    for (int i = 0; i < s_healthCount; i++) {
        if (!s_healths[i].done && now >= s_healths[i].atMs) {
            s_healths[i].done = true;
            if (s_healths[i].value >= 1200000) {
                for (int n = 0; n < 30; n++) {
                    Entity& e = g_EnemiesList[n];
                    if ((e.status_flags & 1) == 0 || e.id >= 0x20 || e.health < 0) continue;
                    e.health = -1; e.state = 3; e.ignore_player_flag = 0; e.action_behavior = 0; e.action_state = 0;
                    printf("[SCRIPT] enemy %d (type %d) killed\n", n, (int)e.id);
                }
                continue;
            }
            if (s_healths[i].value >= 1100000) {
                extern int saturn_battle_debug_warp(int arena);     // saturn/SaturnBattle.cpp
                const int arena = s_healths[i].value - 1100000;
                printf("[SCRIPT] arena %d: %s\n", arena, saturn_battle_debug_warp(arena) ? "warp" : "refused");
                continue;
            }
            if (s_healths[i].value >= 1000000) {
                const int v = s_healths[i].value - 1000000;
                Entity& e = g_EnemiesList[v / 1000];
                const int* pt = g_playerEntity.scaMatrixData.localMatrix.t;
                const int a = g_playerEntity.directionAngle & 0xFFF, d = (v % 1000) * 16;
                // the player's facing: angle 0 looks along +x, 0x400 along -z (the PS1's convention)
                const float r = (float)a * (6.2831853f / 4096.0f);
                int* et = e.scaMatrixData.localMatrix.t;
                et[0] = pt[0] + (int)(cosf(r) * d); et[1] = pt[1]; et[2] = pt[2] - (int)(sinf(r) * d);
                e.behavior_flags &= ~0xC0;      // awake: no longer parked for a room event or held by the script
                printf("[SCRIPT] enemy %d (type %d) brought to %d,%d,%d\n", v / 1000, (int)e.id, et[0], et[1], et[2]);
                continue;
            }
            if (s_healths[i].value >= 800000) {
                const bool near = s_healths[i].value < 900000;
                const int v = s_healths[i].value - (near ? 800000 : 900000);
                Entity& e = g_EnemiesList[v / 1000];
                int* et = e.scaMatrixData.localMatrix.t;
                if (near) {
                    int* pt = g_playerEntity.scaMatrixData.localMatrix.t;
                    pt[0] = et[0]; pt[1] = et[1]; pt[2] = et[2] - (v % 1000) * 16;
                    printf("[SCRIPT] near enemy %d (type %d, status %d) at %d,%d,%d\n", v / 1000, (int)e.id,
                           (int)e.status_flags, et[0], et[1], et[2]);
                } else {
                    e.health = (short)(v % 1000);
                    if (v % 1000 == 999) {      // 999: dead now - the death state, as a last hit sets it
                        e.health = -1; e.state = 3; e.ignore_player_flag = 0; e.action_behavior = 0; e.action_state = 0;
                    }
                    printf("[SCRIPT] enemy %d (type %d) health %d\n", v / 1000, (int)e.id, (int)e.health);
                }
                continue;
            }
            if (s_healths[i].value >= 700000) {
                extern void play_sfx(int bank, int soundId);    // SoundSystem.cpp
                extern unsigned dc_audio_late_windows(void);    // audio.cpp
                const int v = s_healths[i].value - 700000;
                play_sfx(v / 100, v % 100);
                printf("[SCRIPT] sound bank %d id %d (%u late disc windows so far)\n", v / 100, v % 100, dc_audio_late_windows());
                continue;
            }
            if (s_healths[i].value >= 600000) {
                const int v = s_healths[i].value - 600000, bank = v / 1024, bit = (v % 1024) / 2;
                uint32_t* words = (uint32_t*)(bank == 0 ? (void*)g_ScenarioFlags : (void*)g_ScenarioFlags2);
                const uint32_t mask = 0x80000000u >> (bit & 31);
                if (v & 1) words[bit >> 5] |= mask; else words[bit >> 5] &= ~mask;
                printf("[SCRIPT] flag bank %d bit %d = %d\n", bank, bit, v & 1);
                continue;
            }
            if (s_healths[i].value >= 500000) {
                extern void dc_storm_test(int kind);    // dc_storm.cpp
                dc_storm_test(s_healths[i].value - 500000);
                printf("[SCRIPT] storm %d\n", s_healths[i].value - 500000);
                continue;
            }
            if (s_healths[i].value >= 400000) {
                g_dcSet.atmos = (int8_t)(s_healths[i].value - 400000);
                printf("[SCRIPT] atmosphere %d\n", (int)g_dcSet.atmos);
                continue;
            }
            if (s_healths[i].value >= 300000) {
                g_dcSet.subtitles = (int8_t)(s_healths[i].value - 300000);
                printf("[SCRIPT] subtitles %d\n", (int)g_dcSet.subtitles);
                continue;
            }
            if (s_healths[i].value >= 200000) {
                extern void cameo_inspect(int code);    // dc/Cameo.cpp
                cameo_inspect(s_healths[i].value - 200000);
                continue;
            }
            if (s_healths[i].value >= 100000) {
                // in 64 KB pieces, so what is left is in pieces too, as on a console
                int left = s_healths[i].value - 100000, got = 0;
                for (; left >= 64; left -= 64) if (pvr_mem_malloc(64 * 1024) != NULL) got += 64;
                printf("[SCRIPT] %d KB of video memory taken away, %lu KB free\n", got, (unsigned long)(pvr_mem_available() / 1024));
                continue;
            }
            if (s_healths[i].value >= 5000) {
                extern void cameo_script(int v);    // dc/Cameo.cpp
                cameo_script(s_healths[i].value - 5000);
                continue;
            }
            if (s_healths[i].value >= 4000) {
                g_selectedFmvId = (unsigned char)(s_healths[i].value - 4000);
                g_main_state_flags |= MSF_FMV_REQUEST;
                printf("[SCRIPT] movie %d asked for\n", s_healths[i].value - 4000);
                continue;
            }
            if (s_healths[i].value == 3001) { volatile uint32_t* bad = (volatile uint32_t*)0x8C000001; s_crashSink += *bad; *bad = s_crashSink; continue; }
            if (s_healths[i].value == 3002) { for (;;) { } }
            if (s_healths[i].value == 2000) { DebugScript_Typewriter(); continue; }
            if (s_healths[i].value >= 2100 && s_healths[i].value < 2200) {
                g_dcSet.sharp = (int8_t)(s_healths[i].value - 2100);
                printf("[SCRIPT] SHARP PICTURES %s\n", g_dcSet.sharp ? "on" : "off");
                continue;
            }
            if (s_healths[i].value >= 2200 && s_healths[i].value < 2300) { g_dcSet.meter = (int8_t)(s_healths[i].value - 2200); continue; }
            if (s_healths[i].value >= 1000) { g_dcSet.smooth = (int8_t)(s_healths[i].value - 1000); continue; }
            if (s_healths[i].value == 999) g_playerEntity.healthStatusFlags |= 2;
            else g_playerEntity.health = (short)s_healths[i].value;
            printf("[SCRIPT] health %d of %d, status flags 0x%02x\n", (int)g_playerEntity.health,
                   (int)g_playerEntity.maxHealth, (unsigned)g_playerEntity.healthStatusFlags);
        }
    }
    if (mask & SCRIPT_DCOPT) {
        dcopt_request();
        mask &= ~SCRIPT_DCOPT;
    }
    return mask;
}

// The script's current presses as raw CONT_* buttons: Dreamcast Options reads
// the pad itself, and a test script has to be able to drive it too.
uint32_t plat_script_cont_buttons(void)
{
    DWORD now = plat_time_ms();
    DWORD mask = 0;
    for (int i = 0; i < s_scriptCount; i++) {
        const DWORD at = s_script[i].ticks ? s_tick : now;
        if (at >= s_script[i].start && at < s_script[i].end) mask |= s_script[i].mask;
    }
    uint32_t b = 0;
    if (mask & 1) b |= CONT_DPAD_UP;
    if (mask & 2) b |= CONT_DPAD_DOWN;
    if (mask & 4) b |= CONT_DPAD_LEFT;
    if (mask & 8) b |= CONT_DPAD_RIGHT;
    if (mask & MARNI_XI_BTN_A) b |= CONT_A;
    if (mask & MARNI_XI_BTN_B) b |= CONT_B;
    if (mask & MARNI_XI_BTN_START) b |= CONT_START;
    if (mask & MARNI_XI_BTN_X) b |= CONT_X;
    if (mask & MARNI_XI_BTN_Y) b |= CONT_Y;
    if (mask & MARNI_XI_BTN_LB) b |= DC_TRIG_L;
    if (mask & MARNI_XI_BTN_RB) b |= DC_TRIG_R;
    return b;
}

int dc_stick_y;

static DWORD BuildPadMask(void)
{
    maple_device_t* dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    s_padPresent = (dev != NULL);
    dc_stick_y = 0;
    if (dev == NULL) return 0;

    cont_state_t* st = (cont_state_t*)maple_dev_status(dev);
    if (st == NULL) return 0;
    dc_stick_y = st->joyy;
    {
        const DWORD now = plat_time_ms();
        for (int i = 0; i < s_stickCount; i++) {
            if (now >= s_sticks[i].fromMs && now < s_sticks[i].toMs) dc_stick_y = s_sticks[i].y;
        }
    }

    DWORD mask = 0;

    if ((st->buttons & CONT_DPAD_UP)    || dc_stick_y < -kStickDeadzone) mask |= 1;
    if ((st->buttons & CONT_DPAD_DOWN)  || dc_stick_y >  kStickDeadzone) mask |= 2;
    if ((st->buttons & CONT_DPAD_LEFT)  || st->joyx < -kStickDeadzone) mask |= 4;
    if ((st->buttons & CONT_DPAD_RIGHT) || st->joyx >  kStickDeadzone) mask |= 8;

    // UP beats DOWN, LEFT beats RIGHT, matching PlayerPad_Update's post-pass.
    if (mask & 1) mask &= ~2u;
    if (mask & 4) mask &= ~8u;

    // Chords for the console itself, never seen by the game.
    const bool l = st->ltrig > 64, r = st->rtrig > 64;
    // Dreamcast Options has just closed: the press that closed it (B, START) is not the game's -
    // the status screen took that B as its own and closed too. Nothing until everything is let go.
    if (dc_input_hold) {
        const uint32_t held = st->buttons | plat_script_cont_buttons();
        if ((held & (CONT_A | CONT_B | CONT_X | CONT_Y | CONT_START | CONT_DPAD_UP | CONT_DPAD_DOWN |
                     CONT_DPAD_LEFT | CONT_DPAD_RIGHT)) != 0 || l || r) {
            ScriptMask();
            return 0;
        }
        dc_input_hold = 0;
    }
    const uint32_t face = CONT_A | CONT_B | CONT_X | CONT_Y | CONT_START;
    if ((st->buttons & face) == face) arch_exit();          // A + B + X + Y + START: back to the console's menu
    if (l && r && (st->buttons & CONT_START)) {              // L + R + START: Dreamcast Options
        dcopt_request();
        return ScriptMask();
    }

    const bool a = (st->buttons & (g_dcSet.swapAB ? CONT_B : CONT_A)) != 0;
    const bool b = (st->buttons & (g_dcSet.swapAB ? CONT_A : CONT_B)) != 0;
    if (a)                        mask |= MARNI_XI_BTN_A;
    if (b)                        mask |= MARNI_XI_BTN_B;
    if (st->buttons & CONT_X)     mask |= MARNI_XI_BTN_X;
    if (st->buttons & CONT_Y)     mask |= MARNI_XI_BTN_Y;
    if (st->buttons & CONT_START) mask |= MARNI_XI_BTN_START;
    if (g_dcSet.swapLR ? r : l)   mask |= MARNI_XI_BTN_LB;
    if (g_dcSet.swapLR ? l : r)   mask |= MARNI_XI_BTN_RB;

    return mask | ScriptMask();
}

void CMarniDirectInput::UpdateKeyboardInputState(MasterInputState* pState)
{
    // 0x004202f0: zero keyboardCurr, then test all 32 mapped keys.
    pState->keyboardCurr = 0;
    for (int i = 0; i < 32; i++) {
        if (plat_key_state(pState->keyMap[i]) & 0x8000) {
            pState->keyboardCurr |= (1u << i);
        }
    }
}

void CMarniDirectInput::UpdateAllInputStates(MasterInputState* pState)
{
    // 0x0042057a-0x004206e7: keyboard state transitions.
    UpdateKeyboardInputState(pState);

    DWORD oldPrev = pState->keyboardPrev;
    pState->keyboardRepeat   = oldPrev;
    pState->keyboardPrev     = pState->keyboardCurr;
    pState->frameFlag        = 1;
    pState->keyboardNewPress = (~oldPrev) & pState->keyboardCurr;

    JoystickEntry* pJoy = &pState->joysticks[0];
    s_tick++;
    DWORD padMask = BuildPadMask();

#ifdef RE1_DC_TRACE
    static DWORD s_lastMask = 0xFFFFFFFFu;
    if (padMask != s_lastMask) {
        printf("[PAD] tick %lu mask=0x%05x\n", (unsigned long)s_tick, (unsigned)padMask);
        s_lastMask = padMask;
    }
#endif

    if (s_padPresent) {
        pJoy->enabled   = 1;
        pJoy->prevPress = pJoy->currPress;
        pJoy->currPress = padMask;
        pJoy->newPress  = (~pJoy->prevPress) & padMask;
    } else {
        pJoy->enabled   = 0;
        pJoy->prevPress = 0;
        pJoy->currPress = 0;
        pJoy->newPress  = 0;
    }
}

void CMarniDirectInput::InitJoysticks(MasterInputState* pState)
{
    BuildPadMask();
    pState->joystickCount = s_padPresent ? 1u : 0u;
}

bool MarniPadIsConnected(void)
{
    return s_padPresent;
}

namespace MarniXInput {
bool IsConnected() { return s_padPresent; }
}
