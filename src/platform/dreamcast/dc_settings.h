// dc_settings.h - the Dreamcast Options settings and the hooks other files use.
//
// The settings are the console's own adjustments (picture, sound, controller),
// separate from the game's options. They are changed in the Dreamcast Options
// screen (dcopt.cpp: hold L + R and press START) and kept on the memory card.
#pragma once

#include <stdint.h>

struct DcSettings {
    uint32_t magic;
    int8_t posX;        // picture position across, -16..16 (2 pixels a step)
    int8_t posY;        // picture position down, -16..16 (2 lines a step)
    int8_t width;       // picture width, 80..100 percent
    int8_t height;      // picture height, 80..100 percent
    int8_t flicker;     // TV cables: the PVR's vertical blend filter, 0 off / 1 on
    int8_t smooth;      // bilinear filtering: 0 off, 1 room backgrounds and their masks, 2 everything
    int8_t mono;        // 1 = both speakers get the same sound
    int8_t intro;       // 1 = play the logo and title movies at start-up
    int8_t swapAB;      // 1 = A and B trade places
    int8_t swapLR;      // 1 = L and R triggers trade places
    int8_t meter;       // 1 = performance bars at the top of the picture
    int8_t tv240;       // TV cables (RGB, S-Video, composite): 0 = 480i, 1 = 240p
    int8_t vmuBeat;     // 1 = heartbeat trace on the memory card's screen (vmu_lcd.cpp)
    int8_t loadDoors;   // 1 = the next room loads while its door animation plays (kos_fs_iso9660.c, cooperative reads)
    int8_t doorSkip;    // SPEED UP DOORS: 1 = A or B ends a door animation early (the PC game's own skip); off by default
    int8_t edgeAA;      // SMOOTH EDGES: 1 = the PVR draws 1280 wide and blends down to 640; read once at start-up
    int8_t rumble;      // VIBRATION: 1 = the vibration pack kicks with a shot and a hit (rumble.cpp)
    int8_t atmos;       // ATMOSPHERE: 0 off, 1 LIGHT (lamp glow and flicker, the shot's flash, characters lit
                        // by the picture), 2 FULL (and dust, mist, a tint and darker edges), 3 ULTRA (and the
                        // room echo, the living house, the lightning storm); dc_atmos.cpp, dc_reverb.cpp.
                        // Was MUZZLE FLASH LIGHT (0/1): a card that had it on starts at LIGHT
    int8_t volMusic;    // MUSIC VOLUME, 0..15 tenths of the game's own level (10 = as the game sets it)
    int8_t volSfx;      // SOUND EFFECTS VOLUME, the same scale
    int8_t volVoice;    // DIALOGUE VOLUME, the same scale
    int8_t brothers;    // LOST BROTHERS SCENARIO: 1 = Brian and Kyle are in the game (dc/Cameo.cpp); off by default
    int8_t analogRun;   // ANALOG RUN (FULL TILT): 1 = the stick pushed nearly all the way forward runs (GameLoop.cpp)
    int8_t subtitles;   // SUBTITLES: 1 = spoken lines shown at the foot of the picture (dc_subtitles.cpp); off by default
    // The SEGA SATURN CONTENT page (dcopt.cpp, game/saturn/). Off by default; each needs the
    // disc's SATURN/ folder, built from a Saturn disc by tools/asset_migrator.
    int8_t satEnemies;  // SATURN ENEMIES: 1 = the Ticks in the underground, the lab's second Tyrant (Chris)
    int8_t satMusic;    // SATURN MUSIC: 1 = the Saturn's own score where it has one
    int8_t satChris;    // CHRIS'S OUTFIT: 0 the game's own, 1 the Saturn's
    int8_t satJill;     // JILL'S OUTFIT: the same
    int8_t satBattle;   // the Battle Game is open: 1 after any ending, as on the Saturn
    int8_t sharp;       // SHARP PICTURES: 1 = the room pictures at twice the size, from the disc's HD/ (dc_sharp.cpp)
};
// The triggers as button bits (KOS reports them as 0-255 values): Dreamcast Options turns its
// pages with them, and the input script's L and R press them (input.cpp).
#define DC_TRIG_L (1u << 16)
#define DC_TRIG_R (1u << 17)
// The Dreamcast's view of the page: 1 while the disc carries that part of the Saturn content.
int dc_saturn_have_enemies(void);
int dc_saturn_have_music(void);
int dc_saturn_have_outfit(int character);
int dc_saturn_have_battle(void);
// The page's choices into the game (the outfits); dc_saturn.cpp.
void dc_saturn_apply(void);
// EndingScreen.cpp: an ending has been seen - the Battle Game opens (saved on the memory card).
void dc_saturn_battle_open(void);
void dc_port_credits(void);     // the port's own credits after the game's ending (dcopt.cpp)
// TitleScreen.cpp: BATTLE GAME was chosen on the page; 1 once, then 0.
int dc_saturn_battle_take(void);
// TitleScreen.cpp: 1 while the title's menu (NEW GAME / LOAD GAME / DREAMCAST OPTIONS) is up.
extern int dc_title_menu;

extern DcSettings g_dcSet;
// The analog stick's forward/back reading this poll, -128 (pushed up) .. 127; 0 with no pad (input.cpp).
extern int dc_stick_y;
// 1 while the PVR runs with horizontal supersampling (set once, before pvr_init, from
// g_dcSet.edgeAA): every x handed to the PVR is doubled and the scaler register keeps bit 16.
extern int dc_fsaa;

