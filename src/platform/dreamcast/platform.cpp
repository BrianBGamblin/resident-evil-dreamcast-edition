// platform.cpp - Dreamcast (KallistiOS) implementation of the platform services.
//
// Counterpart of src/platform/linux/platform.cpp.
#include <kos.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

#include "../platform.h"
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
extern "C" FILE* __wrap_fopen(const char* path, const char* mode)
{
    FILE* f = __real_fopen(path, mode);
    if (f != NULL) setvbuf(f, NULL, _IOFBF, 32 * 1024);
    return f;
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

void* plat_alloc_guarded_stacks(int count, size_t stackSize, size_t guardSize)
{
    size_t total = (size_t)count * (stackSize + guardSize) + guardSize;
    unsigned char* mem = (unsigned char*)memalign(32, total);
    if (mem == NULL) return NULL;
    memset(mem, 0, total);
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
