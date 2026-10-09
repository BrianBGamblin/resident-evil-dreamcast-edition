// main.cpp - Dreamcast entry point (KallistiOS).
//
// Counterpart of src/platform/linux/main.cpp: reads config.ini, brings up the
// Marni system, then drives main_loop() at the engine's 33 ms tick.
#include <kos.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Globals.h"
#include "platform/platform.h"
#include "system/AssetPath.h"
#include "system/ConfigFile.h"
#include "marni/MarniDX.h"
#include "marni/MarniSystem.h"

KOS_INIT_FLAGS(INIT_DEFAULT);

// 0x00441f26: the original's frame interval, 0x21 == 33 ms == 30 ticks/s.
static const int kFrameIntervalMs = 33;

// KOS's main thread stack is fixed at 64 KB; the game's scheduler loop and the
// loaders it calls want more, so the real main runs on its own thread.
#define GAME_STACK_SIZE (512 * 1024)

void plat_input_poll(void);

static void* game_main(void*)
{
    crashlog_install();

    ConfigFile_EnsureExists();
    ConfigFile_Load();

    g_hWnd = (HWND)1;

    StartSoundSystemAsync(g_hWnd);
    TaskScheduler_Init();

    InitializeMarniSystem();
    if (!IsGraphicsSystemReadyForOperation()) {
        plat_fatal("graphics system failed to initialize");
        return NULL;
    }

    g_bWindowFocused = TRUE;
    g_bWindowActive  = TRUE;
    g_bQuitFlag      = FALSE;

    g_dwGameTimer1 = plat_time_ms();

    for (;;) {
        plat_input_poll();
        if (g_bQuitFlag) break;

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

        if (main_loop() == 0) break;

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
    thd_join(t, NULL);
    return 0;
}
