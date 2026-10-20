// main.cpp - Dreamcast entry point (KallistiOS).
//
// Counterpart of src/platform/linux/main.cpp: reads config.ini, brings up the
// Marni system, then drives main_loop() at the engine's 33 ms tick.
#include <kos.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "Globals.h"
#include "platform/platform.h"
#include "system/AssetPath.h"
#include "system/ConfigFile.h"
#include "marni/MarniDX.h"
#include "marni/MarniSystem.h"
#include "platform/dreamcast/dc_settings.h"

KOS_INIT_FLAGS(INIT_DEFAULT);

// 0x00441f26: the original's frame interval, 0x21 == 33 ms == 30 ticks/s.
static const int kFrameIntervalMs = 33;

// KOS's main thread stack is fixed at 64 KB; the game's scheduler loop and the
// loaders it calls want more, so the real main runs on its own thread.
#define GAME_STACK_SIZE (512 * 1024)

void plat_input_poll(void);
void plat_saves_from_card(void);
size_t plat_task_stack_high_water(void);
#ifdef RE1_DC_PROF
void prof_start(kthread_t* target);
#endif

// Our copy of the KOS disc driver (kos_fs_iso9660.c).
void dc_texture_stats(int* count, unsigned long* kb);   // MarniDX_PVR.cpp
unsigned long dc_texture_low_kb(void);
void dc_texture_idle_trace(void);
extern "C" int dc_cdlog_live;
extern "C" int dc_sim_slow_drive;
extern "C" unsigned dc_index_entries(void);

void audio_trace_flush(void);   // audio.cpp
void dc_vmu_lcd_start(void);    // vmu_lcd.cpp
void dc_coop_install(void);     // platform.cpp
void dc_rumble_tick(void);      // rumble.cpp
void dc_storm_frame(void);      // dc_storm.cpp: ULTRA's wind outside
extern "C" void dc_aligncheck_dump(void);    // aligncheck.c (prints only in an -AlignCheck build)

