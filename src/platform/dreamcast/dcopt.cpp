// dcopt.cpp - Dreamcast Options: the console's own adjustments, in a screen of
// the port's own, opened anywhere by holding L + R and pressing START.
//
//   Picture:    position across / down, width, height, TV picture (480i or
//               240p on the TV cables; VGA is always 480p), flicker filter
//               (480i), smoothing
//   Sound:      stereo / mono
//   Movies:     the logo and title movies at start-up
//   Controller: swap A and B, swap L and R, heartbeat on the memory card's screen
//   Loading:    the next room loads while its door animation plays (on), or
//               before it as the PC game does (off)
//   Tools:      performance meter, speed report, restore defaults
//
// The settings are saved on the memory card (file RE1DCOPT) when the screen is
// closed after a change. The game does not run while the screen is up.
//
// Speed report: samples where the game's thread is 100 times a second for 20
// seconds of play, then lists the busiest code addresses with their share, to
// photograph on a console that has no debug log. Look the addresses up with
// sh-elf-nm -n on the build's re1.elf.
#include <kos.h>
#include <dc/pvr.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dc_settings.h"
#include "dc_sharp.h"
#include "../platform.h"
#include "../../Globals.h"
#include "../../marni/MarniDX.h"
#include "../../marni/MarniSystem.h"

int plat_card_write(const char* name, const char* description, const void* data, int size);
int plat_card_read(const char* name, void* data, int size);
uint32_t plat_script_cont_buttons(void);

#define SET_MAGIC 0x39434452   // 'RDC9'
#define SET_MAGIC_RDC8 0x38434452
#define SET_MAGIC_RDC7 0x37434452
#define SET_SIZE_RDC7 32       // RDC6 and RDC7: everything before the SEGA SATURN page
#define SET_MAGIC_RDC6 0x36434452
#define SET_MAGIC_RDC5 0x35434452
#define SET_SIZE_RDC5 24       // the settings as discs 1 to 5 saved them: no volumes
#define SET_FILE  "RE1DCOPT"

// A new magic whenever a default that is not zero is added (RDC2: the VMU heartbeat, on;
// RDC3: loading during the door animation, on; RDC4: SPEED UP DOORS added, off; RDC5: VIBRATION, on;
// RDC6: the three volumes, 10; RDC7: ANALOG RUN, on; RDC8: the SEGA SATURN page, all off;
// RDC9: SHARP PICTURES, on - the same size as RDC8, the byte was padding).
static const DcSettings kDefaults = { SET_MAGIC, 0, 0, 100, 100, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0, 10, 10, 10, 0, 1, 0,
                                      0, 0, 0, 0, 0, 1 };

// DoorSystem.cpp asks before it lets A or B end a door animation early (SPEED UP DOORS).
int dc_door_skip_allowed(void) { return g_dcSet.doorSkip != 0; }
// PlayerAnimations.cpp asks when a shot is fired (ATMOSPHERE lights the models near the gun).
int dc_muzzle_long = 0;
int dc_muzzle_light_enabled(void) { return g_dcSet.atmos == 0 ? 0 : dc_muzzle_long ? 2 : 1; }    // 2 = a test script's long flash

DcSettings g_dcSet = kDefaults;
int dc_fsaa = 0;
int dc_input_hold = 0;      // input.cpp: the game sees no buttons until the one that closed the options is let go
volatile uint32_t dc_meter_loop_us, dc_meter_wait_us, dc_meter_mix_us;
struct kthread* dc_game_thread;

