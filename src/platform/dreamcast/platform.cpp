// platform.cpp - Dreamcast (KallistiOS) implementation of the platform services.
//
// Counterpart of src/platform/linux/platform.cpp.
#include <kos.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

#include "../platform.h"
#include "dc_settings.h"
#include "../../Globals.h"
#include "../../system/ConfigFile.h"

// Where the game's files live. /cd on a disc; a dcload session can point this
// at /pc instead.
#ifndef RE1_DC_ROOT
#define RE1_DC_ROOT "/cd"
#endif

// ---------------------------------------------------------------------------
// Keyboard - the Dreamcast build is driven by the controller (input.cpp).
// ---------------------------------------------------------------------------

int  plat_key_state(int) { return 0; }
void plat_key_event(int, BOOL) {}
void plat_key_flush(void) {}
void plat_input_poll(void) {}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------

DWORD plat_time_ms(void)
{
    return (DWORD)timer_ms_gettime64();
}

// ---------------------------------------------------------------------------
// Filesystem
// ---------------------------------------------------------------------------

// The game's path literals use backslashes and NTFS case. KOS's ISO9660 driver
// compares names without regard to case, so only the separators change.
const char* plat_normalize_path(const char* path, char* buffer, size_t size)
{
    if (path == NULL || buffer == NULL || size == 0) return path;

    size_t i = 0;
    for (; path[i] != '\0' && i + 1 < size; i++) {
        buffer[i] = (path[i] == '\\') ? '/' : path[i];
    }
    buffer[i] = '\0';
    return buffer;
}

BOOL plat_exe_dir(char* out, size_t size)
{
    if (out == NULL || size <= strlen(RE1_DC_ROOT)) return FALSE;
    strcpy(out, RE1_DC_ROOT);
    return TRUE;
}

BOOL plat_path_is_absolute(const char* path)
{
    return (path != NULL && path[0] == '/') ? TRUE : FALSE;
}

BOOL plat_mkdir(const char* path)
{
    char norm[512];
    fs_mkdir(plat_normalize_path(path, norm, sizeof(norm)));
    return TRUE;
}

BOOL plat_file_write(const char* path, const void* data, size_t size)
{
    char norm[512];
    FILE* f = fopen(plat_normalize_path(path, norm, sizeof(norm)), "wb");
    if (f == NULL) return FALSE;
    size_t written = fwrite(data, 1, size, f);
    fclose(f);
    return (written == size) ? TRUE : FALSE;
}

void* plat_file_read_all(const char* path, size_t* outSize)
{
    char norm[512];
    file_t fd = fs_open(plat_normalize_path(path, norm, sizeof(norm)), O_RDONLY);
    if (fd == FILEHND_INVALID) return NULL;

    size_t fileSize = fs_total(fd);
    if (fileSize == (size_t)-1) { fs_close(fd); return NULL; }

    // Same rounding as the original loader.
    void* buffer = malloc((fileSize & ~3u) + 0x10);
    if (buffer == NULL) { fs_close(fd); return NULL; }

    ssize_t got = fs_read(fd, buffer, fileSize);
    fs_close(fd);
    if (got != (ssize_t)fileSize) { free(buffer); return NULL; }

    if (outSize != NULL) *outSize = fileSize;
    return buffer;
}

// Every fopen in the program lands here (linked with -Wl,--wrap=fopen).
// newlib's default stream buffer is 1 KB, so a file read through fread costs
// one disc command per kilobyte, and each command blocks for at least a timer
// tick: a 500 KB file took seconds. A 32 KB buffer makes it 16 sectors a go.

extern "C" FILE* __real_fopen(const char* path, const char* mode);
extern "C" int __real_fclose(FILE* f);

// ---------------------------------------------------------------------------
// Saves and the memory card
//
// The game reads and writes plain files, savedat<N>.dat, and expects to read
// back exactly the bytes it wrote. A memory card stores whole 512-byte blocks
// and wants a VMU header (name and icon for the console's file menu) in front
// of the data. So the game's save folder is the RAM disk (config.ini [Save]
// Path=/ram): at start-up the card's saves are unpacked into it, and when the
// game closes a save it wrote, that file is packaged and stored on the card.
// ---------------------------------------------------------------------------
#define SAVE_RAM_DIR  "/ram"
// The card is reached through KOS's low-level vmufs calls, not /vmu: the /vmu
// file system strips the header on a read but still reports the padded size.
static maple_device_t* SaveCard(void)
{
    return maple_enum_type(0, MAPLE_FUNC_MEMCARD);   // the first memory card found
}