static void* game_main(void*)
{
    crashlog_install();
    dc_crash_install();     // exceptions are reported on the screen and the memory card (crash.cpp)

#ifdef RE1_DC_CDLOG
    dc_cdlog_live = 1;   // print every file open
#endif
#ifdef RE1_DC_SLOWDRIVE
    // The emulator's drive answers at once. This makes our disc driver wait
    // the way a real drive seeks and reads, so slow loads and starved sound
    // show up before a disc is burned.
    dc_sim_slow_drive = 1;
#endif

    dc_game_thread = thd_get_current();
    plat_saves_from_card();
    dcopt_load();

    ConfigFile_EnsureExists();
    ConfigFile_Load();
    printf("[DISC] file index: %u entries\n", dc_index_entries());

    g_hWnd = (HWND)1;

    StartSoundSystemAsync(g_hWnd);
    TaskScheduler_Init();

    InitializeMarniSystem();
    if (!IsGraphicsSystemReadyForOperation()) {
        plat_fatal("graphics system failed to initialize");
        return NULL;
    }

    dcopt_apply();
    dc_vmu_lcd_start();
    dc_coop_install();

    g_bWindowFocused = TRUE;
    g_bWindowActive  = TRUE;
    g_bQuitFlag      = FALSE;

    g_dwGameTimer1 = plat_time_ms();

    for (;;) {
        dc_main_passes++;
#ifdef RE1_DC_ALIGNCHECK
        if (dc_main_passes % 900 == 0) dc_aligncheck_dump();    // the list so far, every half minute
#endif
        plat_input_poll();
        audio_trace_flush();
        dc_rumble_tick();
        dc_storm_frame();
        if (g_bQuitFlag) break;

        // Dreamcast Options (or a speed report) owns the frame: the game waits.
        if (dcopt_active()) {
            dcopt_frame();
            g_dwGameTimer1 = plat_time_ms();
            continue;
        }

        DWORD now = plat_time_ms();

        // 0x00441f0c: the frame limiter. Skip a tick that arrives early.
        BOOL bSkipFrame = FALSE;
        if (g_bUseFrameSkip == 1) {
            if (!g_bFrameSkipDetected) {
                if ((int)(kFrameIntervalMs + g_dwGameTimer1) > (int)now &&
                    (int)(g_dwGameTimer1 - 0x10000) < (int)now) {
                    bSkipFrame = TRUE;
                }
            }
        } else {
            if ((int)(g_dwGameTimer1 + 16) > (int)now &&
                (int)(g_dwGameTimer1 - 0x10000) < (int)now) {
                bSkipFrame = TRUE;
            }
        }
        if (bSkipFrame) {
            thd_pass();
            continue;
        }

        g_dwGameTimer1 = now;

        // 0x00441dfe: while a movie is up the loop runs the video state
        // machine instead of the game.
        if (g_bMCINotifyEnabled) {
            if (g_bMCINotifyFlag) {
                UpdateVideoPlayback();
                continue;
            }
            g_bMCINotifyFlag = TRUE;
        }

        const uint64_t loopStart = timer_us_gettime64();
        const int alive = main_loop();
        dc_meter_loop_us = (uint32_t)(timer_us_gettime64() - loopStart);
        if (alive == 0) break;

#ifdef RE1_DC_TRACE
        // Memory headroom, every 20 seconds or so: what malloc holds, what it
        // has free inside that, and how far the heap can still grow.
        // The game's own work a frame (the wait for the video chip taken off), every 150
        // frames: the average and the worst. A pass over 100 ms is a load, counted apart.
        // The emulator runs this about twice as fast as a console, so an average near
        // 16 ms here is a room that will struggle to hold 30 frames a second there.
        {
            static uint32_t s_sum = 0, s_worst = 0, s_n = 0, s_loads = 0;
            const uint32_t work = dc_meter_loop_us > dc_meter_wait_us ? dc_meter_loop_us - dc_meter_wait_us : 0;
            if (work > 100000) s_loads++;
            else { s_sum += work; s_n++; if (work > s_worst) s_worst = work; }
            if (s_n >= 150) {
                printf("[WORK] average %lu us a frame, worst %lu us, %lu loads\n", (unsigned long)(s_sum / s_n),
                       (unsigned long)s_worst, (unsigned long)s_loads);
                s_sum = s_worst = s_n = s_loads = 0;
            }
        }
        static int s_loops = 0;
        if (++s_loops % 600 == 0) {
            struct mallinfo mi = mallinfo();
            int texCount = 0; unsigned long texKb = 0;
            dc_texture_stats(&texCount, &texKb);
            printf("[MEM] heap %d KB in use, %d KB free inside it, %d KB left to grow; video memory %lu KB free; deepest task stack %d KB; %d textures hold %lu KB; video low %lu KB\n",
                   mi.uordblks / 1024, mi.fordblks / 1024,
                   (int)((0x8d000000u - (uintptr_t)sbrk(0)) / 1024), (unsigned long)(pvr_mem_available() / 1024),
                   (int)(plat_task_stack_high_water() / 1024), texCount, texKb, dc_texture_low_kb());
            dc_texture_idle_trace();
        }
#endif

        if ((int)(g_dwSystemTimer1 + 1000) < (int)now) {
            g_dwSystemTimer1 = now;
        }
    }

    CleanupVideoConfigAndSaveAllSettings();
    MarniDX_DestroyGlobal();
    return NULL;
}

int main(int argc, char** argv)
{
    kthread_attr_t attr = {};
    attr.stack_size = GAME_STACK_SIZE;
    attr.label = "game";
    kthread_t* t = thd_create_ex(&attr, game_main, NULL);
#ifdef RE1_DC_PROF
    prof_start(t);
#endif
    thd_join(t, NULL);
    return 0;
}
