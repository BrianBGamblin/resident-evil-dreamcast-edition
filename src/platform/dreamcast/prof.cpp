// prof.cpp - sampling profiler for the Dreamcast build (RE1_DC_PROF builds only).
//
// A high-priority thread wakes every timer tick (10 ms) and records where the
// game thread was interrupted: its program counter, its return address, and
// the first few code addresses found on its stack (a cheap call chain, good
// enough to see who is blocked in a wait). Printed once a second as
// "P pc:pr:s1:s2:... pc:pr:...". dc\prof_report.ps1 turns a log of those lines
// into per-function histograms.
#ifdef RE1_DC_PROF
#include <kos.h>
#include <stdio.h>

#define PROF_BATCH 100
#define PROF_STACK 6     // code addresses kept from the stack
#define PROF_SCAN  96    // stack words examined

extern char _etext;

static kthread_t* s_target;

static void* prof_thread(void*)
{
    static uint32_t rec[PROF_BATCH][2 + PROF_STACK];
    static char line[PROF_BATCH * (2 + PROF_STACK) * 9 + 8];
    const uint32_t textEnd = (uint32_t)(uintptr_t)&_etext;
    int n = 0;
    for (;;) {
        thd_sleep(10);
        uint32_t* r = rec[n];
        r[0] = s_target->context.pc;
        r[1] = s_target->context.pr;
        const uint32_t* sp = (const uint32_t*)s_target->context.r[15];
        int found = 0;
        if (((uintptr_t)sp & 3) == 0 && (uintptr_t)sp >= 0x8c010000u && (uintptr_t)sp < 0x8cfffe00u) {
            for (int i = 0; i < PROF_SCAN && found < PROF_STACK; i++) {
                uint32_t w = sp[i];
                if (w >= 0x8c010000u && w < textEnd && (w & 1) == 0) r[2 + found++] = w;
            }
        }
        for (; found < PROF_STACK; found++) r[2 + found] = 0;

        if (++n == PROF_BATCH) {
            char* p = line;
            *p++ = 'P';
            for (int i = 0; i < n; i++) {
                p += sprintf(p, " %lx:%lx", (unsigned long)rec[i][0], (unsigned long)rec[i][1]);
                for (int s = 0; s < PROF_STACK && rec[i][2 + s] != 0; s++) {
                    p += sprintf(p, ":%lx", (unsigned long)rec[i][2 + s]);
                }
            }
            *p++ = '\n';
            *p = '\0';
            dbgio_write_str(line);
            n = 0;
        }
    }
    return NULL;
}

void prof_start(kthread_t* target)
{
    s_target = target;
    kthread_attr_t attr = {};
    attr.prio = 1;
    attr.label = "prof";
    thd_create_ex(&attr, prof_thread, NULL);
}
#endif