static uint8_t s_vmuIcon[512];    // one 32x32 frame, 4 bits per pixel
static bool s_cardIsGameSave;     // CardStore is writing one of the game's saves

// vmu_save_art.cpp
void dc_save_icon(uint16_t pal[16], uint8_t icon[512]);
bool dc_save_eyecatch(uint8_t* out);
void dc_save_description(char* out, int size);
static FILE* s_saveFile = NULL;   // a save the game has open for writing
static int s_cardErr;             // the last plat_card_write: vmufs_write's answer (-7 = no room)
static int s_cardFree;            // ... and the card's free blocks when it failed
static char  s_saveName[32];

// Write `size` bytes to the card as file `name`, with a VMU header. Returns
// the bytes written to the card, or -1 (no card, card full).
int plat_card_write(const char* name, const char* description, const void* data, int size)
{
    maple_device_t* card = SaveCard();
    if (card == NULL) return -1;

    vmu_pkg_t pkg;
    memset(&pkg, 0, sizeof(pkg));
    strcpy(pkg.desc_short, "RESIDENT EVIL");
    strncpy(pkg.desc_long, description, sizeof(pkg.desc_long) - 1);
    strcpy(pkg.app_id, "RE1-GODA");
    pkg.icon_cnt = 1;
    pkg.eyecatch_type = VMUPKG_EC_NONE;
    dc_save_icon(pkg.icon_pal, s_vmuIcon);          // the Umbrella logo (vmu_save_art.cpp)
    pkg.icon_data = s_vmuIcon;
    // A game save: the room it was made in as the eyecatch, and who / where / time played
    // as its description, the way the game's own save list reads.
    static uint8_t s_eyecatch[32 + 72 * 56 / 2];
    if (s_cardIsGameSave) {
        dc_save_description(pkg.desc_long, (int)sizeof(pkg.desc_long));
        if (dc_save_eyecatch(s_eyecatch)) {
            pkg.eyecatch_type = VMUPKG_EC_16COL;
            pkg.eyecatch_data = s_eyecatch;
        }
    }
    pkg.data_len = size;
    pkg.data = (const uint8_t*)data;

    // A write that fails for want of room is tried once more without the eyecatch (4 blocks
    // less); one that fails for any other reason (the card busy with its screen or the rumble
    // pack on the same cable) is tried again as it is. A failed write leaves the old file whole.
    int written = -1;
    s_cardErr = 0;
    for (int attempt = 0; attempt < 4 && written < 0; attempt++) {
        uint8_t* out = NULL;
        int outSize = 0;
        if (vmu_pkg_build(&pkg, &out, &outSize) != 0) { s_cardErr = -100; break; }
        s_cardErr = vmufs_write(card, name, out, outSize, VMUFS_OVERWRITE);
        free(out);
        if (s_cardErr == 0) { written = outSize; break; }
        s_cardFree = vmufs_free_blocks(card);
        printf("[VMU] %s: write failed (%d), %d blocks free, %d wanted\n", name, s_cardErr,
               s_cardFree, (outSize + 511) / 512);
        if (s_cardErr == -7) {
            if (pkg.eyecatch_type == VMUPKG_EC_NONE) break;
            pkg.eyecatch_type = VMUPKG_EC_NONE;
            pkg.eyecatch_data = NULL;
        } else {
            thd_sleep(150);
        }
    }
    return written;
}

// Read file `name` from the card into `data` (up to `size` bytes of payload).
// Returns the payload size, or -1.
int plat_card_read(const char* name, void* data, int size)
{
    maple_device_t* card = SaveCard();
    if (card == NULL) return -1;

    void* raw = NULL;
    int rawSize = 0;
    if (vmufs_read(card, name, &raw, &rawSize) < 0 || raw == NULL) return -1;

    int got = -1;
    vmu_pkg_t pkg;
    if (vmu_pkg_parse((uint8_t*)raw, (size_t)rawSize, &pkg) == 0 && pkg.data_len > 0) {
        got = pkg.data_len < size ? pkg.data_len : size;
        memcpy(data, pkg.data, (size_t)got);
    }
    free(raw);
    return got;
}

