// dc_saturn.cpp - the SEGA SATURN CONTENT page's link to the game (dcopt.cpp draws the page).
//
// Eduardo Cruells' Saturn port (src/game/saturn/, docs/SATURN_PORT.md) runs the Saturn's own
// release as a mode of its own. The Dreamcast Edition is always the Director's Cut, so the
// Saturn's additions are switched on over it instead. Some are the Saturn's code alone and
// need nothing but the game's own data; the rest come from the disc's SATURN/ folder
// (written from a Saturn disc by tools/asset_migrator's Saturn tab):
//
//   SATURN ENEMIES  the Ticks and the lab's second Tyrant      code (g_bSaturnEnemies)
//   SATURN MUSIC    the Saturn's score                           SATURN/Sound/Bgm_*.wav
//   OUTFITS         the outfit only the Saturn had               Enemy/EM1061.EMD, EM1161.EMD
//   BATTLE GAME     its 15-room mode, opened by any ending       SATURN/Stage8/ROOM80?0.RDT
//
// The Dreamcast Edition's disc build writes the Battle Game's part of that folder itself, from
// the PC game's own files: the 15 arenas from the campaign rooms (tools/make_battle_arenas.py)
// and Zombie Wesker from the naked zombie and Wesker (tools/make_zombie_wesker.py). Its music
// falls back to the campaign's (saturn_battle_bgm_name) and its results to the game's own font.
//
// A part the disc does not carry shows NO DATA on the page and stays off.
#include "dc_settings.h"
#include "../../game/Bonus.h"
#include "../../game/saturn/SaturnBattle.h"
#include "../../system/AssetPath.h"
#include "../../DebugPrint.h"

int dc_saturn_enemies_on = 0;

namespace {

// -1 not looked for yet, else 0 / 1 (the disc does not change under the game)
int s_music = -1;

int Probe(int* cache, const char* relPath)
{
    if (*cache < 0) *cache = AssetOverlayHasFile("SATURN", relPath) ? 1 : 0;
    return *cache;
}

}  // namespace

// The Saturn's Tick AI and second Tyrant are code over the game's own rooms and Hunter, so they
// are always there.
int dc_saturn_have_enemies(void) { return 1; }
int dc_saturn_enemies_wanted(void) { return g_dcSet.satEnemies != 0; }
int dc_saturn_have_music(void) { return Probe(&s_music, "Sound/Bgm_02.wav"); }
int dc_saturn_have_outfit(int character) { return bonus_outfit_model(character, BONUS_OUTFIT_SATURN, NULL); }
int dc_saturn_have_battle(void) { return saturn_battle_assets_present(); }

// After a change on the page, and once the settings are read from the memory card.
void dc_saturn_apply(void)
{
    bonus_dc_outfits(g_dcSet.satChris, g_dcSet.satJill);
}

// The Tick's skin, on the game's own Hunter model (EntityModelLoader.cpp): every colour of the
// model's CLUT turned toward a dark red at its own brightness, so the shading stays the
// Hunter's. The EMD's texture is a TIM at the file's tail; the CLUT is patched before upload,
// the way the Battle Game's gold Tyrant is (saturn_battle_tint_model_tim).
void dc_saturn_tick_tint(unsigned char* tim)
{
    if (tim == NULL) return;
    const unsigned int* hdr = (const unsigned int*)tim;
    if (hdr[0] != 0x10 || (hdr[1] & 8) == 0 || hdr[2] <= 12) return;   // a TIM with a CLUT
    unsigned short* c = (unsigned short*)(tim + 8 + 12);
    const unsigned int n = (hdr[2] - 12) / 2;
    dbg_printf("[saturn] Tick skin: %u colours\n", n);
    for (unsigned int i = 0; i < n; i++) {
        const unsigned short v = c[i];
        if ((v & 0x7FFF) == 0) continue;                  // the see-through black stays
        const int r = v & 31, g = (v >> 5) & 31, b = (v >> 10) & 31;
        const int y = (r * 77 + g * 150 + b * 29) >> 8;   // brightness, 0..31
        int nr = (r + y * 5) / 4 + 2, ng = (g + y * 2) / 5, nb = (b + y * 2) / 5;
        nr = nr > 31 ? 31 : nr; ng = ng > 31 ? 31 : ng; nb = nb > 31 ? 31 : nb;
        c[i] = (unsigned short)((v & 0x8000) | (nb << 10) | (ng << 5) | nr);
    }
}
