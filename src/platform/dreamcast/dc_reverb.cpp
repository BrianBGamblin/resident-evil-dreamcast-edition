// dc_reverb.cpp - ROOM ECHO (ATMOSPHERE ULTRA): the sound chip's own DSP gives each room its space.
//
// The AICA runs a 128-step DSP on every output sample. Each channel sends into it (channel
// register 0x20: IMXL the level, ISEL the input), and its two outputs come back into the mix
// left and right (0x2000/0x2004: EFSDL the level, EFPAN the side). The program is one reverb
// (a short predelay, six damped combs, two allpasses a side) written by tools/aica_reverb.py,
// which also checked it on a bit-exact copy of the DSP; each ROOM KIND is only its
// coefficients and delay lengths (dc_reverb_prog.h). Its delay memory is a 64 KB ring in
// sound RAM.
//
// What echoes: every sound in the room - the chip's channels and the second stream, which
// carries the mixed dialogue and the long sound effects (audio.cpp). What does not: the music
// and the movies (the first stream) and the menu's own sounds (dc_reverb_channel).
//
// KOS's sound driver never writes a channel's 0x20 after its start-up clear, so a send set
// here stays until it is set again. All writes go over G2 with a FIFO drain every 8 (a console
// loses writes past that; an emulator never does).
#include <kos.h>
#include <dc/g2bus.h>
#include <dc/spu.h>
#include <dc/sound/sound.h>
#include <stdio.h>

#include "dc_settings.h"
#include "dc_reverb_prog.h"

#define AICA_REG        0xA0700000u
#define REG_CHAN(c, r)  (AICA_REG + (uint32_t)(c) * 0x80u + (r))
#define REG_EFSDL(n)    (AICA_REG + 0x2000u + (uint32_t)(n) * 4u)
#define REG_RBP         (AICA_REG + 0x2804u)
#define REG_COEF(i)     (AICA_REG + 0x3000u + (uint32_t)(i) * 4u)
#define REG_MADRS(i)    (AICA_REG + 0x3200u + (uint32_t)(i) * 4u)
#define REG_MPRO(i)     (AICA_REG + 0x3400u + (uint32_t)(i) * 4u)

#define SEND_LEVEL      14      // IMXL: -3 dB, as aica_reverb.py's SEND_DB
// The second stream's two channels, 6 dB under that. Every send adds into the one DSP input
// (MIXS, 20 bits), and a sound in the middle is at full level on both sides of the stream: at
// SEND_LEVEL a loud one reached 1.4x the input's full scale. An emulator lets that through; the
// chip (as MAME has it) wraps it to the other sign - full-scale cracks run through the echo. The
// piano room's stone wall (mv_wall.wav, peaks at full scale, streamed) went over on 3% of its
// samples (Brian, disc 13: "sounds very bad like something is wrong bad"). Two at -9 dB give a
// sound in the middle the echo of one chip channel at -3 dB, as every other sound has.
#define SEND_LEVEL_STREAM 12
#define RING_ZERO       0x60006000u     // the DSP's 16-bit float zero, twice (0x0000 reads as +0.5)

namespace {

bool s_ready = false;
int s_kind = -1;
uint32_t s_ring = 0;            // sound RAM offset of the ring (2 KB aligned)
int s_dryCh[2] = { -1, -1 };    // the music stream's channels: no send
int s_wetCh = -1;               // the second stream's first channel (two)
int s_writes = 0;

void Put(uint32_t addr, uint32_t v)
{
    if ((s_writes++ & 7) == 0) g2_fifo_wait();
    g2_write_32(addr, v);
}

void Send(int c, int level)
{
    Put(REG_CHAN(c, 0x20), (uint32_t)(level << 4));     // IMXL, ISEL 0
}

// Clear the ring in pieces: KOS's fill holds interrupts off and the sound streams' transfers
// stopped for the whole of it, 64 KB over a console's slow G2 bus on every change of room kind
// (audio.cpp CHIP_UPLOAD_CHUNK).
void ClearRing(void)
{
    for (uint32_t done = 0; done < DC_REVERB_RING_BYTES; done += 4096) {
        const uint32_t n = DC_REVERB_RING_BYTES - done < 4096 ? DC_REVERB_RING_BYTES - done : 4096;
        const bool careful = dc_snd_careful != 0;      // each piece behind the streams' refills (audio.cpp ChipUpload)
        if (careful) kos_stream_bus_lock();
        spu_memset_sq(s_ring + done, RING_ZERO, n);
        if (careful) kos_stream_bus_unlock();
    }
}

}  // namespace