namespace {

DcSettings s_saved = kDefaults;   // what the card holds
bool s_open = false;
bool s_requested = false;
int  s_cursor = 0;
int8_t s_sharpAtOpen = 1;   // SHARP PICTURES as the screen opened (Close says when it changed)
uint32_t s_prevButtons = 0;
uint32_t s_repeatAt = 0;

// ---- speed report ----------------------------------------------------------
#define REPORT_SECONDS 20
#define REPORT_BUCKETS 2048          // hash table of 64-byte code blocks
#define REPORT_LINES   14
enum { REPORT_IDLE, REPORT_SAMPLING, REPORT_SHOWING };
volatile int s_report = REPORT_IDLE;
struct Bucket { uint32_t addr; uint32_t count; };
Bucket s_buckets[REPORT_BUCKETS];
uint32_t s_samples = 0;
Bucket s_top[REPORT_LINES];

void* ReportThread(void*)
{
    memset(s_buckets, 0, sizeof(s_buckets));
    s_samples = 0;
    for (int i = 0; i < REPORT_SECONDS * 100; i++) {
        thd_sleep(10);
        uint32_t pc = ((kthread_t*)dc_game_thread)->context.pc & ~63u;
        uint32_t h = (pc >> 6) % REPORT_BUCKETS;
        for (int probe = 0; probe < REPORT_BUCKETS; probe++) {
            Bucket& b = s_buckets[(h + probe) % REPORT_BUCKETS];
            if (b.count == 0 || b.addr == pc) { b.addr = pc; b.count++; break; }
        }
        s_samples++;
    }
    // the busiest blocks, largest first
    memset(s_top, 0, sizeof(s_top));
    for (int i = 0; i < REPORT_BUCKETS; i++) {
        Bucket b = s_buckets[i];
        for (int k = 0; k < REPORT_LINES && b.count > 0; k++) {
            if (b.count > s_top[k].count) { Bucket t = s_top[k]; s_top[k] = b; b = t; }
        }
    }
    s_report = REPORT_SHOWING;
    return NULL;
}

void StartReport(void)
{
    if (s_report != REPORT_IDLE || dc_game_thread == NULL) return;
    s_report = REPORT_SAMPLING;
    kthread_attr_t attr = {};
    attr.prio = 1;
    attr.label = "report";
    attr.create_detached = true;
    thd_create_ex(&attr, ReportThread, NULL);
}

// ---- drawing: the game's own 8x8 ASCII font, two times size -----------------
#define COL_TEXT   0xFFC8C8C8u
#define COL_DIM    0xFF808080u
#define COL_SELECT 0xFFFFFFFFu
#define COL_TITLE  0xFFE04040u

void Text(int x, int y, uint32_t color, const char* s)
{
    MarniDX* dx = Marni_DX();
    CMarniDirect3D* d3d = (CMarniDirect3D*)g_pMarniDirect3D;
    if (d3d == NULL) return;
    MarniHandle font = d3d->m_FontTexHandle;
    const float tw = (float)d3d->m_FontTexWidth, th = (float)d3d->m_FontTexHeight;
    if (font == MARNI_NULL_HANDLE || tw <= 0.0f || th <= 0.0f) return;
    for (; *s != '\0'; s++, x += 16) {
        unsigned char ch = (unsigned char)*s;
        if (ch <= ' ' || ch > 0x7F) continue;
        // 32 glyphs a row; rows of 0x20-0x3F, 0x40-0x5F, 0x60-0x7F (PrintText8x8)
        const float u = (float)((ch & 31) * 8), v = (float)(((ch - 0x20) / 32) * 8);
        dx->DrawSprite((float)x, (float)y, 16.0f, 16.0f, u / tw, v / th, (u + 8.0f) / tw, (v + 8.0f) / th,
                       color, font, MARNI_SAMPLER_POINT, MARNI_BLEND_ALPHA);
    }
}

// ---- the options -------------------------------------------------------------
// The screen is a list of sections (Brian, disc 15: the one long list did not fit without
// shrinking the picture): the D-pad picks one, A opens it, B goes back. A section's rows
// change with LEFT / RIGHT (or A), and the row the cursor is on says what it does underneath.
enum { K_VALUE, K_PERCENT, K_OFFON, K_SHARP, K_SOUND, K_TVMODE, K_SMOOTH, K_LEVEL, K_ATMOS, K_REPORT, K_DEFAULTS,
       K_SAT_ENEMIES, K_SAT_MUSIC, K_SAT_CHRIS, K_SAT_JILL, K_SAT_BATTLE };
struct Option { const char* label; int8_t* value; int lo, hi, kind; const char* help1; const char* help2; };

const Option kPicture[] = {
    { "SHARP PICTURES",          &g_dcSet.sharp,   0,  1,   K_SHARP,
      "ROOMS, CHARACTERS AND MENUS AT", "TWICE THE DETAIL" },
    { "PICTURE SMOOTHING",       &g_dcSet.smooth,  0,  2,   K_SMOOTH,
      "SOFTENS THE ROOM PICTURES, OR", "EVERYTHING (ALL)" },
    { "SMOOTH EDGES",            &g_dcSet.edgeAA,  0,  1,   K_OFFON,
      "SMOOTHER EDGES ON THE CHARACTERS", "TAKES EFFECT AT THE NEXT START" },
    { "TV PICTURE",              &g_dcSet.tv240,   0,  1,   K_TVMODE,
      "480I OR 240P ON TV CABLES", "(VGA IS ALWAYS 480P)" },
    { "FLICKER FILTER (480I)",   &g_dcSet.flicker, 0,  1,   K_OFFON,
      "STEADIES THE PICTURE ON A TV", "IN 480I" },
    { "POSITION ACROSS",         &g_dcSet.posX,   -16, 16,  K_VALUE,
      "MOVES THE PICTURE LEFT OR RIGHT", "" },
    { "POSITION DOWN",           &g_dcSet.posY,   -16, 16,  K_VALUE,
      "MOVES THE PICTURE UP OR DOWN", "" },
    { "WIDTH (PERCENT)",         &g_dcSet.width,   80, 100, K_PERCENT,
      "MAKES THE PICTURE NARROWER", "TO FIT A TV THAT CUTS THE EDGES" },
    { "HEIGHT (PERCENT)",        &g_dcSet.height,  80, 100, K_PERCENT,
      "MAKES THE PICTURE SHORTER", "TO FIT A TV THAT CUTS THE EDGES" },
};
const Option kSound[] = {
    { "SOUND",                   &g_dcSet.mono,    0,  1,   K_SOUND,
      "STEREO, OR THE SAME SOUND FROM", "BOTH SPEAKERS" },
    { "MUSIC VOLUME",            &g_dcSet.volMusic, 0, 15,  K_LEVEL,
      "100 IS THE GAME'S OWN LEVEL", "" },
    { "SOUND EFFECTS VOLUME",    &g_dcSet.volSfx,  0,  15,  K_LEVEL,
      "100 IS THE GAME'S OWN LEVEL", "" },
    { "DIALOGUE VOLUME",         &g_dcSet.volVoice, 0, 15,  K_LEVEL,
      "100 IS THE GAME'S OWN LEVEL", "" },
    { "SUBTITLES",               &g_dcSet.subtitles, 0, 1,  K_OFFON,
      "THE SPOKEN LINES WRITTEN AT THE", "FOOT OF THE PICTURE" },
};
const Option kController[] = {
    { "SWAP A AND B",            &g_dcSet.swapAB,  0,  1,   K_OFFON,
      "A AND B TRADE PLACES", "" },
    { "SWAP L AND R",            &g_dcSet.swapLR,  0,  1,   K_OFFON,
      "THE TRIGGERS TRADE PLACES", "" },
    { "ANALOG RUN (FULL TILT)",  &g_dcSet.analogRun, 0, 1, K_OFFON,
      "THE STICK PUSHED ALL THE WAY", "FORWARD RUNS" },
    { "VIBRATION",               &g_dcSet.rumble,  0,  1,   K_OFFON,
      "THE VIBRATION PACK KICKS WITH", "A SHOT AND A HIT" },
    { "VMU HEARTBEAT",           &g_dcSet.vmuBeat, 0,  1,   K_OFFON,
      "YOUR CONDITION ON THE MEMORY", "CARD'S SCREEN" },
};
const Option kGame[] = {
    { "ATMOSPHERE",              &g_dcSet.atmos,   0,  3,   K_ATMOS,
      "LAMPLIGHT, MIST, ECHO AND THE", "STORM OUTSIDE (ULTRA)" },
    { "INTRO MOVIES",            &g_dcSet.intro,   0,  1,   K_OFFON,
      "THE LOGO AND TITLE MOVIES", "AT START-UP" },
    { "LOAD DURING DOORS",       &g_dcSet.loadDoors, 0, 1,  K_OFFON,
      "THE NEXT ROOM LOADS WHILE ITS", "DOOR OPENS" },
    { "SPEED UP DOORS (A OR B)", &g_dcSet.doorSkip, 0, 1,   K_OFFON,
      "A OR B ENDS A DOOR EARLY", "" },
    { "LOST BROTHERS SCENARIO",  &g_dcSet.brothers, 0, 1,  K_OFFON,
      "BRIAN AND KYLE ARE IN THE GAME", "" },
};
const Option kSaturnOptions[] = {
    { "SATURN ENEMIES",          &g_dcSet.satEnemies, 0, 1, K_SAT_ENEMIES,
      "TICKS IN THE UNDERGROUND, AND A", "SECOND TYRANT IN THE LAB (CHRIS)" },
    { "SATURN MUSIC",            &g_dcSet.satMusic,   0, 1, K_SAT_MUSIC,
      "THE MUSIC OF THE SATURN RELEASE,", "PLAYED BY ITS OWN SOUND CHIP" },
    { "CHRIS OUTFIT",            &g_dcSet.satChris,   0, 1, K_SAT_CHRIS,
      "THE OUTFIT ONLY THE SATURN HAD", "FROM THE NEXT ROOM ON" },
    { "JILL OUTFIT",             &g_dcSet.satJill,    0, 1, K_SAT_JILL,
      "THE OUTFIT ONLY THE SATURN HAD", "FROM THE NEXT ROOM ON" },
    { "BATTLE GAME",             NULL,                0, 0, K_SAT_BATTLE,
      "15 ROOMS, A SET LOADOUT, ZOMBIE", "WESKER AND A GOLDEN TYRANT" },
};
const Option kTools[] = {
    { "PERFORMANCE METER",       &g_dcSet.meter,   0,  1,   K_OFFON,
      "TIMING BARS AT THE TOP OF THE", "PICTURE" },
    { "CAREFUL SOUND LOADING",   &dc_snd_careful,  0,  1,   K_OFFON,
      "NEW SOUNDS WAIT FOR THE MUSIC'S", "TURN (A TEST: OFF = AS BEFORE)" },
    { "SPEED REPORT",           NULL,             0,  0,   K_REPORT,
      "20 SECONDS OF PLAY MEASURED, TO", "PHOTOGRAPH" },
    { "RESTORE DEFAULTS",        NULL,             0,  0,   K_DEFAULTS,
      "EVERY OPTION BACK AS IT CAME", "" },
};
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
struct Section { const char* name; const char* note; const Option* rows; int count; };
const Section kSections[] = {
    { "PICTURE",             "SHARP PICTURES, POSITION, TV",   kPicture,       COUNT(kPicture) },
    { "SOUND",               "VOLUMES, STEREO, SUBTITLES",     kSound,         COUNT(kSound) },
    { "CONTROLLER",          "BUTTONS, RUNNING, VIBRATION",    kController,    COUNT(kController) },
    { "GAME",                "ATMOSPHERE, DOORS, MOVIES",      kGame,          COUNT(kGame) },
    { "SEGA SATURN CONTENT", "WHAT THE SATURN RELEASE ADDED",  kSaturnOptions, COUNT(kSaturnOptions) },
    { "TOOLS",               "METER, SPEED REPORT, DEFAULTS",  kTools,         COUNT(kTools) },
};
const int kSectionCount = COUNT(kSections);
const int SATURN_SECTION = 4;

int s_section = -1;         // the section open, -1 the list of sections
int s_sectionCursor = 0;    // the section the list's cursor is on
bool s_battleGo = false;    // BATTLE GAME was started from the page; the title takes it

// A Saturn row the disc has no data for cannot be changed, and says so.
bool Available(const Option& o)
{
    switch (o.kind) {
    case K_SAT_ENEMIES: return dc_saturn_have_enemies() != 0;
    case K_SAT_MUSIC:   return dc_saturn_have_music() != 0;
    case K_SAT_CHRIS:   return dc_saturn_have_outfit(0) != 0;
    case K_SAT_JILL:    return dc_saturn_have_outfit(1) != 0;
    case K_SAT_BATTLE:  return dc_saturn_have_battle() != 0;
    case K_SHARP:       return dc_sharp_have() != 0;
    default:            return true;
    }
}

void ValueText(const Option& o, char* out, size_t size)
{
    if (!Available(o)) { snprintf(out, size, "NO DATA"); return; }
    switch (o.kind) {
    case K_SAT_ENEMIES:
    case K_SAT_MUSIC:  snprintf(out, size, "%s", *o.value ? "ON" : "OFF"); return;
    case K_SAT_CHRIS:
    case K_SAT_JILL:   snprintf(out, size, "%s", *o.value ? "SATURN" : "STANDARD"); return;
    case K_SAT_BATTLE: snprintf(out, size, "%s", !g_dcSet.satBattle ? "LOCKED" : dc_title_menu ? "PRESS A" : "AT TITLE"); return;
    }
    switch (o.kind) {
    case K_VALUE:    snprintf(out, size, "%+d", (int)*o.value); break;
    case K_PERCENT:  snprintf(out, size, "%d", (int)*o.value); break;   // the font has no percent sign
    case K_OFFON:
    case K_SHARP:    snprintf(out, size, "%s", *o.value ? "ON" : "OFF"); break;
    case K_SOUND:    snprintf(out, size, "%s", *o.value ? "MONO" : "STEREO"); break;
    case K_TVMODE:   snprintf(out, size, "%s", vid_check_cable() == CT_VGA ? "VGA 480P" : (*o.value ? "240P" : "480I")); break;
    case K_LEVEL:    snprintf(out, size, "%d", (int)*o.value * 10); break;   // percent of the game's own level
    case K_SMOOTH:   snprintf(out, size, "%s", *o.value == 0 ? "OFF" : (*o.value == 1 ? "BACKDROPS" : "ALL")); break;
    case K_ATMOS:    snprintf(out, size, "%s", *o.value == 0 ? "OFF" : *o.value == 1 ? "LIGHT" : *o.value == 2 ? "FULL" : "ULTRA"); break;
    case K_REPORT:   snprintf(out, size, "PRESS A"); break;
    default:         snprintf(out, size, "PRESS A"); break;
    }
}

uint32_t Buttons(void)
{
    maple_device_t* dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    cont_state_t* st = dev ? (cont_state_t*)maple_dev_status(dev) : NULL;
    if (st == NULL) return plat_script_cont_buttons();
    uint32_t b = st->buttons | plat_script_cont_buttons();
    if (st->ltrig > 64) b |= DC_TRIG_L;
    if (st->rtrig > 64) b |= DC_TRIG_R;
    if (st->joyy < -40) b |= CONT_DPAD_UP;
    if (st->joyy > 40)  b |= CONT_DPAD_DOWN;
    if (st->joyx < -40) b |= CONT_DPAD_LEFT;
    if (st->joyx > 40)  b |= CONT_DPAD_RIGHT;
    return b;
}

void Close(void)
{
    s_open = false;
    dc_input_hold = 1;
    // the room's pictures are read again as the game goes on (GameLoop.cpp); the characters'
    // skins are read with the models, at the next door
    if (g_dcSet.sharp != s_sharpAtOpen && !dc_title_menu) {
        dc_sharp_setting_changed();
        dc_notice(g_dcSet.sharp ? "SHARP PICTURES ON" : "SHARP PICTURES OFF", "CHARACTERS CHANGE AT THE NEXT DOOR");
    }
    if (memcmp(&g_dcSet, &s_saved, sizeof(g_dcSet)) != 0) {
        int written = plat_card_write(SET_FILE, "Dreamcast Options", &g_dcSet, (int)sizeof(g_dcSet));
        if (written > 0) s_saved = g_dcSet;
        else dc_notice("OPTIONS NOT SAVED", "NO MEMORY CARD, OR THE CARD IS FULL");
        printf("[DCOPT] settings saved: %d\n", written);
    }
}

void Change(const Option& o, int dir)
{
#ifdef RE1_DC_TRACE
    printf("[DCOPT] change %s value %p available %d\n", o.label, (void*)o.value, (int)Available(o));
#endif
    if (o.value == NULL || !Available(o)) return;
    if (o.kind == K_TVMODE && vid_check_cable() == CT_VGA) return;   // nothing to choose on VGA
    int v = *o.value + dir;
    if (o.kind == K_OFFON || o.kind == K_SHARP || o.kind == K_SOUND || o.kind == K_TVMODE || o.kind >= K_SAT_ENEMIES) {
        v = *o.value ? 0 : 1;
    } else {
        if (v < o.lo) v = o.lo;
        if (v > o.hi) v = o.hi;
    }
    *o.value = (int8_t)v;
#ifdef RE1_DC_TRACE
    printf("[DCOPT] %s -> %d (kind %d)\n", o.label, v, o.kind);
#endif
    dcopt_apply();
}

void ReportScreen(void)
{
    MarniDX* dx = Marni_DX();
    dx->Clear(0.0f, 0.0f, 0.0f, 1.0f);
    Text(72, 56, COL_TITLE, "SPEED REPORT");
    char line[64];
    snprintf(line, sizeof(line), "%lu SAMPLES IN %d SECONDS", (unsigned long)s_samples, REPORT_SECONDS);
    Text(72, 80, COL_DIM, line);
    for (int k = 0; k < REPORT_LINES && s_top[k].count > 0; k++) {
        unsigned tenths = (unsigned)((uint64_t)s_top[k].count * 1000 / (s_samples ? s_samples : 1));
        snprintf(line, sizeof(line), "%08lX  %2u.%u PCT", (unsigned long)s_top[k].addr, tenths / 10, tenths % 10);
        Text(72, 108 + k * 20, COL_TEXT, line);
    }
    Text(72, 404, COL_DIM, "PRESS B TO CLOSE");
    dx->Present();

    uint32_t now = Buttons();
    if ((now & ~s_prevButtons) & (CONT_B | CONT_A | CONT_START)) s_report = REPORT_IDLE;
    s_prevButtons = now;
}

// The port's own credits, after the game's (EndingScreen.cpp): a page at a time, each fading in
// and out; A or START turns the page early. The last page is the Lost Brothers' ending.
struct CreditLine { uint32_t color; const char* text; };
struct CreditPage { uint32_t ms; CreditLine lines[6]; };
const CreditPage kCredits[] = {
    { 6000, { { COL_TITLE,  "RESIDENT EVIL" },
              { COL_SELECT, "DREAMCAST EDITION" } } },
    { 7000, { { COL_DIM,    "PORTED TO THE DREAMCAST BY" },
              { COL_SELECT, "BRIAN GAMBLIN" },
              { COL_SELECT, "CLAUDE" } } },
    { 7000, { { COL_DIM,    "BUILT ON THE PC DECOMPILATION BY" },
              { COL_SELECT, "EDUARDO CRUELLS" } } },
    { 7000, { { COL_DIM,    "THE LOST BROTHERS" },
              { COL_SELECT, "BRIAN GAMBLIN" },
              { COL_SELECT, "KYLE GAMBLIN" } } },
    { 8000, { { COL_DIM,    "SHARP PICTURES FROM THE WORK OF" },
              { COL_SELECT, "RESIDENT EVIL SEAMLESS HD PROJECT" },
              { COL_SELECT, "TEAMX" },
              { COL_DIM,    "AND REAL-ESRGAN" } } },
    { 8000, { { COL_DIM,    "MADE POSSIBLE BY" },
              { COL_SELECT, "KALLISTIOS" },
              { COL_SELECT, "DREAMSDK" },
              { COL_SELECT, "FLYCAST" } } },
    { 8000, { { COL_DIM,    "THE MOVIES PLAY THROUGH" },
              { COL_SELECT, "PL MPEG BY DOMINIC SZABLEWSKI" },
              { COL_DIM,    "AND WERE PREPARED WITH" },
              { COL_SELECT, "FFMPEG AND RIFE" } } },
    { 8000, { { COL_DIM,    "THE STORM AND THE OLD HOUSE FROM" },
              { COL_SELECT, "THE FREESOUND.ORG COMMUNITY" },
              { COL_DIM,    "EVERY NAME IS IN THE PROJECT'S CREDITS" } } },
    { 7000, { { COL_DIM,    "THE ORIGINAL GAME" },
              { COL_SELECT, "CAPCOM, 1996" },
              { COL_DIM,    "THANK YOU FOR PLAYING" } } },
    { 12000, { { COL_SELECT, "THE LOST BROTHERS FOUND EACH OTHER" },
               { COL_SELECT, "AND RETURNED TO RACCOON CITY" },
               { COL_SELECT, "TO START A METAL BAND CALLED" },
               { COL_TITLE,  "TITANS EVE" } } },
};
const uint32_t CREDIT_FADE_MS = 700;
int s_creditPage = -1;          // the page showing, -1 = the credits are not up
uint32_t s_creditAt = 0;        // when it came up

void CreditsScreen(void)
{
    MarniDX* dx = Marni_DX();
    dx->Clear(0.0f, 0.0f, 0.0f, 1.0f);
    const CreditPage& p = kCredits[s_creditPage];
    const uint32_t now = (uint32_t)timer_ms_gettime64();
    uint32_t t = now - s_creditAt;
    uint32_t level = 255;       // the page's brightness: up over CREDIT_FADE_MS, down over the last of its time
    if (t < CREDIT_FADE_MS) level = t * 255 / CREDIT_FADE_MS;
    else if (t + CREDIT_FADE_MS > p.ms) level = t >= p.ms ? 0 : (p.ms - t) * 255 / CREDIT_FADE_MS;
    int count = 0;
    while (count < 6 && p.lines[count].text != NULL) count++;
    for (int i = 0; i < count; i++) {
        const uint32_t c = p.lines[i].color;
        const uint32_t faded = 0xFF000000u | ((((c >> 16) & 255) * level / 255) << 16) |
                               ((((c >> 8) & 255) * level / 255) << 8) | ((c & 255) * level / 255);
        Text(320 - (int)strlen(p.lines[i].text) * 8, 240 - count * 16 + i * 32, faded, p.lines[i].text);
    }
    dx->Present();

    const uint32_t buttons = Buttons();
    if (((buttons & ~s_prevButtons) & (CONT_A | CONT_START)) && t >= CREDIT_FADE_MS && t + CREDIT_FADE_MS < p.ms) {
        s_creditAt = now - (p.ms - CREDIT_FADE_MS);     // turn the page: straight to its fade-out
        t = p.ms - CREDIT_FADE_MS;
    }
    s_prevButtons = buttons;
    if (t >= p.ms) {
        s_creditAt = now;
        if (++s_creditPage >= COUNT(kCredits)) s_creditPage = -1;
        printf("[DCOPT] credits page %d\n", s_creditPage);
    }
}

}  // namespace