// Load the settings from the memory card (defaults when there is none).
void dcopt_load(void);
// Ask for the Dreamcast Options screen (input.cpp, on L + R + START).
void dcopt_request(void);
// TRUE while the screen (or a speed report) owns the frame; the main loop then
// calls dcopt_frame instead of the game.
bool dcopt_active(void);
void dcopt_frame(void);
// Push the settings that live in hardware registers (TV picture mode, flicker filter).
void dcopt_apply(void);
// audio.cpp: the three volume settings changed; work the banks' gains out again.
void audio_apply_levels(void);

// A two-line notice over the picture for a few seconds; dc_notice_draw is the
// renderer's call at the end of a frame.
void dc_notice(const char* line1, const char* line2);
void dc_notice_draw(void);
// SUBTITLES (dc_subtitles.cpp): a voice clip starts (its file name) / ends; drawn each frame.
void dc_subs_start(const char* clip);
void dc_subs_start_at(const char* clip, int fromMs);   // a movie, from a point in it
void dc_subs_draw_raw(void);   // inside the movie player's own scene (video.cpp)
void dc_subs_stop(void);
void dc_subs_anchor(uint32_t zeroMs);   // a movie's clock started: its time zero (timer ms)
void dc_subs_draw(void);
void dc_meter_text(int row, const char* line);
// ATMOSPHERE (dc_atmos.cpp)
void dc_atmos_capture(const uint16_t* ps1, int w, int h, int stage, int room, int camera);  // a room picture shown
void dc_atmos_picture(void);           // display_image: some other picture is shown
void dc_atmos_bg_drawn(void);          // the room picture went down this frame (Rendering.cpp)
int dc_atmos_object(const float view[3], float cx, float cy, float kx, float ky, float mul[3], float dir[3], float col[3]);
int dc_atmos_shadow(float x, float y, float* ux, float* uy, float* amount);   // a ground shadow's stretch
void dc_atmos_muzzle(float sx, float sy, float k);                  // a shot's flash on the picture
void dc_atmos_draw(void);              // after the models, before the game's text and fades
extern int dc_muzzle_long;             // a test script's second-long flash, to photograph
// ROOM ECHO (dc_reverb.cpp): the sound chip's DSP
void dc_reverb_init(int dry0, int dry1, int wet0);  // after the streams; dry0/1 = the music stream's channels, wet0/+1 the second's
void dc_reverb_channel(int c, bool wet, bool stereo);   // a chip channel about to sound (stereo: one of a pair)
void dc_reverb_kind(int kind);             // the room's kind (DC_REVERB_* in dc_reverb_prog.h)

// Camera zoom for the cameo scenes (MarniDX_PVR.cpp): the picture magnified `zoom`
// times about (fx, fy) of the 640x480 picture; zoom 1 turns it off.
void dc_view_zoom(float zoom, float fx, float fy);

// Picture position and size: map a point of the 640x480 picture to the screen.
static inline void dc_picture_xform(float* x, float* y)
{
    const float sx = (float)g_dcSet.width * 0.01f;
    const float sy = (float)g_dcSet.height * 0.01f;
    *x = 320.0f + (*x - 320.0f) * sx + (float)g_dcSet.posX * 2.0f;
    *y = 240.0f + (*y - 240.0f) * sy + (float)g_dcSet.posY * 2.0f;
    if (dc_fsaa) *x *= 2.0f;
}

// Performance meter counters (microseconds), filled by main.cpp, the renderer
// and the sound mixer; drawn by the renderer when g_dcSet.meter is on.
extern volatile uint32_t dc_meter_loop_us;    // one pass of the game's main loop
extern volatile uint32_t dc_meter_wait_us;    // of that, waiting for the PVR / vertical blank
extern volatile uint32_t dc_meter_mix_us;     // sound mixer, since the last frame
// The meter's sound line (audio.cpp): breaks in streamed sound, the longest (ms); refill waits
// long enough to empty the chip's buffer, the longest wait (ms)
extern volatile uint32_t dc_snd_gaps, dc_snd_gap_max_ms, dc_snd_under, dc_snd_wait_max_ms;
// Its third line: sound copied into sound RAM (bytes, the longest copy in ms), stored sounds thrown
// out to make room, sounds that found none; and the stream refills' transfers (kos_snd_stream.c):
// how many, how many took over 100 ms to land, the longest (ms)
extern volatile uint32_t dc_snd_up_bytes, dc_snd_up_max_ms, dc_snd_evicted, dc_snd_no_room;
extern "C" volatile unsigned kos_stream_dma_count, kos_stream_dma_slow, kos_stream_dma_max_ms;
extern "C" void kos_stream_bus_lock(void);
extern "C" void kos_stream_bus_unlock(void);
extern int8_t dc_snd_careful;       // TOOLS > SOUND LOADING: 1 careful (the default), 0 as before; not saved

// Where the program died (crash.cpp). kind: 0 nothing, 1 an exception, 2 the main loop
// has stopped going round.
struct DcCrash {
    volatile int kind;
    uint32_t code, pc, pr, sp, addr;
    char thread[12];
};
extern DcCrash g_dcCrash;
extern volatile uint32_t dc_main_passes;
void dc_crash_install(void);
void dc_crash_watch(uint32_t nowMs);

// The game's thread, for the speed report's sampler.
struct kthread;
extern struct kthread* dc_game_thread;