static void CardStore(const char* name)
{
    char path[64];
    void* data = NULL;
    snprintf(path, sizeof(path), SAVE_RAM_DIR "/%s", name);
    ssize_t size = fs_load(path, &data);
    if (size <= 0) return;
    s_cardIsGameSave = true;
    int written = plat_card_write(name, "Resident Evil save data", data, (int)size);
    s_cardIsGameSave = false;
    free(data);
    // The game has already said the save went well (it wrote the RAM disk). Without
    // this the player finds out at the next power-on.
    if (written < 0) {
        char why[40];
        if (SaveCard() == NULL) snprintf(why, sizeof(why), "NO MEMORY CARD FOUND");
        else if (s_cardErr == -7) snprintf(why, sizeof(why), "THE CARD IS FULL: %d BLOCKS FREE", s_cardFree);
        else snprintf(why, sizeof(why), "THE CARD DID NOT ANSWER (%d)", s_cardErr);
        dc_notice("NOT SAVED TO A MEMORY CARD", why);
    }
    printf("[VMU] %s -> card: %d bytes of save, %d written%s\n", name, (int)size, written,
           SaveCard() ? "" : " (no memory card)");
}
// Unpack the card's saves into the RAM disk. Called once at start-up.
void plat_saves_from_card(void)
{
    maple_device_t* card = SaveCard();
    if (card == NULL) return;

    for (int i = 1; i <= 8; i++) {
        char name[16], path[64];
        void* raw = NULL;
        int size = 0;
        snprintf(name, sizeof(name), "savedat%d.dat", i);
        if (vmufs_read(card, name, &raw, &size) < 0 || raw == NULL) continue;

        vmu_pkg_t pkg;
        if (vmu_pkg_parse((uint8_t*)raw, (size_t)size, &pkg) == 0 && pkg.data_len > 0) {
            snprintf(path, sizeof(path), SAVE_RAM_DIR "/%s", name);
            file_t fd = fs_open(path, O_WRONLY | O_CREAT | O_TRUNC);
            if (fd != FILEHND_INVALID) {
                fs_write(fd, pkg.data, (size_t)pkg.data_len);
                fs_close(fd);
            }
            printf("[VMU] card -> %s: %d bytes\n", name, pkg.data_len);
        }
        free(raw);
    }
}
void dc_load_breath(void);

extern "C" FILE* __wrap_fopen(const char* path, const char* mode)
{
    dc_load_breath();
    FILE* f = __real_fopen(path, mode);
    if (f == NULL) return NULL;
    setvbuf(f, NULL, _IOFBF, 32 * 1024);
    const size_t dirLen = sizeof(SAVE_RAM_DIR "/") - 1;
    if (strchr(mode, 'w') != NULL && strncmp(path, SAVE_RAM_DIR "/savedat", dirLen + 7) == 0) {
        s_saveFile = f;
        strncpy(s_saveName, path + dirLen, sizeof(s_saveName) - 1);
        s_saveName[sizeof(s_saveName) - 1] = '\0';
    }
    return f;
}

extern "C" int __wrap_fclose(FILE* f)
{
    int r = __real_fclose(f);
    if (f != NULL && f == s_saveFile) {
        s_saveFile = NULL;
        CardStore(s_saveName);
    }
    return r;
}
// Main RAM is one flat readable region: 16 MB at 0x8c000000.
size_t plat_readable_bytes(const void* p)
{
    uintptr_t a = (uintptr_t)p;
    if (a < 0x8c000000u || a >= 0x8d000000u) return 0;
    return (size_t)(0x8d000000u - a);
}

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------

void plat_debug_output(const char* s)
{
    if (s != NULL) dbgio_write_str(s);
}

// TRUE routes the game's dbg_printf trace to the debug console (serial /
// dcload / the emulator's log).
BOOL plat_is_debugger_present(void)
{
#ifdef RE1_DC_TRACE
    return TRUE;
#else
    return FALSE;
#endif
}

DWORD plat_env_get(const char*, char*, DWORD) { return 0; }

void plat_audio_probe_and_cache_volume(void) {}
void plat_audio_restore_volume(void) {}

// ---------------------------------------------------------------------------
// Task stacks
//
// No MMU protection here: the guard areas are plain memory. Same layout as the
// other platforms, [G0][S0][G1][S1]...[Gcount].
// ---------------------------------------------------------------------------

static unsigned char* s_taskStacks = NULL;
static int s_taskStackCount = 0;
static size_t s_taskStackSize = 0, s_taskStackStep = 0;

