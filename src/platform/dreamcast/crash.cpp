// crash.cpp - say where the program died.
//
// On a console there is no serial cable: an exception the kernel does not know how to
// handle stops the machine with the last picture on the screen and the sound chip
// repeating its last buffer, which looks exactly like a hang. Disc 1 did that in the
// main hall on real hardware and told us nothing.
//
// An exception (bad address, misaligned access, illegal instruction, FPU): the handler
// notes what and where, and sends the thread that caused it to a parking function
// instead of back to the instruction that failed. The other threads keep running, so
// the memory card's screen can show the report (vmu_lcd.cpp), and when the thread at
// fault is the game's own, its parking function draws the report on the television.
//
// A hang (a loop that never ends, two threads waiting for each other): the memory
// card's thread notices that the main loop has stopped going round and shows where the
// game's thread is sitting.
//
// What to photograph: the kind (C = crash with its exception code, H = hang), the first
// letters of the thread's name, PC (where), PR (who called), and for a crash the address
// it tried to reach. dc\prof_report.ps1's symbol table turns PC and PR into functions.
#include <kos.h>
#include <arch/irq.h>

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>

#include "dc_settings.h"

DcCrash g_dcCrash;
volatile uint32_t dc_main_passes = 0;       // main.cpp counts the main loop's passes

void dc_crash_screen(void);                 // dcopt.cpp: the report on the television, for ever

namespace {

volatile int s_drawing = 0;

void Park(void)
{
    // The game's thread owns the picture: show the report there. A second fault while
    // drawing it comes back here with s_drawing set, and then the thread only sleeps.
    if (thd_get_current() == (kthread_t*)dc_game_thread && !s_drawing) {
        s_drawing = 1;
#ifdef RE1_DC_TRACE
        // test builds: the code addresses lying on the stack, nearest first (who called whom)
        printf("[CRASH] code %lx pc %08lx pr %08lx addr %08lx sp %08lx\n[CRASH] stack:", (unsigned long)g_dcCrash.code,
               (unsigned long)g_dcCrash.pc, (unsigned long)g_dcCrash.pr, (unsigned long)g_dcCrash.addr, (unsigned long)g_dcCrash.sp);
        const uint32_t* sp = (const uint32_t*)(g_dcCrash.sp & ~3u);
        for (int i = 0, shown = 0; i < 400 && shown < 24 && ((uint32_t)sp >> 24) == 0x8c; i++) {
            const uint32_t v = sp[i];
            if (v >= 0x8c010000u && v < 0x8c200000u && (v & 1) == 0) { printf(" %08lx", (unsigned long)v); shown++; }
        }
        printf("\n");
#endif
        dc_crash_screen();
    }
    for (;;) thd_sleep(500);
}

void OnException(irq_t code, irq_context_t* ctx, void*)
{
    if (g_dcCrash.kind == 0) {
        g_dcCrash.code = (uint32_t)code;
        g_dcCrash.pc = ctx->pc;
        g_dcCrash.pr = ctx->pr;
        g_dcCrash.sp = ctx->r[15];
        g_dcCrash.addr = *(volatile uint32_t*)0xFF00000C;       // TEA: the address that faulted
        const kthread_t* t = thd_get_current();
        memset(g_dcCrash.thread, 0, sizeof(g_dcCrash.thread));
        if (t != NULL) strncpy(g_dcCrash.thread, t->label, sizeof(g_dcCrash.thread) - 1);
        g_dcCrash.kind = 1;
    }
    ctx->pc = (uint32_t)&Park;
}

#ifdef RE1_DC_TRACE
// A failed kernel assertion (a corrupt mutex, a bad free) aborts without saying who
// called: print the code addresses lying on the stack, as Park does for an exception.
void OnAssert(const char* file, int line, const char* expr, const char* msg, const char* func)
{
    uint32_t here;
    printf("[CRASH] assert %s:%d %s: %s %s\n[CRASH] stack:", file, line, func ? func : "", expr ? expr : "",
           msg ? msg : "");
    const uint32_t* sp = &here;
    for (int i = 0, shown = 0; i < 600 && shown < 32; i++) {
        const uint32_t v = sp[i];
        if (v >= 0x8c010000u && v < 0x8c200000u && (v & 1) == 0) { printf(" %08lx", (unsigned long)v); shown++; }
    }
    printf("\n");
    abort();
}
#endif

}  // namespace

void dc_crash_install(void)
{
#ifdef RE1_DC_TRACE
    assert_set_handler(OnAssert);
#endif
    static const irq_t kCodes[] = {
        EXC_DATA_ADDRESS_READ, EXC_DATA_ADDRESS_WRITE, EXC_ILLEGAL_INSTR, EXC_SLOT_ILLEGAL_INSTR,
        EXC_DTLB_MISS_READ, EXC_DTLB_MISS_WRITE, EXC_DTLB_PV_READ, EXC_DTLB_PV_WRITE,
        EXC_FPU, EXC_GENERAL_FPU, EXC_SLOT_FPU, EXC_INITIAL_PAGE_WRITE,
    };
    for (irq_t c : kCodes) irq_set_handler(c, OnException, NULL);
}

// The memory card's thread, about ten times a second: has the main loop stopped?
void dc_crash_watch(uint32_t nowMs)
{
    static uint32_t lastPasses = 0, lastChangeMs = 0;
    if (g_dcCrash.kind == 1) return;
    if (dc_main_passes != lastPasses || lastChangeMs == 0) {
        lastPasses = dc_main_passes;
        lastChangeMs = nowMs | 1;
        if (g_dcCrash.kind == 2) g_dcCrash.kind = 0;     // it was only a very long load
        return;
    }
    // Eight seconds without a pass. The longest thing the main loop does in one pass is
    // start a game from the title, a few seconds of reading on a real drive.
    if (g_dcCrash.kind == 2 || nowMs - lastChangeMs < 8000) return;
    const kthread_t* t = (const kthread_t*)dc_game_thread;
    if (t == NULL) return;
    g_dcCrash.code = 0;
    g_dcCrash.pc = t->context.pc;
    g_dcCrash.pr = t->context.pr;
    g_dcCrash.sp = t->context.r[15];
    // the first code address on its stack: who called the caller
    g_dcCrash.addr = 0;
    const uint32_t* sp = (const uint32_t*)t->context.r[15];
    for (int i = 0; i < 64 && sp != NULL; i++) {
        const uint32_t v = sp[i];
        if (v >= 0x8c010000u && v < 0x8c400000u && (v & 1) == 0 && v != g_dcCrash.pr) { g_dcCrash.addr = v; break; }
    }
    strncpy(g_dcCrash.thread, "game", sizeof(g_dcCrash.thread) - 1);
    g_dcCrash.kind = 2;
}