// The game's ending is over (EndingScreen.cpp): the port's credits, on the next frames.
void dc_port_credits(void)
{
    s_creditPage = 0;
    s_creditAt = (uint32_t)timer_ms_gettime64();
    s_prevButtons = 0xFFFFFFFFu;
    printf("[DCOPT] credits page 0\n");
}

void dcopt_apply(void)
{
    audio_apply_levels();
    dc_saturn_apply();
    // A VGA picture is 480p and uses none of this.
    if (vid_check_cable() == CT_VGA) { PVR_SET(PVR_SCALER_CFG, 0x400 | (dc_fsaa ? 0x10000 : 0)); return; }

    // The registers below are changed in the vertical blank, all of them inside it. Written
    // in the middle of a picture, the chip finished that field with half the old timing
    // and half the new, and on a console the picture sometimes came up with vertical bars
    // after a switch from 480i to 240p (first console report); switching again cured it.
    // And always in the blank of the same field: 480i sends two fields that sit half a line
    // apart, and a switch to 240p still came up with the bars now and then (disc 5).
    for (int tries = 0; tries < 4; ++tries) {
        vid_waitvbl();
        if ((PVR_GET(PVR_SYNC_STATUS) & 0x400) == 0) break;      // bit 10: the field being sent
    }

    // TV cables. The game always draws 640x480; what changes is how the video
    // chip puts it out. The numbers are KOS's 640x480 interlaced mode (vid_mode),
    // which is what the console starts in.
    // RGB565 is 2 bytes a pixel: 640 pixels are 320 32-bit words (KOS video.c writes
    // width * bytes / 4 - 1 here). This read "width * 16 / 4" at first, 2560, which
    // overflows the register's 10-bit width field into the height and modulus fields:
    // a scrambled picture on every TV cable of a real console, 480i included, that the
    // emulator showed as perfect because it does not scan out through this register.
    const uint32_t stride4 = (uint32_t)(vid_mode->width * 2) / 4;
    if (g_dcSet.tv240) {
        // 240p: one field of 240 lines sixty times a second, no interlace, the
        // way the PlayStation original went out. No flicker, visible scanlines
        // on a PVM. The chip's vertical scaler squeezes the 480 drawn lines to
        // 240 (factor 0x800 = two lines into one), so models keep the extra
        // detail as smoothing, and the lines are stored one after another.
        PVR_SET(PVR_SCALER_CFG, 0x800 | (dc_fsaa ? 0x10000 : 0));
        PVR_SET(PVR_FB_SIZE, (stride4 - 1) | (1u << 20) | ((uint32_t)(vid_mode->height / 2 - 1) << 10));
        PVR_SET(PVR_IL_CFG, 0x100);
        PVR_SET(PVR_SCAN_CLK, ((uint32_t)(vid_mode->scanlines / 2) << 16) | vid_mode->clocks);
        PVR_SET(PVR_BORDER_Y, ((uint32_t)(vid_mode->bordery1 / 2) << 16) | (uint32_t)(vid_mode->bordery2 / 2));
    } else {
        // 480i: the two fields are every other line of the 480 stored lines.
        // The blend filter (0x401, KOS's default for TV cables) trades
        // sharpness for less flicker on thin horizontal edges; 0x400 is off.
        PVR_SET(PVR_SCALER_CFG, (g_dcSet.flicker ? 0x401 : 0x400) | (dc_fsaa ? 0x10000 : 0));
        PVR_SET(PVR_FB_SIZE, (stride4 - 1) | ((stride4 + 1) << 20) | ((uint32_t)(vid_mode->height / 2 - 1) << 10));
        PVR_SET(PVR_IL_CFG, 0x100 | 0x10 | ((vid_mode->flags & VID_PAL) ? 0x80 : 0x40));
        PVR_SET(PVR_SCAN_CLK, ((uint32_t)vid_mode->scanlines << 16) | vid_mode->clocks);
        PVR_SET(PVR_BORDER_Y, ((uint32_t)vid_mode->bordery1 << 16) | vid_mode->bordery2);
    }
    printf("[DCOPT] TV picture: %s, scaler 0x%lx\n", g_dcSet.tv240 ? "240p" : "480i", (unsigned long)PVR_GET(PVR_SCALER_CFG));
}

