// dc_saturn.cpp - the SEGA SATURN CONTENT page's link to the game (dcopt.cpp draws the page).
//
// Eduardo Cruells' Saturn port (src/game/saturn/, docs/SATURN_PORT.md) runs the Saturn's own
// release as a mode of its own. The Dreamcast Edition is always the Director's Cut, so the
// Saturn's additions are switched on over it instead, each from the disc's SATURN/ folder
// (written from a Saturn disc by tools/asset_migrator's Saturn tab):
//
//   SATURN ENEMIES  the Ticks and the lab's second Tyrant      SATURN/Enemy/EM1016.EMD
//   SATURN MUSIC    the Saturn's score                           SATURN/Sound/Bgm_*.wav
//   OUTFITS         the outfit only the Saturn had               Enemy/EM1061.EMD, EM1161.EMD
//   BATTLE GAME     its 15-room mode, opened by any ending       SATURN/Stage8/ROOM80?0.RDT
//
// A part the disc does not carry shows NO DATA on the page and stays off.
#include "dc_settings.h"
#include "../../game/Bonus.h"
#include "../../game/saturn/SaturnBattle.h"
#include "../../system/AssetPath.h"

namespace {

// -1 not looked for yet, else 0 / 1 (the disc does not change under the game)
int s_enemies = -1;
int s_music = -1;

int Probe(int* cache, const char* relPath)
{
    if (*cache < 0) *cache = AssetOverlayHasFile("SATURN", relPath) ? 1 : 0;
    return *cache;
}

}  // namespace

int dc_saturn_have_enemies(void) { return Probe(&s_enemies, "Enemy/EM1016.EMD"); }
int dc_saturn_have_music(void) { return Probe(&s_music, "Sound/Bgm_02.wav"); }
int dc_saturn_have_outfit(int character) { return bonus_outfit_model(character, BONUS_OUTFIT_SATURN, NULL); }
int dc_saturn_have_battle(void) { return saturn_battle_assets_present(); }

// After a change on the page, and once the settings are read from the memory card.
void dc_saturn_apply(void)
{
    bonus_dc_outfits(g_dcSet.satChris, g_dcSet.satJill);
}
