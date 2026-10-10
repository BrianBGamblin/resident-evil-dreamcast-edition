// rumble.cpp - the vibration pack (Jump Pack).
//
// The PlayStation Dual Shock version of the game shakes the pad; the PC game this port
// comes from has no such thing, so the two moments are found here: a shot fired (a hook
// in PlayerAnimations.cpp, where the ammunition is counted down) and the player hurt (the
// health figure dropping from one game frame to the next). One pack, in any slot of the
// first controller. Dreamcast Options, VIBRATION.
#include <kos.h>
#include <dc/maple.h>
#include <dc/maple/purupuru.h>

#include "../../Globals.h"
#include "dc_settings.h"

namespace {

uint64_t s_stopAtMs = 0;        // 0 = the pack is at rest
bool s_stopOwed = false;
short s_lastHealth = -1;

void Send(unsigned power)
{
    maple_device_t* dev = maple_enum_type(0, MAPLE_FUNC_PURUPURU);
    if (dev == NULL) { s_stopOwed = false; return; }
    purupuru_effect_t e;
    e.raw = 0;
    e.motor = 1;
    if (power != 0) {
        e.cont = true;          // runs until the stop below (the pack gives up by itself after a few seconds)
        e.fpow = power;         // 1..7
        e.freq = 26;
    }
    // the pack shares the controller's cable with the memory card: a busy frame is not an
    // error, the stop is simply tried again next frame
    if (purupuru_rumble(dev, &e) == MAPLE_EOK) s_stopOwed = (power != 0);
}

void Shake(unsigned power, unsigned ms)
{
    if (!g_dcSet.rumble) return;
    if ((g_main_state_flags2 & MSF2_ATTRACT_DEMO) != 0) return;     // nobody is holding the pad
    const uint64_t until = timer_ms_gettime64() + ms;
    if (until > s_stopAtMs) s_stopAtMs = until;
    Send(power);
}

}  // namespace

// A shot. weaponIdx is the game's own fire-table index (equipped weapon id - 2): the
// first entry is the handgun, a short light kick; everything above it kicks hard.
void dc_rumble_fire(int weaponIdx)
{
    if (weaponIdx <= 0) Shake(3, 90);
    else Shake(7, 200);
}

// Once a game frame (GameLoop.cpp) and once a pass of the main loop: the hurt check and
// the stop.
void dc_rumble_game_frame(void)
{
    const short health = g_playerEntity.health;
    // three points or more: a bite or a blow, not poison ticking away
    if (s_lastHealth >= 0 && health + 3 <= s_lastHealth) {
        const int lost = s_lastHealth - health;
        Shake(lost >= 12 ? 7 : 5, lost >= 12 ? 350 : 220);
    }
    s_lastHealth = health;
}

void dc_rumble_tick(void)
{
    if (s_stopAtMs != 0 && timer_ms_gettime64() >= s_stopAtMs) {
        s_stopAtMs = 0;
        s_stopOwed = true;
    }
    if (s_stopOwed && s_stopAtMs == 0) Send(0);     // stays owed while the cable is busy
}