// A two-line notice over the game's picture for a few seconds (a save that did
// not reach a memory card). Drawn by the renderer at the end of every frame.
static char s_notice[2][40];
static uint32_t s_noticeUntilMs = 0;

void dc_notice(const char* line1, const char* line2)
{
    strncpy(s_notice[0], line1, sizeof(s_notice[0]) - 1);
    strncpy(s_notice[1], line2, sizeof(s_notice[1]) - 1);
    s_noticeUntilMs = (uint32_t)timer_ms_gettime64() + 7000;
}

// The crash report on the television (crash.cpp calls this from the game's thread when
// that thread is the one that died). It never returns.
void dc_crash_screen(void)
{
    char l[5][40];
    snprintf(l[0], sizeof(l[0]), "THE GAME HAS STOPPED  CODE %03lX", (unsigned long)g_dcCrash.code);
    snprintf(l[1], sizeof(l[1]), "PC   %08lX", (unsigned long)g_dcCrash.pc);
    snprintf(l[2], sizeof(l[2]), "PR   %08lX", (unsigned long)g_dcCrash.pr);
    snprintf(l[3], sizeof(l[3]), "ADDR %08lX", (unsigned long)g_dcCrash.addr);
    snprintf(l[4], sizeof(l[4]), "SP   %08lX  %s", (unsigned long)g_dcCrash.sp, g_dcCrash.thread);
    for (;;) {
        MarniDX* dx = Marni_DX();
        if (dx == NULL) { thd_sleep(500); continue; }
        dx->Clear(0.0f, 0.0f, 0.0f, 1.0f);
        Text(64, 120, COL_TITLE, l[0]);
        for (int i = 1; i < 5; i++) Text(64, 140 + i * 28, COL_SELECT, l[i]);
        Text(64, 320, COL_TEXT, "PLEASE PHOTOGRAPH THIS SCREEN");
        dx->Present();
        thd_sleep(100);
    }
}

