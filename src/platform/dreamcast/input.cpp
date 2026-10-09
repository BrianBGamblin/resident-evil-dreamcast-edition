// input.cpp - Dreamcast input backend (maple controller in port A).
//
// Counterpart of src/platform/linux/input.cpp. Publishes the same mask as the
// other backends (docs/GAMEPAD_INPUT.md) into joysticks[0]:
//   bits 0-3  = directions (up, down, left, right)
//   bits 8-19 = buttons (MARNI_XI_BTN_*)
#include <kos.h>

#include <stdio.h>
#include <string.h>

#include "Globals.h"
#include "platform/platform.h"
#include "marni/MarniInput.h"
#include "marni/MarniXInput.h"

static const int kStickDeadzone = 40;   // of +-127

static bool s_padPresent = false;

// ---------------------------------------------------------------------------
// Test input script: /cd/input.txt, one press per line,
//   <seconds since boot> <button> [hold seconds, default 0.2]
// Buttons: A B X Y START UP DOWN LEFT RIGHT L R. Lets a test run drive the
// game with no keyboard focus on the emulator. No file = no script.
// ---------------------------------------------------------------------------
#define SCRIPT_MAX 128
static struct { DWORD startMs, endMs, mask; } s_script[SCRIPT_MAX];
static int s_scriptCount = -1;   // -1 = not loaded yet

static DWORD ScriptButton(const char* name)
{
    static const struct { const char* name; DWORD mask; } kNames[] = {
        { "UP", 1 }, { "DOWN", 2 }, { "LEFT", 4 }, { "RIGHT", 8 },
        { "A", MARNI_XI_BTN_A }, { "B", MARNI_XI_BTN_B },
        { "X", MARNI_XI_BTN_X }, { "Y", MARNI_XI_BTN_Y },
        { "START", MARNI_XI_BTN_START },
        { "L", MARNI_XI_BTN_LB }, { "R", MARNI_XI_BTN_RB },
    };
    for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); i++) {
        if (strcmp(name, kNames[i].name) == 0) return kNames[i].mask;
    }
    return 0;
}

static DWORD ScriptMask(void)
{
    if (s_scriptCount < 0) {
        s_scriptCount = 0;
        FILE* f = fopen("/cd/input.txt", "r");
        if (f != NULL) {
            char line[96], name[16];
            while (fgets(line, sizeof(line), f) != NULL && s_scriptCount < SCRIPT_MAX) {
                float t = 0.0f, hold = 0.2f;
                if (sscanf(line, "%f %15s %f", &t, name, &hold) < 2) continue;
                DWORD mask = ScriptButton(name);
                if (mask == 0) continue;
                s_script[s_scriptCount].startMs = (DWORD)(t * 1000.0f);
                s_script[s_scriptCount].endMs = (DWORD)((t + hold) * 1000.0f);
                s_script[s_scriptCount].mask = mask;
                s_scriptCount++;
            }
            fclose(f);
            printf("[PAD] input script: %d presses\n", s_scriptCount);
        }
    }

    DWORD now = plat_time_ms();
    DWORD mask = 0;
    for (int i = 0; i < s_scriptCount; i++) {
        if (now >= s_script[i].startMs && now < s_script[i].endMs) mask |= s_script[i].mask;
    }
    return mask;
}

static DWORD BuildPadMask(void)
{
    maple_device_t* dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    s_padPresent = (dev != NULL);
    if (dev == NULL) return 0;

    cont_state_t* st = (cont_state_t*)maple_dev_status(dev);
    if (st == NULL) return 0;

    DWORD mask = 0;

    if ((st->buttons & CONT_DPAD_UP)    || st->joyy < -kStickDeadzone) mask |= 1;
    if ((st->buttons & CONT_DPAD_DOWN)  || st->joyy >  kStickDeadzone) mask |= 2;
    if ((st->buttons & CONT_DPAD_LEFT)  || st->joyx < -kStickDeadzone) mask |= 4;
    if ((st->buttons & CONT_DPAD_RIGHT) || st->joyx >  kStickDeadzone) mask |= 8;

    // UP beats DOWN, LEFT beats RIGHT, matching PlayerPad_Update's post-pass.
    if (mask & 1) mask &= ~2u;
    if (mask & 4) mask &= ~8u;

    if (st->buttons & CONT_A)     mask |= MARNI_XI_BTN_A;
    if (st->buttons & CONT_B)     mask |= MARNI_XI_BTN_B;
    if (st->buttons & CONT_X)     mask |= MARNI_XI_BTN_X;
    if (st->buttons & CONT_Y)     mask |= MARNI_XI_BTN_Y;
    if (st->buttons & CONT_START) mask |= MARNI_XI_BTN_START;
    if (st->ltrig > 64)           mask |= MARNI_XI_BTN_LB;
    if (st->rtrig > 64)           mask |= MARNI_XI_BTN_RB;

    return mask | ScriptMask();
}

void CMarniDirectInput::UpdateKeyboardInputState(MasterInputState* pState)
{
    // 0x004202f0: zero keyboardCurr, then test all 32 mapped keys.
    pState->keyboardCurr = 0;
    for (int i = 0; i < 32; i++) {
        if (plat_key_state(pState->keyMap[i]) & 0x8000) {
            pState->keyboardCurr |= (1u << i);
        }
    }
}

void CMarniDirectInput::UpdateAllInputStates(MasterInputState* pState)
{
    // 0x0042057a-0x004206e7: keyboard state transitions.
    UpdateKeyboardInputState(pState);

    DWORD oldPrev = pState->keyboardPrev;
    pState->keyboardRepeat   = oldPrev;
    pState->keyboardPrev     = pState->keyboardCurr;
    pState->frameFlag        = 1;
    pState->keyboardNewPress = (~oldPrev) & pState->keyboardCurr;

    JoystickEntry* pJoy = &pState->joysticks[0];
    DWORD padMask = BuildPadMask();

#ifdef RE1_DC_TRACE
    static DWORD s_lastMask = 0xFFFFFFFFu;
    if (padMask != s_lastMask) {
        printf("[PAD] present=%d mask=0x%05x\n", (int)s_padPresent, (unsigned)padMask);
        s_lastMask = padMask;
    }
#endif

    if (s_padPresent) {
        pJoy->enabled   = 1;
        pJoy->prevPress = pJoy->currPress;
        pJoy->currPress = padMask;
        pJoy->newPress  = (~pJoy->prevPress) & padMask;
    } else {
        pJoy->enabled   = 0;
        pJoy->prevPress = 0;
        pJoy->currPress = 0;
        pJoy->newPress  = 0;
    }
}

void CMarniDirectInput::InitJoysticks(MasterInputState* pState)
{
    BuildPadMask();
    pState->joystickCount = s_padPresent ? 1u : 0u;
}

bool MarniPadIsConnected(void)
{
    return s_padPresent;
}

namespace MarniXInput {
bool IsConnected() { return s_padPresent; }
}