// After both sound streams are open. dry0/dry1: the music stream's channels; wet0, wet0 + 1 the
// second stream's (-1: none).
void dc_reverb_init(int dry0, int dry1, int wet0)
{
    s_wetCh = wet0;
    const uint32_t raw = snd_mem_malloc(DC_REVERB_RING_BYTES + 2048);
    if (raw == 0) {
        printf("[REVERB] no sound RAM for the ring: room echo off\n");
        return;
    }
    s_ring = (raw + 2047) & ~2047u;
    s_dryCh[0] = dry0;
    s_dryCh[1] = dry1;
    // silent while it is set up: outputs off, a zero program
    Put(REG_EFSDL(0), 0);
    Put(REG_EFSDL(1), 0);
    ClearRing();
    Put(REG_RBP, (uint32_t)(DC_REVERB_RBL_CODE << 13) | (s_ring >> 11));
    for (int i = 0; i < 64; i++) Put(REG_MADRS(i), kReverbKinds[DC_REVERB_OFF].madrs[i]);
    for (int i = 0; i < 128; i++) Put(REG_COEF(i), kReverbKinds[DC_REVERB_OFF].coef[i]);
    for (int i = 0; i < 128 * 4; i++) Put(REG_MPRO(i), kReverbMpro[i]);
    for (int c = 0; c < 64; c++)
        Send(c, (c == dry0 || c == dry1) ? 0 : (wet0 >= 0 && (c == wet0 || c == wet0 + 1)) ? SEND_LEVEL_STREAM : SEND_LEVEL);
    s_ready = true;
    s_kind = DC_REVERB_OFF;
    printf("[REVERB] ring at %08lX, music on channels %d/%d, the second stream on %d/%d\n",
           (unsigned long)s_ring, dry0, dry1, wet0, wet0 + 1);
}

// A chip channel about to sound: wet = it is in the room (a menu's sounds are not). The halves of a
// stereo sound send as the stream's do: the same overflow as disc 13's stream, from a stereo sound
// on the chip - the magnum's shot (s&w+1.wav, its middle at 0.78 of full scale) put 1.1x full scale
// into the DSP's input on both halves at -3 dB, a crack through the echo on a console with ULTRA on.
void dc_reverb_channel(int c, bool wet, bool stereo)
{
    if (!s_ready || c < 0 || c > 63 || c == s_dryCh[0] || c == s_dryCh[1]) return;
    if (s_wetCh >= 0 && (c == s_wetCh || c == s_wetCh + 1)) return;
    Send(c, !wet ? 0 : stereo ? SEND_LEVEL_STREAM : SEND_LEVEL);
}

// The room's kind (DC_REVERB_*). The ring is cleared on a change, with the outputs off, so one
// room's echo layout never plays through another's.
void dc_reverb_kind(int kind)
{
    if (!s_ready) return;
    if (g_dcSet.atmos < 3) kind = DC_REVERB_OFF;      // ULTRA only: LIGHT and FULL stay as they were
    if (kind < 0 || kind >= DC_REVERB_KINDS || kind == s_kind) return;
    const ReverbKind& k = kReverbKinds[kind];
    Put(REG_EFSDL(0), 0);
    Put(REG_EFSDL(1), 0);
    for (int i = 0; i < 128; i++) Put(REG_COEF(i), k.coef[i]);
    for (int i = 0; i < 64; i++) Put(REG_MADRS(i), k.madrs[i]);
    ClearRing();
    if (k.wet != 0) {
        Put(REG_EFSDL(0), (uint32_t)(k.wet << 8) | 0x1F);      // EFREG0 hard left
        Put(REG_EFSDL(1), (uint32_t)(k.wet << 8) | 0x0F);      // EFREG1 hard right
    }
    printf("[REVERB] room echo: %s\n", k.name);
    s_kind = kind;
}