// The performance meter's line of figures, under its bars (MarniDX_PVR.cpp).
void dc_meter_text(int row, const char* line)
{
    Marni_DX()->DrawRect(0, 46 + row * 20, 640, 20, 0xFF000000u);
    Text(8, 48 + row * 20, 0xFFFFFFFFu, line);
}

void dc_notice_draw(void)
{
    if (s_noticeUntilMs == 0) return;
    if ((uint32_t)timer_ms_gettime64() >= s_noticeUntilMs) { s_noticeUntilMs = 0; return; }
    Marni_DX()->DrawRect(0, 368, 640, 56, 0xFF000000u);
    for (int i = 0; i < 2; i++) {
        Text(320 - (int)strlen(s_notice[i]) * 8, 376 + i * 22, i == 0 ? COL_TITLE : COL_SELECT, s_notice[i]);
    }
}

void dcopt_load(void)
{
    DcSettings s = kDefaults;
    int got = plat_card_read(SET_FILE, &s, (int)sizeof(s));
    if (got == (int)sizeof(s) && s.magic == SET_MAGIC_RDC8) {
        // saved before SHARP PICTURES, which starts on
        s.magic = SET_MAGIC;
        s.sharp = 1;
    }
    if (got == SET_SIZE_RDC7 && (s.magic == SET_MAGIC_RDC7 || s.magic == SET_MAGIC_RDC6)) {
        // settings saved before the SEGA SATURN page (and RDC6: before ANALOG RUN, which starts on)
        if (s.magic == SET_MAGIC_RDC6) s.analogRun = 1;
        s.magic = SET_MAGIC;
        s.satEnemies = s.satMusic = s.satChris = s.satJill = s.satBattle = 0;
        got = (int)sizeof(s);
    }
    if (got == SET_SIZE_RDC5 && s.magic == SET_MAGIC_RDC5) {
        // settings saved by discs 1 to 5: keep them, the volumes start at the game's level
        s.magic = SET_MAGIC;
        s.volMusic = s.volSfx = s.volVoice = 10;
        s.brothers = 0;
        s.analogRun = 1;
        s.subtitles = 0;
        got = (int)sizeof(s);
    }
    if (got == (int)sizeof(s) && s.magic == SET_MAGIC &&
        s.volMusic >= 0 && s.volMusic <= 15 && s.volSfx >= 0 && s.volSfx <= 15 && s.volVoice >= 0 && s.volVoice <= 15 &&
        s.width >= 80 && s.width <= 100 && s.height >= 80 && s.height <= 100 &&
        s.posX >= -16 && s.posX <= 16 && s.posY >= -16 && s.posY <= 16 &&
        s.brothers >= 0 && s.brothers <= 1 && s.analogRun >= 0 && s.analogRun <= 1 && s.subtitles >= 0 && s.subtitles <= 1 &&
        s.atmos >= 0 && s.atmos <= 3 && (s.satEnemies | s.satMusic | s.satChris | s.satJill | s.satBattle) >= 0 &&
        (s.satEnemies | s.satMusic | s.satChris | s.satJill | s.satBattle) <= 1 && s.sharp >= 0 && s.sharp <= 1) {
        g_dcSet = s;
        s_saved = s;
        printf("[DCOPT] settings loaded from the memory card\n");
    }
}

