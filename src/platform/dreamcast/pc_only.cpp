// pc_only.cpp - the Dreamcast's answers to the calls that only the PC's own features make:
// HD textures and .webp backgrounds (system/HdTextures.cpp, game/RoomBackgroundWebp.cpp),
// the TrueType menu and text fonts (game/HdText.cpp, game/TitleMenuFont.cpp) and the PC
// OPTIONS menu (game/GameOptions.cpp). dc/build.ps1 leaves those files out (~200 KB of
// code and tables the Dreamcast cannot spare); every answer here is the one the shared
// code takes as "not here", which is what the PC build says with no HD pack installed.
#include "../platform.h"
#include "../../Globals.h"
#include "../../system/HdTextures.h"
#include "../../game/HdText.h"
#include "../../game/TitleMenuFont.h"
#include "../../game/GameOptions.h"
#include "../../game/RoomBackgroundWebp.h"

BOOL plat_dir_list(const char*, PlatDirVisit, void*) { return FALSE; }

// Saves carry their own timestamp; there is no file date on a VMU.
unsigned int plat_file_mtime(const char*) { return 0; }

// The disc's prologue is the PS1 / Director's Cut stream (210.533 s), which picks the
// Director's Cut frames for the Chris-only cut (VideoPlayback.cpp, SelectPrologueCut).
int plat_video_probe_duration_ms(const char*) { return 210533; }

BOOL plat_display_desktop_size(int* width, int* height)
{
    if (width) *width = 0;
    if (height) *height = 0;
    return FALSE;
}

void plat_display_request_apply(void) {}
void plat_request_restart(void) {}
void plat_request_quit(void) {}

// ---- HD textures: never configured, nothing found -------------------------------------
static const char* NoKey(char* out, size_t outSize)
{
    if (out == NULL || outSize == 0) return "";
    out[0] = '\0';
    return out;
}

void HdTextures_Configure(bool, bool) {}
bool HdTextures_ReplaceEnabled(void) { return false; }
bool HdTextures_Active(void) { return false; }
void HdTextures_SetOwnerKey(const void*, const void*, const char*) {}
void HdTextures_SetOwnerKeyPerPalette(const void*, const void*, const char*) {}
bool HdTextures_OwnerPerPalette(const void*) { return false; }
const char* HdTextures_OwnerKey(const void*, const void** tag) { if (tag) *tag = NULL; return NULL; }
void HdTextures_SetBaseFallback(const char*, bool) {}
bool HdTextures_BaseFallbackKnown(const char*) { return false; }
bool HdTextures_NamedDumpWanted(const char*) { return false; }
void HdTextures_DumpNamed(const char*, int, int, const void*) {}
bool HdTextures_FindNamed(const char*, HdPixels*, int*, int*) { return false; }
bool HdTextures_PrefetchNamed(const char*) { return false; }
bool HdTextures_NamedFile(const char*, const char*, char* out, size_t outSize) { NoKey(out, outSize); return false; }
void HdTextures_BeginSource(const char*, int, int) {}
void HdTextures_EndSource(void) {}
const char* HdTextures_SourceFor(int, int) { return NULL; }
void HdTextures_BeginRegionSource(const char*, int, int, int, int, int, int) {}
bool HdTextures_SourceRegion(int*, int*, int*, int*, int*, int*) { return false; }
void HdTextures_BeginPageSource(const char*, int, int, const void*) {}
const void* HdTextures_SourceReference(void) { return NULL; }
bool HdTextures_PictureFor(int, int, const void*, const void**, int*, int*) { return false; }
const char* HdTextures_KeyForPath(const char*, char* out, size_t outSize) { return NoKey(out, outSize); }
void HdTextures_BeginDefer(void) {}
void HdTextures_EndDefer(void) {}
int HdTextures_TryNamed(const char*, HdPixels*, int*, int*, std::string*) { return 0; }
int HdTextures_TryHash(int, int, const void*, HdPixels*, int*, int*, std::string*) { return 0; }
int HdTextures_Poll(const std::string&, HdPixels*, int*, int*) { return 0; }
void HdTextures_NoteLoad(const void*, size_t, const char*) {}
const char* HdTextures_KeyForBuffer(const void*, char* out, size_t outSize) { return NoKey(out, outSize); }
HdBufferScope::HdBufferScope(const void*) {}

// ---- .webp room backgrounds: none, the .pak is loaded --------------------------------
void room_bg_webp_reset(void) {}
int room_bg_webp_preload(const char*, int) { return 0; }
int room_bg_webp_show_cached(int, int) { return 0; }
int room_bg_webp_show_file(const char*, int) { return 0; }
void room_hd_note_bg(const char*, int) {}
void room_hd_note_mask(const char*, int) {}
void room_hd_reset_masks(void) {}
const char* room_hd_bg_key(int) { return NULL; }
const char* room_hd_mask_key(int) { return NULL; }
const char* room_hd_key_for(const char*, char* out, size_t outSize) { return NoKey(out, outSize); }
int room_hd_bg_width(void) { return 0; }
int room_hd_bg_height(void) { return 0; }
void room_hd_note_room(const char*) {}
const char* room_hd_rdt_mask_key(int, char* out, size_t outSize) { return NoKey(out, outSize); }
const char* room_hd_model_key(const void*, char* out, size_t outSize) { return NoKey(out, outSize); }
void room_hd_prefetch(void) {}
void room_hd_prefetch_early(void) {}

// ---- TrueType fonts: none, the game's own 8x8 / 8x14 sheets draw ------------------------
void HdText_NoteFontPage(const unsigned int*, int, int) {}
int HdText_Print8x8(short, short, unsigned short) { return 0; }
void HdText_SetPrint8x8Size(float, int) {}
int HdText_Glyph14(int, int, int, int) { return -1; }
unsigned int HdText_Glyph14Texture(void) { return 0; }
void HdText_Layout14(HdTextGlyphSprite*, int) {}

void title_font_load_sheet(int, void* tim, short texId, short pageOffset, int slot, int unused,
                           short posX, short posY, unsigned int flags)
{
    LoadTexturePage(tim, texId, pageOffset, slot, unused, posX, posY, flags);
}

// ---- The PC OPTIONS menu: the Dreamcast's title opens DREAMCAST OPTIONS instead, and its
// in-game chord keeps the original options screen (GameLoop.cpp) -----------------------
void game_options_state(void) {}
void ingame_options_menu(void) {}