// The deepest any task stack has been, in bytes: stacks grow down from the top
// of zero-filled memory, so the first non-zero byte from the bottom marks it.
size_t plat_task_stack_high_water(void)
{
    size_t deepest = 0;
    for (int i = 0; i < s_taskStackCount; i++) {
        const unsigned char* base = s_taskStacks + (size_t)i * s_taskStackStep;
        size_t untouched = 0;
        while (untouched < s_taskStackSize && base[untouched] == 0) untouched++;
        if (s_taskStackSize - untouched > deepest) deepest = s_taskStackSize - untouched;
    }
    return deepest;
}

void* plat_alloc_guarded_stacks(int count, size_t stackSize, size_t guardSize)
{
    size_t total = (size_t)count * (stackSize + guardSize) + guardSize;
    unsigned char* mem = (unsigned char*)memalign(32, total);
    if (mem == NULL) return NULL;
    memset(mem, 0, total);
    s_taskStacks = mem + guardSize;
    s_taskStackCount = count;
    s_taskStackSize = stackSize;
    s_taskStackStep = stackSize + guardSize;
    return mem + guardSize;
}

void plat_fatal(const char* message)
{
    printf("RESIDENT EVIL: %s\n", message ? message : "(fatal)");
    arch_exit();
}

void plat_window_destroy(HWND) {}
void plat_cursor_show(BOOL) {}

BOOL plat_single_instance_check(void) { return TRUE; }

void crashlog_install(void) {}

void crashlog_mark(const char* step)
{
#ifdef RE1_DC_TRACE
    printf("[mark] %s\n", step ? step : "");
#endif
}

int ShowMessageBox(HWND, LPCSTR lpMsg, LPCSTR lpCaption, UINT)
{
    printf("[%s] %s\n", lpCaption ? lpCaption : "RESIDENT EVIL", lpMsg ? lpMsg : "");
    return 1;   // IDOK
}

// CleanupVideoConfigAndSaveAllSettings (0x00497ea0): the settings write.
void CleanupVideoConfigAndSaveAllSettings(void)
{
    if (g_bHasFinalizedSettings) {
        return;
    }
    g_bHasFinalizedSettings = TRUE;
    ConfigFile_Save();
}

// ---- loading while the door animation plays (kos_fs_iso9660.c, cooperative reads) ----
extern "C" {
extern int (*dc_cd_coop_wanted)(void);
extern void (*dc_cd_coop_yield)(void);
}

// The caller may wait a frame at a time when it is the game's loading task (task 0, in
// the game's own thread) and a door animation is running to fill those frames.
//
// "A door animation is running" is DoorSystem's own flag for the room load inside a door
// change, not MSF_ROOM_TRANSITION: InitializeGame sets that bit too, while it starts a new
// game with no door anywhere. Yielding there let task 1 put the opening text up one step
// early, before InitializeGame copied bio_card.dat over the whole game-state block - the
// "message is showing" byte with it - so game_loop found no message to wait for and the
// text was gone after a few letters (both console discs).
int dc_door_room_load_in_flight(void);      // game/DoorSystem.cpp
extern int dc_on_task_stack;                // game/TaskScheduler.cpp
int dc_game_init_load_in_flight(void);      // game/GameStart.cpp: the first room, behind the opening text

static int CoopWanted(void)
{
    // Not while a fade is on either: main_loop suspends task 0 when a fade begins and wakes it
    // when the fade is over, and a fade that holds the screen black is only ended by the
    // loader itself - a frame given away under one never comes back.
    //
    // And only on the task's own stack. The scheduler runs the loader's ExecAsync callbacks
    // (texture pages, models) itself, between tasks, with the task number still 0; a yield from
    // there would save the scheduler's stack as the task's.
    return g_dcSet.loadDoors && dc_on_task_stack && (g_main_state_flags & MSF_FADE_ACTIVE) == 0 &&
           thd_get_current() == (kthread_t*)dc_game_thread && g_CurrentTaskID == 0 &&
           (dc_door_room_load_in_flight() || dc_game_init_load_in_flight());
}

static void CoopYield(void) { Task_sleep(1); }

// The loader's work between disc reads (unpacking, building textures, taking sounds back)
// can run for a quarter of a second without a read in it, and the door stood still for that
// too. The steps that begin a piece of such work call this: once the loading task has held
// the thread for most of a frame, it gives the door its next frame first.
DWORD dc_task_resumed_ms = 0;       // TaskScheduler.cpp: when the running task last got the thread

void dc_load_breath(void)
{
    if (plat_time_ms() - dc_task_resumed_ms >= 12 && CoopWanted()) Task_sleep(1);
}

void dc_coop_install(void)
{
    dc_cd_coop_wanted = CoopWanted;
    dc_cd_coop_yield = CoopYield;
}