void dcopt_request(void) { s_requested = true; }

int dc_title_menu = 0;

int dc_saturn_battle_take(void)
{
    const bool go = s_battleGo;
    s_battleGo = false;
    return go ? 1 : 0;
}

// Any ending opens the Battle Game for good, as the Saturn's save byte 0xBF does.
void dc_saturn_battle_open(void)
{
    if (g_dcSet.satBattle) return;
    g_dcSet.satBattle = 1;
    int written = plat_card_write(SET_FILE, "Dreamcast Options", &g_dcSet, (int)sizeof(g_dcSet));
    if (written > 0) s_saved = g_dcSet;
    printf("[DCOPT] Battle Game opened (saved: %d)\n", written);
}

// The status screen (MainMenu.cpp): X, newly pressed, opens Dreamcast Options from there (Brian:
// "in game when we press start maybe it can be there too"). Y and START already open and close
// the status screen and A and B work it; X is aim, which does nothing in a menu.
int dc_status_options_pressed(void)
{
    static uint32_t s_prevX = CONT_X;     // held as the screen opened: not a press
    const uint32_t x = Buttons() & CONT_X;
    const int pressed = (x & ~s_prevX) != 0;
    s_prevX = x;
    return pressed;
}

bool dcopt_active(void)
{
    if (s_requested && !s_open && s_report != REPORT_SHOWING) {
        s_requested = false;
        s_open = true;
        s_cursor = 0;
        s_section = -1;
        s_sectionCursor = 0;
        s_sharpAtOpen = g_dcSet.sharp;
        s_prevButtons = 0xFFFFFFFFu;   // nothing counts as newly pressed on the first frame
    }
    s_requested = false;
    return s_open || s_report == REPORT_SHOWING || s_creditPage >= 0;
}

