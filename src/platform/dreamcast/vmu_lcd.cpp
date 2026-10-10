// vmu_lcd.cpp - the memory card's screen: a running heartbeat trace of the
// player's condition, the one from the status screen, so it can be read without
// opening the menu.
//
//   top:    the trace, scrolling. The beat comes faster as condition drops
//           (FINE, two steps of CAUTION, DANGER) and goes flat at death.
//   bottom: the condition in words; it alternates with POISON while poisoned.
//
// The condition is the status screen's own: (health - 1) / (maxHealth / 4).
// Outside a game (title, menus, movies) the screen shows the game's name.
// Dreamcast Options has the on/off switch (VMU HEARTBEAT).
//
// Runs in its own thread: sending a picture to the card takes a controller-bus
// exchange, which the game's thread should not wait for. This thread must never
// printf (see audio.cpp: a second thread in printf kills the trace output).
#include <kos.h>
#include <dc/maple.h>
#include <dc/maple/vmu.h>
#include <dc/vmufs.h>

#include <string.h>

#include "dc_settings.h"
#include "../../Globals.h"

namespace {

#define LCD_W 48
#define LCD_H 32
#define BASELINE 12          // row of the trace's flat line
#define IN_GAME_MS 20000     // a game counts as running this long after its last frame (room loads)

uint8_t s_lcd[LCD_W * LCD_H / 8];
volatile uint32_t s_lastGameFrameMs = 0;

void Dot(int x, int y)
{
    if (x < 0 || x >= LCD_W || y < 0 || y >= LCD_H) return;
    s_lcd[y * (LCD_W / 8) + (x >> 3)] |= (uint8_t)(0x80 >> (x & 7));
}

// 5x7 capitals, only the letters the screen uses
struct Glyph { char ch; uint8_t rows[7]; };
const Glyph kFont[] = {
    { '0', { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E } },
    { '1', { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { '2', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F } },
    { '3', { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E } },
    { '4', { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 } },
    { '5', { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E } },
    { '6', { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E } },
    { '7', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 } },
    { '8', { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E } },
    { '9', { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C } },
    { 'B', { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E } },
    { 'H', { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'M', { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 } },
    { 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E } },
    { 'D', { 0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E } },
    { 'E', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F } },
    { 'F', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 } },
    { 'G', { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F } },
    { 'I', { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F } },
    { 'N', { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 } },
    { 'O', { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } },
    { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
    { 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } },
    { 'T', { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
    { 'U', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'V', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 } },
};

void Text(int y, const char* s)       // centred
{
    int x = (LCD_W - ((int)strlen(s) * 6 - 1)) / 2;
    for (; *s != '\0'; s++, x += 6) {
        for (const Glyph& g : kFont) {
            if (g.ch != *s) continue;
            for (int r = 0; r < 7; r++)
                for (int c = 0; c < 5; c++)
                    if (g.rows[r] & (0x10 >> c)) Dot(x + c, y + r);
        }
    }
}

// one beat, as rows above (negative) or below the flat line: a small rise, the
// spike and its dip, a rounder rise, then flat until the next beat
const int8_t kBeat[] = { 0, -1, -2, -1, 0, 0, 1, -10, 7, 0, 0, -1, -2, -3, -2, -1 };
const int kBeatLen = (int)sizeof(kBeat);

void Trace(int spacing, int phase)    // spacing 0 = flat line
{
    int prev = BASELINE;
    for (int x = 0; x < LCD_W; x++) {
        int y = BASELINE;
        if (spacing > 0) {
            const int k = (x + phase) % spacing;
            if (k < kBeatLen) y += kBeat[k];
        }
        // join to the last column so the spike is a line, not loose dots
        const int lo = (x == 0 || y < prev) ? y : prev, hi = (x == 0 || y > prev) ? y : prev;
        for (int yy = lo; yy <= hi; yy++) Dot(x, yy);
        prev = y;
    }
}

// Send the picture, and hold the memory card file system's lock until the card has
// taken it. vmu_draw_lcd only queues the exchange and returns; until the next vertical
// blank the card's one transfer frame stays in use, and a save that starts in that
// window fails at its first block read (KOS's vmu_block_read gives up at once on a
// busy frame). With the lock held a save simply waits the few milliseconds.
void Send(maple_device_t* dev)
{
    vmufs_mutex_lock();
    vmu_draw_lcd_rotated(dev, s_lcd);
    for (int i = 0; i < 20 && dev->frame.state != MAPLE_FRAME_VACANT; i++) thd_sleep(5);
    vmufs_mutex_unlock();
}

