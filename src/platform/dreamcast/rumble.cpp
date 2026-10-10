// rumble.cpp - the vibration pack (Jump Pack).
//
// Three sources. The Dual Shock version's room scripts carry a vibration command (SCD
// opcode 0x51, CmdFunctions.cpp) for its cutscenes: strength, length and a delay, several
// in a row for a shake that dies away. The PC game this port comes from has no vibration
// in play, so two moments are found here: a shot fired (a hook in PlayerAnimations.cpp,
// where the ammunition is counted down) and the player hurt (the health figure dropping
// from one game frame to the next). One pack, in any slot of the first controller.
// Dreamcast Options, VIBRATION.
#include <kos.h>
#include <dc/maple.h>
#include <dc/maple/purupuru.h>

#include "../../Globals.h"
#include "dc_settings.h"

namespace {

// Shakes asked for and not yet over. The pack runs at the strongest one that is due.
struct Shake { uint64_t fromMs, untilMs; unsigned power; };
Shake s_shakes[8];
unsigned s_sent = 0;            // the strength the pack was last told (0 = at rest)
short s_lastHealth = -1;

void Send(unsigned power)
{
    maple_device_t* dev = maple_enum_type(0, MAPLE_FUNC_PURUPURU);
    if (dev == NULL) { s_sent = power; return; }
    purupuru_effect_t e;
    e.raw = 0;
    e.motor = 1;
    if (power != 0) {
        e.cont = true;          // runs until told otherwise (the pack gives up by itself after a few seconds)
        e.fpow = power;         // 1..7
        e.freq = 26;
    }
    // the pack shares the controller's cable with the memory card: a busy frame is not an
    // error, the same strength is simply sent again on the next pass
    if (purupuru_rumble(dev, &e) == MAPLE_EOK) s_sent = power;
}

void Add(unsigned power, unsigned delayMs, unsigned ms)
{
    if (!g_dcSet.rumble || power == 0 || ms == 0) return;
    if ((g_main_state_flags2 & MSF2_ATTRACT_DEMO) != 0) return;     // nobody is holding the pad
    if (power > 7) power = 7;
    const uint64_t now = timer_ms_gettime64();
    Shake* slot = &s_shakes[0];
    for (Shake& s : s_shakes) {
        if (s.untilMs <= now) { slot = &s; break; }
        if (s.untilMs < slot->untilMs) slot = &s;      // all in use: the one ending soonest gives way
    }
    slot->fromMs = now + delayMs;
    slot->untilMs = slot->fromMs + ms;
    slot->power = power;
}

}  // namespace

// A shot. weaponIdx is the game's own fire-table index (equipped weapon id - 2): the
// first entry is the handgun, a short light kick; everything above it kicks hard.
void dc_rumble_fire(int weaponIdx)
{
    if (weaponIdx <= 0) Add(3, 0, 90);
    else Add(7, 0, 200);
}

// The script command: strength 0..255 as the Dual Shock takes it, length and delay in
// game frames (30 a second).
void dc_rumble_script(int strength, int frames, int delayFrames)
{
    if (strength <= 0 || frames <= 0) return;
    if (frames > 150) frames = 150;
    if (delayFrames < 0) delayFrames = 0;
    Add((unsigned)(1 + strength * 6 / 255), (unsigned)delayFrames * 33u, (unsigned)frames * 33u);
}

// Once a game frame (GameLoop.cpp): the hurt check.
void dc_rumble_game_frame(void)
{
    const short health = g_playerEntity.health;
    // three points or more: a bite or a blow, not poison ticking away
    if (s_lastHealth >= 0 && health + 3 <= s_lastHealth) {
        const int lost = s_lastHealth - health;
        Add(lost >= 12 ? 7 : 5, 0, lost >= 12 ? 350 : 220);
    }
    s_lastHealth = health;
}

// Once a pass of the main loop: tell the pack when the strength due has changed.
void dc_rumble_tick(void)
{
    const uint64_t now = timer_ms_gettime64();
    unsigned due = 0;
    for (const Shake& s : s_shakes) {
        if (s.fromMs <= now && now < s.untilMs && s.power > due) due = s.power;
    }
    if (due != s_sent) Send(due);
}