// The Saturn section lists only the parts this disc carries, so it never looks unfinished; with
// none of them it is not in the list at all.
int SaturnShown(int* shown)
{
    int n = 0;
    for (int i = 0; i < COUNT(kSaturnOptions); i++)
        if (Available(kSaturnOptions[i])) shown[n++] = i;
    return n;
}

void dcopt_frame(void)
{
    if (s_report == REPORT_SHOWING) { ReportScreen(); return; }
    if (s_creditPage >= 0) { CreditsScreen(); return; }

    uint32_t now = Buttons();
    uint32_t pressed = now & ~s_prevButtons;
    // left / right repeat while held, for the long ranges
    const uint32_t sideways = now & (CONT_DPAD_LEFT | CONT_DPAD_RIGHT);
    uint32_t ms = (uint32_t)timer_ms_gettime64();
    if (pressed & sideways) s_repeatAt = ms + 400;
    else if (sideways && ms >= s_repeatAt) { pressed |= sideways; s_repeatAt = ms + 90; }
    s_prevButtons = now;
#ifdef RE1_DC_TRACE
    if (pressed) printf("[DCOPT] pressed 0x%lx in section %d at row %d\n", (unsigned long)pressed, s_section, s_cursor);
#endif

    int satShown[COUNT(kSaturnOptions)];
    const int satCount = SaturnShown(satShown);
    // the sections in the list (the Saturn one only when the disc carries some of it)
    int sections[COUNT(kSections)];
    int sectionCount = 0;
    for (int i = 0; i < kSectionCount; i++)
        if (i != SATURN_SECTION || satCount > 0) sections[sectionCount++] = i;
    if (s_sectionCursor >= sectionCount) s_sectionCursor = 0;

    MarniDX* dx = Marni_DX();
    if (s_section < 0) {
        // ---- the list of sections ----
        if (pressed & CONT_DPAD_UP)   s_sectionCursor = (s_sectionCursor + sectionCount - 1) % sectionCount;
        if (pressed & CONT_DPAD_DOWN) s_sectionCursor = (s_sectionCursor + 1) % sectionCount;
        if (pressed & (CONT_A | CONT_DPAD_RIGHT)) { s_section = sections[s_sectionCursor]; s_cursor = 0; return; }
        if (pressed & (CONT_B | CONT_START)) { Close(); return; }

        dx->Clear(0.0f, 0.0f, 0.0f, 1.0f);
        // a frame around the whole 640x480 picture, to judge position and size by
        dx->DrawRect(0, 0, 640, 2, 0xFF606060u);
        dx->DrawRect(0, 478, 640, 2, 0xFF606060u);
        dx->DrawRect(0, 0, 2, 480, 0xFF606060u);
        dx->DrawRect(638, 0, 2, 480, 0xFF606060u);
        // every letter inside lines 56-420 and columns 48-592, the TV's safe area: a set at full
        // height lost the top lines under its bezel (Brian, disc 16)
        Text(48, 56, COL_TITLE, "DREAMCAST OPTIONS");
        dx->DrawRect(48, 76, 272, 2, 0xFFE04040u);
        for (int i = 0; i < sectionCount; i++) {
            const int y = 104 + i * 36;
            const bool at = i == s_sectionCursor;
            if (at) Text(48, y, COL_SELECT, ">");
            Text(72, y, at ? COL_SELECT : COL_TEXT, kSections[sections[i]].name);
        }
        Text(72, 336, COL_TEXT, kSections[sections[s_sectionCursor]].note);
        Text(48, 384, COL_DIM, "UP/DOWN CHOOSE   A OPEN");
        Text(48, 404, COL_DIM, "B CLOSE");
        dx->Present();
        return;
    }

    // ---- one section ----
    const Section& sec = kSections[s_section];
    int shown[16];
    int count = 0;
    if (s_section == SATURN_SECTION) {
        for (int i = 0; i < satCount; i++) shown[count++] = satShown[i];
    } else {
        for (int i = 0; i < sec.count; i++) shown[count++] = i;
    }
    if (count == 0) { s_section = -1; return; }
    if (s_cursor >= count) s_cursor = 0;

    const Option& o = sec.rows[shown[s_cursor]];
    if (pressed & CONT_DPAD_UP)   s_cursor = (s_cursor + count - 1) % count;
    if (pressed & CONT_DPAD_DOWN) s_cursor = (s_cursor + 1) % count;
    if (pressed & CONT_DPAD_LEFT)  Change(o, -1);
    if (pressed & CONT_DPAD_RIGHT) Change(o, +1);
    if (pressed & CONT_A) {
        if (o.kind == K_REPORT) { Close(); StartReport(); return; }
        else if (o.kind == K_DEFAULTS) {
            // the Saturn content and the Battle Game's opening are not "settings" to undo
            const DcSettings keep = g_dcSet;
            g_dcSet = kDefaults;
            g_dcSet.satEnemies = keep.satEnemies; g_dcSet.satMusic = keep.satMusic;
            g_dcSet.satChris = keep.satChris; g_dcSet.satJill = keep.satJill; g_dcSet.satBattle = keep.satBattle;
            dcopt_apply();
        }
        else if (o.kind == K_SAT_BATTLE) {
            if (Available(o) && g_dcSet.satBattle && dc_title_menu) { s_battleGo = true; Close(); return; }
        }
        else Change(o, +1);
    }
    if (pressed & CONT_B) { s_section = -1; return; }
    if (pressed & CONT_START) { Close(); return; }

    dx->Clear(0.0f, 0.0f, 0.0f, 1.0f);
    dx->DrawRect(0, 0, 640, 2, 0xFF606060u);
    dx->DrawRect(0, 478, 640, 2, 0xFF606060u);
    dx->DrawRect(0, 0, 2, 480, 0xFF606060u);
    dx->DrawRect(638, 0, 2, 480, 0xFF606060u);
    Text(48, 56, COL_TITLE, sec.name);
    dx->DrawRect(48, 76, (int)strlen(sec.name) * 16, 2, 0xFFE04040u);
    for (int i = 0; i < count; i++) {
        const int y = 96 + i * 24;          // nine rows at most, above the help at 324
        const Option& r = sec.rows[shown[i]];
        const bool can = Available(r);
        const uint32_t color = (i == s_cursor) ? (can ? COL_SELECT : COL_TEXT) : (can ? COL_TEXT : COL_DIM);
        if (i == s_cursor) Text(48, y, COL_SELECT, ">");
        Text(72, y, color, r.label);
        char value[24];
        ValueText(r, value, sizeof(value));
        Text(592 - (int)strlen(value) * 16, y, color, value);
    }
    // what the row does, or why it cannot be changed now
    const char* l1 = o.help1;
    const char* l2 = o.help2;
    if (!Available(o)) {
        l1 = "THIS DISC DOES NOT HAVE IT"; l2 = "";
    } else if (o.kind == K_SAT_BATTLE && !g_dcSet.satBattle) {
        l1 = "FINISH THE GAME ONCE TO OPEN IT"; l2 = "(ANY ENDING), AS ON THE SATURN";
    } else if (o.kind == K_SAT_BATTLE && !dc_title_menu) {
        l1 = "IT STARTS FROM THE TITLE MENU:"; l2 = "OPEN THESE OPTIONS THERE";
    } else if (o.kind == K_SHARP && !dc_title_menu) {
        l2 = "(CHARACTERS: FROM THE NEXT DOOR)";
    }
    Text(72, 324, COL_TEXT, l1);
    Text(72, 344, COL_TEXT, l2);
    if (o.kind == K_ATMOS) Text(72, 364, COL_DIM, "A FEW ROOMS MAY RUN SLOWER");
    Text(48, 384, COL_DIM, "LEFT/RIGHT CHANGE");
    Text(48, 404, COL_DIM, "B BACK   START CLOSE");
    dx->Present();
}