void* LcdThread(void*)
{
    bool cleared = false;
    uint32_t phase256 = 0;            // trace position, 1/256 column
    uint32_t last = (uint32_t)timer_ms_gettime64();
    for (;;) {
        thd_sleep(100);
        maple_device_t* dev = maple_enum_type(0, MAPLE_FUNC_LCD);
        const uint32_t now = (uint32_t)timer_ms_gettime64();
        const uint32_t dt = now - last;
        last = now;
        if (dev == NULL) continue;

        // A crash or a hang takes the screen, whatever the heartbeat switch says: four
        // lines of eight characters - kind, exception code and thread; PC; PR; address.
        dc_crash_watch(now);
        if (g_dcCrash.kind != 0) {
            static const char kHex[] = "0123456789ABCDEF";
            char line[4][9];
            memset(line, 0, sizeof(line));
            line[0][0] = g_dcCrash.kind == 1 ? 'C' : 'H';
            line[0][1] = kHex[(g_dcCrash.code >> 8) & 15];
            line[0][2] = kHex[(g_dcCrash.code >> 4) & 15];
            line[0][3] = kHex[g_dcCrash.code & 15];
            line[0][4] = ' ';
            for (int i = 0; i < 3; i++) {
                char ch = g_dcCrash.thread[i];
                if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
                line[0][5 + i] = ch ? ch : ' ';
            }
            const uint32_t vals[3] = { g_dcCrash.pc, g_dcCrash.pr, g_dcCrash.addr };
            for (int r = 0; r < 3; r++)
                for (int d = 0; d < 8; d++) line[1 + r][d] = kHex[(vals[r] >> (28 - d * 4)) & 15];
            memset(s_lcd, 0, sizeof(s_lcd));
            for (int r = 0; r < 4; r++) Text(r * 8, line[r]);
            Send(dev);
            continue;
        }

        memset(s_lcd, 0, sizeof(s_lcd));
        if (!g_dcSet.vmuBeat) {
            if (!cleared) { Send(dev); cleared = true; }
            continue;
        }
        cleared = false;

        // signed: the game's thread may stamp a time just after `now` was read
        if (s_lastGameFrameMs == 0 || (int32_t)(now - s_lastGameFrameMs) > IN_GAME_MS) {
            Text(6, "RESIDENT");
            Text(18, "EVIL");
        } else {
            const int health = g_playerEntity.health;
            const int quarter = g_playerEntity.maxHealth >> 2;
            int level = (health < 0) ? -1 : (quarter > 0 ? (health - 1) / quarter : 3);
            if (level > 3) level = 3;
            if (level < 0 && health >= 0) level = 0;
            // columns between beats and columns scrolled a second
            static const int kSpacing[4] = { 20, 26, 32, 40 };
            static const int kSpeed[4]   = { 44, 38, 34, 30 };
            const char* word = "DEAD";
            if (level >= 0) {
                phase256 += dt * (uint32_t)kSpeed[level] * 256 / 1000;
                word = (level == 3) ? "FINE" : (level == 0) ? "DANGER" : "CAUTION";
                // the bits the status screen itself reads as poisoned (MainMenu.cpp: & 0x22)
                if ((g_playerEntity.healthStatusFlags & 0x22) != 0 && ((now / 1000) & 1)) word = "POISON";
            }
            Trace(level >= 0 ? kSpacing[level] : 0, (int)(phase256 >> 8));
            Text(24, word);
        }
        Send(dev);
    }
    return NULL;
}

}  // namespace

// Called by the game loop once a frame of play (GameLoop.cpp).
void dc_vmu_game_frame(void)
{
    s_lastGameFrameMs = (uint32_t)timer_ms_gettime64() | 1;
}

void dc_vmu_lcd_start(void)
{
    kthread_attr_t attr = {};
    attr.stack_size = 16 * 1024;
    attr.label = "vmu lcd";
    attr.create_detached = true;
    thd_create_ex(&attr, LcdThread, NULL);
}
