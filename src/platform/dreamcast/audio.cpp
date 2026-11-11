// audio.cpp - Dreamcast sound backend (software mixer into one AICA stream).
//
// Counterpart of src/platform/linux/audio.cpp: same DirectSound class API, so
// the shared wrappers in src/game/SoundApi.cpp and every caller work unchanged.
// The contract kept from the other backends:
//   - bank indices 1..80, one per loaded WAV (0 == none)
//   - PlaySound(bank, slot): slot != 0 loops forever, slot == 0 plays once
//   - volume is DirectSound millibels (0 full scale, -10000 silence)
//   - GetStatus returns 1 while the bank is playing, 0 otherwise
//
// What differs is memory. The PC keeps every bank's whole WAV in RAM; the
// Dreamcast has 16 MB for everything. Small banks are held in RAM; a bank over
// RAM_BANK_MAX, or one that would push the total over RAM_TOTAL_MAX, keeps its
// file open instead and is read from the disc in windows while it plays.
//
// Only the PC tree's plain PCM WAVs are read (22.05 kHz mostly): no Ogg.
//
// Short sounds play on the sound chip itself. A bank of at most CHIP_FRAMES_MAX frames
// that is not music (the gunshot, a footstep, a door, a short line of dialogue) is loaded
// into the AICA's own 2 MB once and played on one of its channels (two for stereo), at its
// own rate with the chip's interpolation; no copy stays in main RAM and the mixer never
// touches it. The software mixer keeps the music (its fades), the long voice lines and
// the movie sound.
#include <kos.h>
#include <dc/sound/stream.h>
#include <dc/sound/sfxmgr.h>
#include <dc/sound/aica_comm.h>
#include <dc/sound/sound.h>

#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Globals.h"
#include "platform/platform.h"
#include "marni/MarniSound.h"
#include "system/AssetPath.h"
#include "platform/dreamcast/dc_settings.h"

extern "C" int dbglog_level;        // KOS dbglog.c (no header declares it)

#define OUT_RATE        22050
#define MAX_BANKS       81              // 1..80
#define RAM_BANK_MAX    (160 * 1024)    // bytes of PCM: whole in RAM up to this (RVpatA/B, 130-136 KB 3 s loops, were streamed
                                        // beside four others and broke up on a console-speed drive); RAM_TOTAL_MAX still caps them all
#define RAM_TOTAL_MAX   (1280 * 1024)   // the heap has little over 1 MB to spare in a busy room
// A streamed sound's disc windows (two per bank) hold WINDOW_SECONDS of it each, at least
// WINDOW_MIN bytes: the next window is read while the current one plays, so a read may wait on the
// drive that long before the sound runs dry. They held 32 KB, 0.74 s of a 22 kHz 16-bit voice line:
// a room picture or a model loading at the same time on a console drive outlasted it now and then,
// and the line broke up for a moment ("dialogue distortion ... randomly a few times in different
// spots", disc 9). Three seconds outlasts any load the game does while it talks.
#define WINDOW_SECONDS  3
#define WINDOW_MIN      (32 * 1024)
#define WINDOW_MAX      (192 * 1024)
#define WINDOW_BUDGET   (896 * 1024)    // all the long windows together (s_winLong): two music tracks' 264 KB on top
// Each stream's buffer on the chip, a side: 16384 bytes = 371 ms of 22 kHz 16-bit. KOS refills it
// when half of it has played, so a refill may come 186 ms late before the chip runs out and plays
// old sound again. At 8192 that was 93 ms, and a console fell short of it now and then: crackle
// in the music after the character select and the item box's sound, with SHARP PICTURES' reads
// beside them (Brian, discs 16-18), never in an emulator. The movies keep in step: their pictures
// wait for the first of their sound to be heard (plat_audio_movie_heard_ms).
#define STREAM_BUFFER   16384           // bytes a side
#define MIX_FRAMES_MAX  (STREAM_BUFFER / 4)
#define STREAM_FRAMES   (STREAM_BUFFER / 2)                     // frames the chip's buffer holds
#define STREAM_HALF_MS  (STREAM_FRAMES / 2 * 1000 / OUT_RATE)  // a refill later than this plays old sound
// A sound is copied into sound RAM in pieces this big. KOS's copy holds interrupts off and the
// streams' transfers stopped for the whole of it, and a console's G2 bus is slow: a 128 KB storm or
// a stereo sound took the sound thread's turn away for longer than its buffer lasts (no emulator
// shows it - Flycast copies at once). A piece is about a millisecond.
#define CHIP_UPLOAD_CHUNK 4096
#define CHIP_FRAMES_MAX 65534           // the longest sound one AICA channel plays (16-bit loop end)
#define CHIP_CHANNELS   48              // channels the chip banks may use (the stream has its own)

namespace {

// A sound on the chip: its halves in sound RAM. KOS's sound effect holds the same, but KOS loads
// one in a single copy with interrupts off (see CHIP_UPLOAD_CHUNK); this one is filled by ChipUpload
// and started by ChipPlay, which sends the chip what snd_sfx_play_ex sends.
struct ChipSample {
    uint32_t locl, locr;        // sound RAM: the left (or only) half, the right half
    uint32_t len;               // frames
    uint32_t rate;
    uint32_t fmt;               // AICA_SM_8BIT / AICA_SM_16BIT
    bool     stereo;
};

struct Bank {
    bool     active;
    bool     playing;
    bool     loop;
    int      status;           // 1 playing / 0 stopped
    int      vol;              // millibels
    int      pan;              // -10000..10000
    int      gainL, gainR;     // Q12, from vol and pan
    int      sampleRate;
    int      channels;
    int      bytesPerSample;   // 1 or 2
    uint32_t totalFrames;
    uint32_t pos;              // frame index
    uint32_t frac;             // 16.16 fraction of a frame
    uint32_t step;             // 16.16 frames per output frame

    BYTE*    pcm;              // RAM bank: the whole data chunk
    uint32_t pcmBytes;
    uint32_t nameHash;         // of the file's path, for the parked list
    uint8_t  kind;             // 0 a sound effect, 1 music, 2 a voice (Dreamcast Options volumes)
    int      trim;             // millibels this file is played under the game's level (kTrims)
    bool     pending;          // a voice line the sound thread has still to read (LoadPending)
    bool     dry;              // not in the room (the menus' own sounds): no echo (kDry)

    // A chip bank (see the top): its data in sound RAM, the channel it plays on.
    ChipSample* sfx;           // SFXHND_INVALID (null) for a mixed bank
    int      chn;              // -1 when not on a channel
    uint32_t endMs;            // a one-shot is over at this time (it is not polled)
    int      chipVol, chipPan; // 0..255, from vol / pan as gainL / gainR are

    // Fades (see "Music fades" below). Only a bank the game marked as a music channel has them.
    bool     bgm;
    bool     held;             // paused where it is
    bool     softMute;         // faded out because the game set its volume to silence
    bool     reap;             // faded out after a destroy: the disc thread frees it
    uint8_t  fadeThen;         // when a fade-out ends: 0 stay silent, 1 stop, 2 free, 3 hold
    int32_t  fade;             // 0..FADE_FULL, multiplies the gain
    int32_t  fadeStep;         // per FADE_BLOCK frames; negative fades out, 0 = no fade running

    file_t   fd;               // streamed bank: open file, FILEHND_INVALID otherwise
    uint32_t dataOffset;       // of the data chunk in the file
    BYTE*    window;           // winBytes
    uint32_t winBytes;         // the size of window and next (WINDOW_SECONDS of sound)
    uint32_t winStart;         // first frame held
    uint32_t winFrames;        // frames held
    uint32_t winWrap;          // a looping sound's last window: frames of its start held after its end
    BYTE*    next;             // the window read ahead by the sound thread
    uint32_t nextStart;
    uint32_t nextFrames;
    uint32_t nextWrap;
    bool     nextValid;
    uint32_t lateMs;           // when the bank went silent waiting for a window (0 = it is not)
    bool     lateAtStart;      // ... at its first frame: a late start, not a break in the sound
};

Bank s_banks[MAX_BANKS];
uint32_t s_ramTotal = 0;
// Times the mixer had to read the disc itself because the read-ahead had not
// delivered a streamed bank's next window: each one is a gap in the sound.
uint32_t s_lateWindows = 0;
#ifdef RE1_DC_TRACE
// Trace: each silence a late window made, its bank, start and length, for the game's thread to print
struct Gap { uint32_t atMs, ms; int bank; };
Gap s_gaps[32];
volatile uint32_t s_gapWrite = 0, s_gapRead = 0;
#endif
}  // namespace
int dc_audio_clear = 1;         // clarity lift (StreamCallback); script "CLEAR <0|1>" for A/B
unsigned dc_audio_late_windows(void) { return s_lateWindows; }
// The performance meter's sound line (MarniDX_PVR.cpp), since the game started: breaks in a
// streamed sound and the longest, and the sound thread's refills of the chip - the longest wait
// between two, and how many waits were long enough for the chip to play out its buffer (STREAM_HALF_MS).
volatile uint32_t dc_snd_gaps, dc_snd_gap_max_ms, dc_snd_under, dc_snd_wait_max_ms;
// The meter's third line: bytes copied into sound RAM since the game started and the longest single
// copy (ms); stored sounds thrown out of sound RAM to make room for a new one; sounds that found no
// room there even so (they are mixed or streamed instead).
volatile uint32_t dc_snd_up_bytes, dc_snd_up_max_ms, dc_snd_evicted, dc_snd_no_room;
// TOOLS > SOUND LOADING (dcopt.cpp; not saved): 1 = a copy into sound RAM waits its turn behind the
// streams' refills (ChipUpload), 0 = as discs up to 23 did it.
int8_t dc_snd_careful = 1;
extern "C" void kos_stream_bus_lock(void);
extern "C" void kos_stream_bus_unlock(void);
namespace {
int s_lateBank = 0;             // the bank of the last late window (trace)
uint32_t s_winLong = 0;         // bytes held by windows longer than WINDOW_MIN (WINDOW_BUDGET)

mutex_t s_lock = MUTEX_INITIALIZER;
// The bank whose window the sound thread is reading from the disc outside s_lock (0 = none),
// so that bank cannot be closed under the read. It was a lock held through the read, and
// then the loader's DestroySound of ANY bank waited out a seek (0.3 s of a door standing
// still); now only the bank being read makes its destroyer wait.
int s_ioBank = 0;
snd_stream_hnd_t s_stream = SND_STREAM_INVALID;      // the music and the movies: dry
snd_stream_hnd_t s_streamWet = SND_STREAM_INVALID;   // the rest of the mix: through the room's echo (dc_reverb.cpp)
int s_suspended = 0;

// Movie sound: the video player (video.cpp) pushes the PCM that goes with each
// picture into this ring; the mixer plays it out. Counters are in frames.
// 1.1 s. The player keeps up to 872 ms past the picture due read (video.cpp Pump) plus the picture
// it is on (100 ms at 10 fps), and the mixer has taken only 186 ms of it at the low point of its
// buffer on the chip: up to 786 ms waiting. At 743 ms the ring ran over and the sound skipped -
// held at most 16035 of 16384 frames in the emulator; on a console the opening movie lost about
// 40 ms in ten seconds in small skips, each a pop (Brian, disc 20, IMG_6770).
#define MOVIE_FIFO_FRAMES 24576
int16_t s_movie[MOVIE_FIFO_FRAMES * 2];
uint32_t s_movieRead = 0, s_movieWrite = 0;
uint32_t s_movieFade = 0, s_movieFadeLen = 0;   // movie sound rising from silence: frames done, frames in all
uint32_t s_movieDropped = 0;                     // movie sound frames that did not fit in the ring
uint32_t s_movieHigh = 0;                        // the most the ring held
bool s_movieHold = false;                        // movie sound kept waiting until its first picture is up
// When the movie's sound is let go (plat_audio_movie_hold(0)), the mixer notes when the chip will
// play the first of it, and the pictures wait for that (video.cpp): the first stream's buffer is
// 371 ms, and pictures run from the moment the sound was let go were up to that far ahead of it.
bool s_movieMark = false;                        // note the next movie sound mixed
volatile uint32_t s_movieHeardMs = 0;            // when it will be heard (timer ms | 1; 0 = not yet)
uint32_t s_dryWritten = 0;                       // frames handed to the first stream, mod STREAM_FRAMES (KOS's write position)
int s_dryCh = 0;                                 // the first stream's left channel

int16_t s_out[MIX_FRAMES_MAX * 2];
int32_t s_acc[MIX_FRAMES_MAX * 2];      // both streams' callbacks run on the poll thread, one after the other

// Music fades. The PC game ends a track by setting its volume to silence and stopping it,
// all within a few frames: a hard cut, and what the first console players of this port
// heard as music that "just hard stops" on leaving a room. Here a music channel that is
// muted, stopped or destroyed while it can be heard fades out first, in the mixer; the game
// goes on at once (its handle is free, its status reads stopped) and the bank is stopped or
// freed when the fade is over. New music can start during that fade, so two tracks blend.
#define FADE_FULL   65536
#define FADE_BLOCK  32
inline int32_t FadeStepFor(int ms)
{
    const int32_t step = (int32_t)((int64_t)FADE_FULL * FADE_BLOCK * 1000 / ((int64_t)ms * OUT_RATE));
    return step > 0 ? step : 1;
}

void UpdateGain(Bank& b);

// ---- the chip banks' channels ----------------------------------------------
uint64_t s_chipPool = 0;        // the channels set aside for chip banks
int8_t s_chipOwner[64];         // the bank on each channel, 0 = free
uint32_t s_chipBytes = 0;       // sound RAM held by chip banks and parked ones

#ifdef RE1_DC_TRACE
extern "C" unsigned kos_stream_guard_checks, kos_stream_guard_bad;
unsigned s_chipGuardChecks = 0, s_chipGuardBad = 0;
#endif

void ChipCommand(int chn, uint32_t what, int vol, int pan)
{
    AICA_CMDSTR_CHANNEL(tmp, cmd, chan);
    cmd->cmd = AICA_CMD_CHAN;
    cmd->timestamp = 0;
    cmd->size = AICA_CMDSTR_CHANNEL_SIZE;
    cmd->cmd_id = chn;
    chan->cmd = AICA_CH_CMD_UPDATE | what;
    chan->vol = (uint32)vol;
    chan->pan = (uint32)pan;
    snd_sh4_to_aica(tmp, cmd->size);
}

// Sound RAM for a chip sound of `chanBytes` a half (32-byte multiple). Null when there is none.
ChipSample* ChipNew(uint32_t chanBytes, uint32_t frames, int rate, int bytesPerSample, int channels)
{
    ChipSample* s = (ChipSample*)calloc(1, sizeof(ChipSample));
    if (s == NULL) return NULL;
    s->len = frames;
    s->rate = (uint32_t)rate;
    s->fmt = bytesPerSample == 2 ? AICA_SM_16BIT : AICA_SM_8BIT;
    s->stereo = channels > 1;
    s->locl = snd_mem_malloc(chanBytes);
    if (s->locl != 0 && s->stereo) s->locr = snd_mem_malloc(chanBytes);
    if (s->locl == 0 || (s->stereo && s->locr == 0)) {
        if (s->locl != 0) snd_mem_free(s->locl);
        free(s);
        return NULL;
    }
    return s;
}

void ChipFree(ChipSample* s)
{
    if (s == NULL) return;
    snd_mem_free(s->locl);
    if (s->stereo) snd_mem_free(s->locr);
    free(s);
}

// Copy into sound RAM a piece at a time (CHIP_UPLOAD_CHUNK); s_lock must NOT be held - the sound
// thread mixes meanwhile. `src` is 32-byte aligned and `bytes` a multiple of 32.
// Each piece waits its turn on the bus (dc_snd_careful): it is not begun while a stream's refill is
// being transferred, and no refill begins in the middle of it. Without that every piece suspends a
// transfer in flight for as long as the piece takes, and a run of them (one 200 KB sound, or a
// room's thirty) could hold a refill off past the 186 ms the chip gives it.
void ChipUpload(uint32_t dst, const BYTE* src, uint32_t bytes)
{
    const uint64_t t0 = timer_us_gettime64();
    for (uint32_t done = 0; done < bytes; done += CHIP_UPLOAD_CHUNK) {
        const uint32_t n = bytes - done < CHIP_UPLOAD_CHUNK ? bytes - done : CHIP_UPLOAD_CHUNK;
        const bool careful = dc_snd_careful != 0;
        if (careful) kos_stream_bus_lock();
        spu_memload_sq(dst + done, (void*)(src + done), n);
        if (careful) kos_stream_bus_unlock();
    }
    const uint32_t ms = (uint32_t)((timer_us_gettime64() - t0) / 1000);
    dc_snd_up_bytes += bytes;
    if (ms > dc_snd_up_max_ms) dc_snd_up_max_ms = ms;
}

// Start a chip sound on channel chn (and chn + 1 for stereo): what snd_sfx_play_ex sends.
// The chip reads the sample AT the loop end address as well, and in a loop takes it for the
// loop's first one (Sega's AICA manual: "loop processing is premised on data corresponding to LSA
// and LEA having the same value"). So a looping sound ends at the guard sample after its last one,
// a copy of its first (LoadWav), and a sound played once ends at its own last sample. Before, a
// loop read a zero there (or the next sound in sound RAM when its size was a multiple of 32) in
// place of its first sample every turn, and every sound played once read the first sample of
// whatever followed it in sound RAM as it ended. An emulator wraps for itself and hid both.
void ChipPlay(int chn, const ChipSample* s, int vol, int pan, bool loop)
{
    AICA_CMDSTR_CHANNEL(tmp, cmd, chan);
    uint32_t size = s->len;
    if (size >= 65535) size = 65534;
    cmd->cmd = AICA_CMD_CHAN;
    cmd->timestamp = 0;
    cmd->size = AICA_CMDSTR_CHANNEL_SIZE;
    cmd->cmd_id = chn;
    chan->cmd = AICA_CH_CMD_START;
    chan->base = s->locl;
    chan->type = s->fmt;
    chan->length = size;
    chan->loop = loop ? 1 : 0;
    chan->loopstart = 0;
    chan->loopend = loop ? size : (size > 1 ? size - 1 : 1);
    chan->freq = s->rate;
    chan->vol = (uint32)vol;
    if (!s->stereo) {
        chan->pan = (uint32)pan;
        snd_sh4_to_aica(tmp, cmd->size);
    } else {
        chan->pan = 0;
        snd_sh4_to_aica_stop();
        snd_sh4_to_aica(tmp, cmd->size);
        cmd->cmd_id = chn + 1;
        chan->base = s->locr;
        chan->pan = 255;
        snd_sh4_to_aica(tmp, cmd->size);
        snd_sh4_to_aica_start();
    }
}

bool IsStereo(const Bank& b) { return b.channels == 2; }

// Take a bank off its channel(s), stopping them.
void ChipRelease(Bank& b)
{
    if (b.chn < 0) return;
    for (int k = 0; k < (IsStereo(b) ? 2 : 1); k++) {
        snd_sfx_stop(b.chn + k);
        s_chipOwner[b.chn + k] = 0;
    }
    b.chn = -1;
}

// A free channel (and the next one, for stereo). One-shots whose time is up give theirs back.
int ChipAlloc(bool stereo)
{
    const uint32_t now = (uint32_t)timer_ms_gettime64();
    for (int c = 0; c < 64; c++) {
        const int o = s_chipOwner[c];
        if (o != 0 && !s_banks[o].loop && (int32_t)(now - s_banks[o].endMs) >= 0) {
            s_banks[o].chn = -1;
            s_banks[o].status = 0;
            s_banks[o].playing = false;
            s_chipOwner[c] = 0;
        }
    }
    for (int c = 0; c < 64 - (stereo ? 1 : 0); c++) {
        if (!(s_chipPool >> c & 1) || s_chipOwner[c] != 0) continue;
        if (stereo && (!(s_chipPool >> (c + 1) & 1) || s_chipOwner[c + 1] != 0)) continue;
        return c;
    }
    return -1;
}

void ChipLevels(Bank& b)
{
    if (b.chn < 0) return;
    if (IsStereo(b)) {      // its two halves left and right (both centred for SOUND: MONO)
        ChipCommand(b.chn, AICA_CH_UPDATE_SET_VOL | AICA_CH_UPDATE_SET_PAN, b.chipVol, g_dcSet.mono ? 128 : 0);
        ChipCommand(b.chn + 1, AICA_CH_UPDATE_SET_VOL | AICA_CH_UPDATE_SET_PAN, b.chipVol, g_dcSet.mono ? 128 : 255);
    } else {
        ChipCommand(b.chn, AICA_CH_UPDATE_SET_VOL | AICA_CH_UPDATE_SET_PAN, b.chipVol, b.chipPan);
    }
}

// Start a chip bank on a free channel (s_lock held).
void ChipStart(Bank& b, int bank)
{
    ChipRelease(b);
    const int c = s_suspended ? -1 : ChipAlloc(IsStereo(b));
    if (c < 0) {
        b.playing = false;          // no channel free (all 48 busy): not heard
        b.status = 0;
        return;
    }
    for (int k = 0; k < (IsStereo(b) ? 2 : 1); k++) s_chipOwner[c + k] = (int8_t)bank;
    b.chn = c;
    for (int k = 0; k < (IsStereo(b) ? 2 : 1); k++) dc_reverb_channel(c + k, !b.dry, IsStereo(b));
#ifdef RE1_DC_TRACE
    // Trace: is the guard sample in sound RAM (after the last sample) the sound's first one?
    for (int k = 0; k < (IsStereo(b) ? 2 : 1); k++) {
        const uint32_t at = SPU_RAM_UNCACHED_BASE | (k == 0 ? b.sfx->locl : b.sfx->locr);
        const uint32_t end = at + b.sfx->len * (uint32_t)b.bytesPerSample;
        const bool same = b.bytesPerSample == 2 ? g2_read_16(at) == g2_read_16(end) : g2_read_8(at) == g2_read_8(end);
        s_chipGuardChecks++;
        if (!same) s_chipGuardBad++;
    }
#endif
    ChipPlay(c, b.sfx, b.chipVol, b.chipPan, b.loop);
    if (IsStereo(b) && g_dcSet.mono) ChipLevels(b);
    b.endMs = (uint32_t)timer_ms_gettime64() + (uint32_t)((uint64_t)b.totalFrames * 1000 / (uint32_t)b.sampleRate) + 20;
}

void FadeReset(Bank& b)
{
    b.held = false;
    b.softMute = false;
    b.fade = FADE_FULL;
    b.fadeStep = 0;
    b.fadeThen = 0;
}

void UpdateGain(Bank& b)
{
    float amp;
    if (b.vol <= -10000) amp = 0.0f;
    else if (b.vol >= 0) amp = 1.0f;
    else amp = powf(10.0f, (float)b.vol / 2000.0f);
    // Dreamcast Options: MUSIC / SOUND EFFECTS / DIALOGUE VOLUME, tenths of the game's level
    amp *= (float)(b.kind == 1 ? g_dcSet.volMusic : b.kind == 2 ? g_dcSet.volVoice : g_dcSet.volSfx) * 0.1f;
    if (b.trim != 0) amp *= powf(10.0f, (float)b.trim / 2000.0f);
    // DirectSound's pan, which is what the game's numbers mean: hundredths of a decibel
    // taken off ONE side - the left for a positive value, the right for a negative one -
    // and nothing off the other. Centre is both sides at full level. The first version
    // here split the level between the sides ((10000 -+ pan) / 20000), which put every
    // voice, effect and music track 6 dB under the PC game and under this port's own
    // movie sound (first console report: "audio seems a little bit low ... especially
    // on voice and SFX").
    float left = amp, right = amp;
    if (b.pan > 0) left *= powf(10.0f, (float)-b.pan / 2000.0f);
    else if (b.pan < 0) right *= powf(10.0f, (float)b.pan / 2000.0f);
    b.gainL = (int)(left * 4096.0f);
    b.gainR = (int)(right * 4096.0f);
    if (b.sfx != SFXHND_INVALID) {
        // The chip: a level 0..255 (linear; it attenuates in 0.375 dB steps) and a pan that
        // takes 3 dB steps off one side, as the game's own pan does.
        const int v = (int)(amp * 255.0f + 0.5f);
        b.chipVol = v > 255 ? 255 : v;
        int steps = (b.pan < 0 ? -b.pan : b.pan) / 300;
        if (steps > 15) steps = 15;
        b.chipPan = g_dcSet.mono || steps == 0 ? 128 : b.pan > 0 ? 128 + steps * 8 : 127 - steps * 8;
        ChipLevels(b);
    }
}

inline int32_t Sample(const Bank& b, const BYTE* base, uint32_t frame, int channel)
{
    const BYTE* p = base + (frame * (uint32_t)b.channels + (uint32_t)channel) * (uint32_t)b.bytesPerSample;
    if (b.bytesPerSample == 1) return ((int32_t)p[0] - 128) << 8;   // 8-bit WAV is unsigned
    return (int32_t)(int16_t)((unsigned)p[0] | ((unsigned)p[1] << 8));
}

void StopBank(Bank& b);

// A fade-out has reached silence.
void FadeDone(Bank& b)
{
    const int then = b.fadeThen;
    b.fadeStep = 0;
    b.fadeThen = 0;
    b.fade = 0;
    if (then == 1) {
        StopBank(b);
        b.fade = FADE_FULL;
        UpdateGain(b);          // volumes set during the fade were only stored
    } else if (then == 2) {
        b.playing = false;
        b.status = 0;
        b.reap = true;
    } else if (then == 3) {
        b.held = true;
    }
}

// A window holds frames start.. start + frames - 1 and, the last window of a looping sound,
// frames 0.. wrap - 1 after them
bool Holds(uint32_t start, uint32_t frames, uint32_t wrap, uint32_t pos)
{
    return (pos >= start && pos < start + frames) || pos < wrap;
}

void MixBank(Bank& b, int32_t* out, int frames)
{
    const int ch1 = (b.channels == 1) ? 0 : 1;
    int gl = b.gainL, gr = b.gainR;
    if (b.fade != FADE_FULL) {
        gl = (gl * (b.fade >> 4)) >> 12;
        gr = (gr * (b.fade >> 4)) >> 12;
    }
    for (int f = 0; f < frames; ++f) {
        if (b.fadeStep != 0 && (f & (FADE_BLOCK - 1)) == 0) {
            const int32_t next = b.fade + b.fadeStep;
            if (next >= FADE_FULL) { b.fade = FADE_FULL; b.fadeStep = 0; }
            else if (next <= 0) { FadeDone(b); if (!b.playing || b.held) return; }
            else b.fade = next;
            gl = (b.gainL * (b.fade >> 4)) >> 12;
            gr = (b.gainR * (b.fade >> 4)) >> 12;
        }
        if (b.pos >= b.totalFrames) {
            if (!b.loop) { b.playing = false; b.status = 0; return; }
            b.pos %= b.totalFrames;
        }

        const BYTE* base;
        uint32_t index;
        if (b.pcm != NULL) {
            base = b.pcm;
            index = b.pos;
        } else {
            if (!Holds(b.winStart, b.winFrames, b.winWrap, b.pos)) {
                if (b.nextValid && Holds(b.nextStart, b.nextFrames, b.nextWrap, b.pos)) {
                    // the window read ahead: swap it in, no disc access here
                    BYTE* w = b.window; b.window = b.next; b.next = w;
                    b.winStart = b.nextStart;
                    b.winFrames = b.nextFrames;
                    b.winWrap = b.nextWrap;
                    b.nextValid = false;
                    if (b.lateMs != 0) {
                        const uint32_t now = (uint32_t)timer_ms_gettime64();
                        if (!b.lateAtStart) {
                            const uint32_t ms = now - b.lateMs;
                            ++dc_snd_gaps;
                            if (ms > dc_snd_gap_max_ms) dc_snd_gap_max_ms = ms;
                            // back in over 6 ms: cut in mid-wave the sound clicks, and a few of
                            // those are the crackle (Brian, disc 18)
                            if (b.fade == FADE_FULL && b.fadeStep == 0) {
                                b.fade = 0;
                                b.fadeStep = FadeStepFor(6);
                                gl = gr = 0;
                            }
                        }
#ifdef RE1_DC_TRACE
                        s_gaps[s_gapWrite % 32] = { b.lateMs, now - b.lateMs, (int)(&b - s_banks) };
                        s_gapWrite++;
#endif
                        b.lateMs = 0;
                    }
                } else {
                    // Not read yet. The bank waits, silent, where it is: the read is
                    // the disc thread's (Prefetch). Reading here stopped the whole
                    // mix for as long as the drive took, and the sound chip went
                    // round its buffer again - the gunshot heard twice on a console.
                    ++s_lateWindows;
                    s_lateBank = (int)(&b - s_banks);
                    if (b.lateMs == 0) {
                        b.lateMs = (uint32_t)timer_ms_gettime64() | 1;
                        b.lateAtStart = b.pos == 0;
                    }
                    if (b.fadeStep < 0) FadeDone(b);    // nothing to fade: it is silent already
                    return;
                }
            }
            base = b.window;
            index = b.pos >= b.winStart ? b.pos - b.winStart : b.winFrames + b.pos;
        }

        out[f * 2 + 0] += (Sample(b, base, index, 0) * gl) >> 12;
        out[f * 2 + 1] += (Sample(b, base, index, ch1) * gr) >> 12;

        b.frac += b.step;
        b.pos += b.frac >> 16;
        b.frac &= 0xFFFF;
    }
}

// The AICA stream asks for `bytes` of interleaved stereo S16. Two streams: the first carries the
// music and the movie sound, the second every other mixed bank (the long dialogue, the long sound
// effects), whose channels send into the room's echo; the music is not in the room.
char s_traceLine[256];
volatile bool s_traceReady = false;

void* StreamCallback(snd_stream_hnd_t hnd, int bytes, int* received)
{
    const bool wet = hnd == s_streamWet;
    const uint64_t mixStart = timer_us_gettime64();
    int frames = bytes / 4;
    if (frames > MIX_FRAMES_MAX) frames = MIX_FRAMES_MAX;

    memset(s_acc, 0, (size_t)frames * 2 * sizeof(int32_t));

    mutex_lock(&s_lock);
    const uint32_t movieFrom = s_movieRead;
    for (int f = 0; f < frames && !wet && !s_movieHold && s_movieRead != s_movieWrite; ++f) {
        const int16_t* m = s_movie + (s_movieRead % MOVIE_FIFO_FRAMES) * 2;
        if (s_movieFade < s_movieFadeLen) {
            const int32_t g = (int32_t)((s_movieFade * 4096u) / s_movieFadeLen);
            s_acc[f * 2 + 0] += (m[0] * g) >> 12;
            s_acc[f * 2 + 1] += (m[1] * g) >> 12;
            s_movieFade++;
        } else {
            s_acc[f * 2 + 0] += m[0];
            s_acc[f * 2 + 1] += m[1];
        }
        s_movieRead++;
    }
    const int f0 = s_movieRead != movieFrom ? 0 : frames;      // the movie's sound starts the call
    if (s_movieMark && !wet && f0 < frames) {
        // the first of the movie's sound since it was let go goes into the chip's buffer at
        // s_dryWritten + f0, behind where the chip plays (KOS fills what has been played): it is
        // heard when the chip comes round to it
        const uint32_t play = snd_get_pos((unsigned)s_dryCh) % STREAM_FRAMES;
        const uint32_t ahead = (s_dryWritten + (uint32_t)f0 + STREAM_FRAMES - play) % STREAM_FRAMES;
        s_movieHeardMs = ((uint32_t)(mixStart / 1000) + ahead * 1000u / OUT_RATE) | 1;
        s_movieMark = false;
    }
    if (!s_suspended) {
        for (int i = 1; i < MAX_BANKS; ++i) {
            Bank& b = s_banks[i];
            // the music and the menus' own streamed sounds (Select05, the music after the character
            // select) on the first stream, out of the room's echo; the rest on the second
            const bool dryBank = b.kind == 1 || b.dry;
            if (b.active && b.playing && !b.held && b.totalFrames > 0 && b.sfx == SFXHND_INVALID &&
                (s_streamWet == SND_STREAM_INVALID || dryBank != wet)) MixBank(b, s_acc, frames);
        }
    }
#ifdef RE1_DC_TRACE
    if (!wet) {
        // Trace: how fast the chip takes the first stream's sound, from its own play position. It is
        // 22050 frames a second when the chip plays every sample of its buffer; KOS's stream looped
        // one sample short and it read 22052.7 (kos_snd_stream.c).
        static uint64_t s_rateT0 = 0, s_rateTotal = 0, s_ratePlayed0 = 0, s_rateNext = 0;
        const uint32_t play = snd_get_pos((unsigned)s_dryCh) % STREAM_FRAMES;
        const uint64_t nowUs = timer_us_gettime64();
        const uint64_t played = s_rateTotal - (s_dryWritten + STREAM_FRAMES - play) % STREAM_FRAMES;
        if (s_rateT0 == 0 && s_rateTotal >= 4 * STREAM_FRAMES) { s_rateT0 = nowUs; s_ratePlayed0 = played; s_rateNext = nowUs + 20000000; }
        else if (s_rateT0 != 0 && nowUs >= s_rateNext && !s_traceReady) {
            const double rate = (double)(played - s_ratePlayed0) * 1e6 / (double)(nowUs - s_rateT0);
            sprintf(s_traceLine, "[RATE] the chip took %.2f frames a second of the music stream over %lu s; guard samples wrong: streams %u of %u, chip sounds %u of %u",
                    rate, (unsigned long)((nowUs - s_rateT0) / 1000000),
                    kos_stream_guard_bad, kos_stream_guard_checks, s_chipGuardBad, s_chipGuardChecks);
            s_traceReady = true;
            s_rateNext = nowUs + 20000000;
        }
        s_rateTotal += (uint64_t)frames;
    }
#endif
    if (!wet) s_dryWritten = (s_dryWritten + (uint32_t)frames) % STREAM_FRAMES;
    mutex_unlock(&s_lock);

    if (g_dcSet.mono) {
        for (int f = 0; f < frames; ++f) {
            const int32_t m = (s_acc[f * 2] + s_acc[f * 2 + 1]) / 2;
            s_acc[f * 2] = s_acc[f * 2 + 1] = m;
        }
    }
    // Clarity. The sound chip plays this 22 kHz stream at its own 44.1 kHz by drawing a straight
    // line between samples, and that dulls the top: about -2 dB at 5 kHz, -4 dB at 8 kHz, -7 dB
    // at 10 kHz, where speech and cymbals are clear (Brian, disc 10: "a little muffled ... lacks
    // a bit of balance and clarity"). A small three-tap lift undoes most of it before the chip:
    //     y = (1 + 2a) x[n-1] - a (x[n-2] + x[n]),  a = 0.16
    // flat at the bottom, +2.6 dB at 5 kHz, +4 dB at 8 kHz. One sample later, which no one hears.
    if (dc_audio_clear) {
        static int32_t s_hist[2][2][2];     // per stream: the last two samples of each side, from its previous call
        int32_t (*s_h)[2] = s_hist[wet ? 1 : 0];
        for (int f = 0; f < frames; ++f) {
            for (int c = 0; c < 2; ++c) {
                const int32_t x = s_acc[f * 2 + c], x1 = s_h[c][0], x2 = s_h[c][1];
                s_h[c][1] = x1;
                s_h[c][0] = x;
                s_acc[f * 2 + c] = (1352 * x1 - 164 * (x2 + x)) >> 10;
            }
        }
    }
    for (int i = 0; i < frames * 2; ++i) {
        int32_t v = s_acc[i];
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        s_out[i] = (int16_t)v;
    }

#ifdef RE1_DC_TRACE
    // About once a second: the loudest sample mixed and which banks are sounding.
    static int s_peak = 0, s_framesSeen = 0;
    for (int i = 0; i < frames * 2; ++i) {
        int v = s_out[i] < 0 ? -s_out[i] : s_out[i];
        if (v > s_peak) s_peak = v;
    }
    s_framesSeen += frames;
    if (s_framesSeen >= OUT_RATE) {
        char line[160];
        char* p = line + sprintf(line, "[AUDIO] peak %d playing", s_peak);
        for (int i = 1; i < MAX_BANKS && p < line + 140; ++i) {
            if (s_banks[i].active && s_banks[i].playing) p += sprintf(p, " %d", i);
        }
        if (s_lateWindows > 0) p += sprintf(p, " (%lu late disc windows so far, the last bank %d)", (unsigned long)s_lateWindows, s_lateBank);
        // Handed to the game's thread to print (audio_trace_flush). A printf from this
        // thread while the game's thread was inside one left stdout dead for the rest of
        // the run: sweeps 2 and 3 lost their logs that way, each time on an [AUDIO] line.
        if (s_peak > 0 && !s_traceReady) { strcpy(s_traceLine, line); s_traceReady = true; }
        s_peak = 0;
        s_framesSeen = 0;
    }
#endif

    dc_meter_mix_us += (uint32_t)(timer_us_gettime64() - mixStart);
    *received = frames * 4;
    return s_out;
}

// Read ahead for the streamed banks, without holding s_lock during the disc
// read: the game thread calls SetVol/PlaySound every frame and must not wait
// for the drive. A playing bank gets the window after its current one; an idle
// bank gets its first window, so PlaySound starts without a disc read; a bank the
// mixer is waiting on (played before its window arrived) gets the one it is at.
void Prefetch(void)
{
    for (int i = 1; i < MAX_BANKS; ++i) {
        mutex_lock(&s_lock);
        Bank& b = s_banks[i];
        bool want = false;
        uint32_t target = 0;
        bool waiting = false;
        if (b.active && b.fd != FILEHND_INVALID && b.next != NULL && b.totalFrames > 0) {
            if (b.playing && !Holds(b.winStart, b.winFrames, b.winWrap, b.pos)) {
                target = (b.pos < b.totalFrames) ? b.pos : 0;
                waiting = want = !(b.nextValid && Holds(b.nextStart, b.nextFrames, b.nextWrap, target));
            } else if (b.playing) {
                target = b.winWrap > 0 ? b.winWrap : b.winStart + b.winFrames;
                if (target >= b.totalFrames) target = 0;
                want = b.loop || target != 0;
            } else {
                want = !(b.winFrames > 0 && b.winStart == 0);
            }
            if (want && b.nextValid && b.nextStart == target) want = false;
        }
        file_t fd = b.fd;
        BYTE* buf = b.next;
        const uint32_t frameBytes = (uint32_t)(b.bytesPerSample * b.channels);
        // the first window of a spoken line is about a second, so it starts as soon as it is asked
        // for; the ones after it are the long ones. Only a line's: for music and the effects a
        // second was all the room's loading had to finish in when one began, or came round to its
        // start again - Select05, the music after the character select, broke up on a console
        // with SHARP PICTURES' reads beside it (Brian, disc 16)
        uint32_t frames = want ? b.winBytes / frameBytes : 0;
        if (want && target == 0 && b.kind == 2) {
            const uint32_t first = (uint32_t)b.sampleRate;      // a second of frames
            if (frames > first) frames = first;
        }
        // A looping sound's last window is filled up from its start: a 12 s track read in 3 s
        // windows ended on 70 ms, and the read of its start took a seek, longer than that, at
        // every loop - the hall music gone a third of a second each time round (Brian, disc 17)
        uint32_t head = 0;
        if (want && target + frames > b.totalFrames) {
            const uint32_t tail = b.totalFrames - target;
            if (b.loop && target > 0) head = frames - tail < target ? frames - tail : target;
            frames = tail;
        }
        const uint32_t offset = b.dataOffset + target * frameBytes;
        const uint32_t dataOffset = b.dataOffset;
        if (want) { b.nextValid = false; s_ioBank = i; }
        mutex_unlock(&s_lock);

        if (want) {
            ssize_t got = -1, gotHead = 0;
            if (fs_seek(fd, (off_t)offset, SEEK_SET) >= 0) got = fs_read(fd, buf, frames * frameBytes);
            if (head > 0 && got == (ssize_t)(frames * frameBytes) && fs_seek(fd, (off_t)dataOffset, SEEK_SET) >= 0) {
                gotHead = fs_read(fd, buf + got, head * frameBytes);
                if (gotHead < 0) gotHead = 0;
            }
            mutex_lock(&s_lock);
            if (got > 0 && b.active && b.next == buf) {
                b.nextStart = target;
                b.nextFrames = (uint32_t)got / frameBytes;
                b.nextWrap = (uint32_t)gotHead / frameBytes;
                b.nextValid = b.nextFrames > 0;
            } else if (got <= 0 && waiting && b.active && b.next == buf) {
                b.playing = false;      // unreadable: over, not silent for ever
                b.status = 0;
            }
            s_ioBank = 0;
            mutex_unlock(&s_lock);
        }
    }
}

// Two threads. The one that feeds the sound chip never touches the disc: on a real
// drive a read is a seek, a quarter of a second and more, and a chip left unfed for
// that long plays its buffer over again.
}  // namespace

void audio_apply_levels(void)
{
    mutex_lock(&s_lock);
    for (int i = 1; i < MAX_BANKS; ++i) if (s_banks[i].active) UpdateGain(s_banks[i]);
    mutex_unlock(&s_lock);
}

namespace {

#ifdef RE1_DC_TRACE
// The longest wait between two refills of the chip's stream buffers (each refill is STREAM_HALF_MS of
// sound; a wait longer than that plays old sound over again), and the waits over 40 ms.
volatile uint32_t s_pollGapMaxUs = 0, s_pollStalls = 0;
#endif

void* PollThread(void*)
{
    uint64_t lastPoll = 0;
    for (;;) {
        const uint64_t nowUs = timer_us_gettime64();
        if (lastPoll != 0) {
            const uint32_t gap = (uint32_t)(nowUs - lastPoll);
            if (gap / 1000 > dc_snd_wait_max_ms) dc_snd_wait_max_ms = gap / 1000;
            if (gap > STREAM_HALF_MS * 1000u) ++dc_snd_under;
#ifdef RE1_DC_TRACE
            if (gap > s_pollGapMaxUs) s_pollGapMaxUs = gap;
            if (gap > 40000) ++s_pollStalls;
#endif
        }
        lastPoll = nowUs;
        snd_stream_poll(s_stream);
        if (s_streamWet != SND_STREAM_INVALID) snd_stream_poll(s_streamWet);
        thd_sleep(10);
    }
    return NULL;
}

void FreeBank(Bank& b);

// Free the music banks whose fade-out after a destroy is over (or can never run: the mixer
// is not playing the bank). Here and not in the mixer: closing a file can wait for the disc.
void ReapFaded(void)
{
    for (int i = 1; i < MAX_BANKS; ++i) {
        mutex_lock(&s_lock);
        Bank& b = s_banks[i];
        if (b.active && (b.reap || (b.fadeThen == 2 && b.fadeStep < 0 && (s_suspended || !b.playing || b.held)))) {
            FreeBank(b);
        }
        mutex_unlock(&s_lock);
    }
}

bool LoadWav(const char* norm, uint32_t hash, Bank& nb, uint32_t* dataBytesOut);
void TraceBank(int bank, const char* norm, const Bank& nb, uint32_t dataBytes);
void StopBank(Bank& b);
char s_pendingPath[MAX_BANKS][96];      // the file of each pending voice bank

// Read the voice lines CreateSound left pending. The game had waited for each one itself:
// a seek to the voice files and the read, with the picture standing still, every time a
// line began - a third to over half a second on a console drive, mostly on a camera cut
// where the next line starts (Brian, disc 11: "buffer loading within the cut scene ... a
// bit excessive", Barry stuttering on a line). The bank is the game's at once; a line asked
// for before it is read starts when it is (GetStatus says playing meanwhile, so the scene
// waits for it as it waits for any line).
void LoadPending(void)
{
    for (int i = 1; i < MAX_BANKS; ++i) {
        char path[96];
        uint32_t hash = 0;
        mutex_lock(&s_lock);
        const bool take = s_banks[i].active && s_banks[i].pending;
        if (take) {
            memcpy(path, s_pendingPath[i], sizeof(path));
            hash = s_banks[i].nameHash;
            s_ioBank = i;               // DestroySound of this bank waits for the read
        }
        mutex_unlock(&s_lock);
        if (!take) continue;

        Bank nb;
        uint32_t dataBytes = 0;
        const bool ok = LoadWav(path, hash, nb, &dataBytes);
        mutex_lock(&s_lock);
        Bank& b = s_banks[i];
        if (ok) {
            // what the game did with the bank while it was being read
            nb.active = true;
            nb.vol = b.vol;
            nb.pan = b.pan;
            nb.loop = b.loop;
            nb.playing = b.playing;
            nb.status = b.status;
            b = nb;
            if (b.sfx != SFXHND_INVALID) s_chipBytes += dataBytes;
            else s_ramTotal += b.pcmBytes;
            UpdateGain(b);
            if (b.playing && b.sfx != SFXHND_INVALID) ChipStart(b, i);
        } else {
            b.pending = false;          // unreadable: an empty bank, freed by the game as any other
            StopBank(b);
        }
        s_ioBank = 0;
        mutex_unlock(&s_lock);
        if (ok) TraceBank(i, path, nb, dataBytes);
    }
}

void* DiscThread(void*)
{
    for (;;) {
        LoadPending();
        ReapFaded();
        Prefetch();
        thd_sleep(10);
    }
    return NULL;
}

void StopBank(Bank& b)
{
    b.playing = false;
    b.status = 0;
    b.pos = 0;
    b.frac = 0;
    b.lateMs = 0;
}

// Begin fading a music bank out over `ms`; `then` is what happens at silence (fadeThen).
// False when there is nothing to fade: not music, not playing, not heard.
bool FadeStart(Bank& b, int ms, int then)
{
    if (!b.active || !b.bgm || !b.playing || b.held || s_suspended) return false;
    if (b.sfx != SFXHND_INVALID) return false;      // a chip bank: the mixer cannot fade it
    if (b.fade <= 0 || (b.gainL | b.gainR) == 0) return false;
    if (b.fadeStep < 0 && b.fadeThen != 3) {
        if (then > b.fadeThen) b.fadeThen = (uint8_t)then;     // already on its way out
    } else {
        b.fadeStep = -FadeStepFor(ms);
        b.fadeThen = (uint8_t)then;
    }
    return true;
}

// Parked sounds. A room change destroys every sound of the old room and then creates
// the new room's, and most of those are the same files again (footsteps, the weapon,
// the door, the zombies): seventeen opens and reads a door, on a drive that takes
// seconds over them. A RAM bank that is destroyed is parked here instead of freed, and
// CreateSound takes it back by name without touching the disc. Parked bytes count
// against RAM_TOTAL_MAX together with the banks in use, and the oldest are freed
// whenever a new sound needs the room, so the heap never holds more than before.
#define PARK_MAX 40
struct Parked { uint32_t hash; uint32_t stamp; Bank bank; };
Parked s_parked[PARK_MAX];
int s_parkedCount = 0;
uint32_t s_parkedBytes = 0, s_parkStamp = 0;
uint32_t s_parkHits = 0, s_parkMisses = 0;

uint32_t NameHash(const char* path)
{
    uint32_t h = 2166136261u;
    for (; *path != '\0'; ++path) {
        unsigned char c = (unsigned char)*path;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        h = (h ^ c) * 16777619u;
    }
    return h ? h : 1;
}

void ParkFreeOldest(void)
{
    int oldest = 0;
    for (int i = 1; i < s_parkedCount; ++i) {
        if (s_parked[i].stamp < s_parked[oldest].stamp) oldest = i;
    }
    s_parkedBytes -= s_parked[oldest].bank.pcmBytes;
    free(s_parked[oldest].bank.pcm);
    if (s_parked[oldest].bank.sfx != SFXHND_INVALID) {
        ChipFree(s_parked[oldest].bank.sfx);
        s_chipBytes -= s_parked[oldest].bank.totalFrames * (uint32_t)(s_parked[oldest].bank.bytesPerSample * s_parked[oldest].bank.channels);
    }
    s_parked[oldest] = s_parked[--s_parkedCount];
}

// Free parked sounds, oldest first, until `bytes` more fit under RAM_TOTAL_MAX.
void ParkMakeRoom(uint32_t bytes)
{
    while (s_parkedCount > 0 && s_ramTotal + s_parkedBytes + bytes > RAM_TOTAL_MAX) ParkFreeOldest();
}

// Free parked chip banks, oldest first, while any are parked (sound RAM is short).
bool ParkFreeChip(void)
{
    int oldest = -1;
    for (int i = 0; i < s_parkedCount; ++i) {
        if (s_parked[i].bank.sfx != SFXHND_INVALID && (oldest < 0 || s_parked[i].stamp < s_parked[oldest].stamp)) oldest = i;
    }
    if (oldest < 0) return false;
    Parked t = s_parked[oldest];
    s_parked[oldest] = s_parked[s_parkedCount - 1];
    s_parked[s_parkedCount - 1] = t;
    s_parked[s_parkedCount - 1].stamp = 0;
    ParkFreeOldest();       // the one just moved to the end, stamp 0: the oldest now
    return true;
}

void FreeBank(Bank& b)
{
    StopBank(b);
    ChipRelease(b);
    if (b.sfx != SFXHND_INVALID) {
        if (b.nameHash != 0 && s_parkedCount == PARK_MAX) ParkFreeOldest();
        if (b.nameHash != 0 && s_parkedCount < PARK_MAX) {
            Parked& k = s_parked[s_parkedCount++];
            k.hash = b.nameHash;
            k.stamp = ++s_parkStamp;
            k.bank = b;
        } else {
            ChipFree(b.sfx);
            s_chipBytes -= b.totalFrames * (uint32_t)(b.bytesPerSample * b.channels);
        }
        memset(&b, 0, sizeof(b));
        b.fd = FILEHND_INVALID;
        b.chn = -1;
        return;
    }
    if (b.pcm != NULL) {
        s_ramTotal -= b.pcmBytes;
        if (b.nameHash != 0 && s_parkedCount == PARK_MAX) ParkFreeOldest();
        if (b.nameHash != 0 && s_parkedCount < PARK_MAX) {
            Parked& k = s_parked[s_parkedCount++];
            k.hash = b.nameHash;
            k.stamp = ++s_parkStamp;
            k.bank = b;
            s_parkedBytes += b.pcmBytes;
        } else {
            free(b.pcm);
        }
    }
    if (b.fd != FILEHND_INVALID) fs_close(b.fd);
    if (b.window != NULL && b.winBytes > WINDOW_MIN) s_winLong -= 2 * b.winBytes;     // (s_lock held)
    free(b.window);
    free(b.next);
    memset(&b, 0, sizeof(b));
    b.fd = FILEHND_INVALID;
    b.chn = -1;
}

// Find the fmt and data chunks of a PCM WAV. The file position is left anywhere.
bool ParseWav(file_t fd, Bank& b, uint32_t* dataBytes)
{
    BYTE hdr[12];
    if (fs_read(fd, hdr, 12) != 12 || memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        return false;
    }
    bool haveFmt = false;
    uint32_t offset = 12;
    for (;;) {
        BYTE ck[8];
        if (fs_seek(fd, (off_t)offset, SEEK_SET) < 0 || fs_read(fd, ck, 8) != 8) return false;
        uint32_t size = (uint32_t)ck[4] | ((uint32_t)ck[5] << 8) | ((uint32_t)ck[6] << 16) | ((uint32_t)ck[7] << 24);
        if (memcmp(ck, "fmt ", 4) == 0) {
            BYTE fmt[16];
            if (size < 16 || fs_read(fd, fmt, 16) != 16) return false;
            int tag = fmt[0] | (fmt[1] << 8);
            b.channels = fmt[2] | (fmt[3] << 8);
            b.sampleRate = (int)((uint32_t)fmt[4] | ((uint32_t)fmt[5] << 8) | ((uint32_t)fmt[6] << 16) | ((uint32_t)fmt[7] << 24));
            b.bytesPerSample = (fmt[14] | (fmt[15] << 8)) / 8;
            if (tag != 1 || b.channels < 1 || b.channels > 2 || b.sampleRate <= 0 ||
                (b.bytesPerSample != 1 && b.bytesPerSample != 2)) {
                return false;
            }
            haveFmt = true;
        } else if (memcmp(ck, "data", 4) == 0) {
            if (!haveFmt) return false;
            b.dataOffset = offset + 8;
            *dataBytes = size;
            return true;
        }
        offset += 8 + size + (size & 1);
    }
}

}  // namespace

// The sound thread's trace line, printed from the game's thread (main.cpp, once a pass).
void audio_trace_flush(void)
{
#ifdef RE1_DC_TRACE
    // About once a second: the chip channels in use (bank@channel:position), the position
    // read back from the chip - it moves while the sound is really playing.
    static uint32_t s_chipTraceMs = 0;
    const uint32_t now = (uint32_t)timer_ms_gettime64();
    if (now - s_chipTraceMs >= 1000) {
        s_chipTraceMs = now;
        char line[200];
        char* p = line + sprintf(line, "[CHIP]");
        int n = 0;
        for (int c = 0; c < 64 && p < line + 170; c++) {
            if (s_chipOwner[c] == 0) continue;
            p += sprintf(p, " %d@%d:%u", s_chipOwner[c], c, (unsigned)snd_get_pos((unsigned)c));
            n++;
        }
        if (n > 0) printf("%s\n", line);
        if (s_pollGapMaxUs > 30000)
            printf("[POLL] longest refill wait %lu ms, %lu over 40 ms so far\n",
                   (unsigned long)(s_pollGapMaxUs / 1000), (unsigned long)s_pollStalls);
        s_pollGapMaxUs = 0;
        static uint32_t s_busTraceMs = 0;
        if (now - s_busTraceMs >= 10000) {
            s_busTraceMs = now;
            printf("[BUS] %u refills, %u over 100 ms, longest %u ms; %lu KB copied to sound RAM, longest copy %lu ms; %lu stored sounds thrown out, %lu found no room; careful %d\n",
                   kos_stream_dma_count, kos_stream_dma_slow, kos_stream_dma_max_ms,
                   (unsigned long)(dc_snd_up_bytes / 1024), (unsigned long)dc_snd_up_max_ms,
                   (unsigned long)dc_snd_evicted, (unsigned long)dc_snd_no_room, (int)dc_snd_careful);
        }
    }
    while (s_gapRead != s_gapWrite) {
        const Gap g = s_gaps[s_gapRead % 32];
        s_gapRead++;
        printf("[GAP] bank %d silent %lu ms from %lu ms\n", g.bank, (unsigned long)g.ms, (unsigned long)g.atMs);
    }
#endif
    if (!s_traceReady) return;
    printf("%s\n", s_traceLine);
    s_traceReady = false;
}

// ---------------------------------------------------------------------------
// DirectSound
// ---------------------------------------------------------------------------

DirectSound::DirectSound(HWND hwnd)
{
    (void)hwnd;
    memset(this, 0, sizeof(*this));
    // The shared wrappers gate on the DWORD at +0x10 (see SoundApi.cpp); the
    // named field at +0x14 is the original's own initialised flag.
    *(int*)((BYTE*)this + 0x10) = 1;
    m_bInitialized = 1;
}

void DirectSound::compact(void) {}

int DirectSound::GetStatus(int bank)
{
    if (bank <= 0 || bank >= MAX_BANKS) return 0;
    Bank& b = s_banks[bank];
    if (b.sfx != SFXHND_INVALID && b.status == 1 && !b.loop &&
        (int32_t)((uint32_t)timer_ms_gettime64() - b.endMs) >= 0) {
        mutex_lock(&s_lock);
        if (b.chn >= 0) for (int k = 0; k < (IsStereo(b) ? 2 : 1); k++) s_chipOwner[b.chn + k] = 0;
        b.chn = -1;
        b.status = 0;
        b.playing = false;
        mutex_unlock(&s_lock);
    }
    return b.status;
}

void DirectSound::Release(void)
{
    s_suspended = 1;
    mutex_lock(&s_lock);
    for (int i = 1; i < MAX_BANKS; ++i) {
        if (s_banks[i].sfx != SFXHND_INVALID && s_banks[i].chn >= 0) {
            ChipRelease(s_banks[i]);
            StopBank(s_banks[i]);
        }
    }
    mutex_unlock(&s_lock);
}
void DirectSound::Reload(void)  { s_suspended = 0; }

void DirectSound::DestroySound(int bank)
{
    if (bank <= 0 || bank >= MAX_BANKS) return;
    for (;;) {
        mutex_lock(&s_lock);
        if (s_ioBank != bank) break;
        mutex_unlock(&s_lock);
        thd_sleep(2);       // the sound thread is reading this very bank: let it finish
    }
    if (FadeStart(s_banks[bank], 600, 2)) s_banks[bank].status = 0;     // freed by ReapFaded
    else FreeBank(s_banks[bank]);
    mutex_unlock(&s_lock);
}

int DirectSound::NewDirectSoundBuffer(DWORD*) { return 1; }

void DirectSound::StopSound(int bank)
{
    if (bank <= 0 || bank >= MAX_BANKS) return;
    mutex_lock(&s_lock);
    Bank& b = s_banks[bank];
    if (b.active && b.fadeThen == 2 && b.fadeStep < 0) {
        // being freed
    } else if (FadeStart(b, 500, 1)) {
        b.status = 0;
    } else {
        StopBank(b);
        ChipRelease(b);
        if (b.active) { FadeReset(b); UpdateGain(b); }
    }
    mutex_unlock(&s_lock);
}

void DirectSound::PlaySound(int bank, unsigned int slot)
{
    if (bank <= 0 || bank >= MAX_BANKS) return;
    mutex_lock(&s_lock);
    Bank& b = s_banks[bank];
    if (b.active && !b.reap && !(b.fadeThen == 2 && b.fadeStep < 0)) {
        FadeReset(b);
        UpdateGain(b);
        b.pos = 0;
        b.frac = 0;
        b.loop = (slot != 0);
        b.playing = true;
        b.status = 1;
        if (b.sfx != SFXHND_INVALID) ChipStart(b, bank);
    }
    mutex_unlock(&s_lock);
}

void DirectSound::SetVol(int bank, int vol)
{
    if (bank <= 0 || bank >= MAX_BANKS) return;
    if (vol > -1) vol = -1;
    if (vol < -9999) vol = -9999;
    mutex_lock(&s_lock);
    Bank& b = s_banks[bank];
    const int was = b.vol;
    b.vol = vol;
    if (b.bgm && vol <= -9000 && was > -4000 && FadeStart(b, 400, 0)) {
        b.softMute = true;              // silence asked of music that can be heard: fade to it
    } else if (b.fadeStep < 0 && (b.fadeThen == 1 || b.fadeThen == 2)) {
        // on its way out: the new level is only stored (FadeDone applies it after a stop)
    } else {
        if (b.softMute && vol > -9000) {            // brought back up
            b.softMute = false;
            if (b.fadeThen == 0) b.fadeStep = FadeStepFor(100);
        }
        if (!(b.softMute && b.fadeStep < 0)) UpdateGain(b);
    }
    mutex_unlock(&s_lock);
}

// The game side (SoundSystem.cpp, DoorSystem.cpp).
void dc_audio_mark_music(int bank)
{
    if (bank <= 0 || bank >= MAX_BANKS) return;
    mutex_lock(&s_lock);
    if (s_banks[bank].active) s_banks[bank].bgm = true;
    mutex_unlock(&s_lock);
}

// For dc_storm.cpp: music can be heard - a music file playing, not paused, not on its way to
// silence. The storm is heard best where there is none.
int dc_audio_music_audible(void)
{
    int on = 0;
    mutex_lock(&s_lock);
    for (int i = 1; i < MAX_BANKS && !on; i++) {
        const Bank& b = s_banks[i];
        on = b.active && b.kind == 1 && b.playing && !b.held && !b.reap && b.fade > 0 && b.fadeStep >= 0 && b.vol > -4000;
    }
    mutex_unlock(&s_lock);
    return on;
}

// Fade a music channel to silence and leave it playing: the track is about to be replaced.
void dc_audio_fade_out(int bank, int ms)
{
    if (bank <= 0 || bank >= MAX_BANKS) return;
    mutex_lock(&s_lock);
    FadeStart(s_banks[bank], ms, 0);
    mutex_unlock(&s_lock);
}

// Pause a music channel where it is (on = 1) or let it go on from there (0). The PC game
// stops the channel and plays it again, which starts the track over.
void dc_audio_hold(int bank, int on)
{
    if (bank <= 0 || bank >= MAX_BANKS) return;
    mutex_lock(&s_lock);
    Bank& b = s_banks[bank];
    if (b.active && b.playing && b.sfx == SFXHND_INVALID) {
        if (on) {
            if (!b.held && !(b.fadeStep < 0)) {
                if (s_suspended || b.fade <= 0 || (b.gainL | b.gainR) == 0) b.held = true;
                else { b.fadeStep = -FadeStepFor(120); b.fadeThen = 3; }
            }
        } else if (b.held || (b.fadeStep < 0 && b.fadeThen == 3)) {
            const bool silent = b.fade <= 0 && !b.held;      // faded out for another reason: stays so
            b.held = false;
            b.fadeThen = 0;
            b.fadeStep = silent ? 0 : FadeStepFor(200);
        }
    }
    mutex_unlock(&s_lock);
}

void DirectSound::SetPan(int bank, int pan)
{
    if (bank <= 0 || bank >= MAX_BANKS) return;
    if (pan > 10000) pan = 10000;
    if (pan < -10000) pan = -10000;
    mutex_lock(&s_lock);
    s_banks[bank].pan = pan;
    UpdateGain(s_banks[bank]);
    mutex_unlock(&s_lock);
}

int DirectSound::GetVol(int bank)
{
    if (bank <= 0 || bank >= MAX_BANKS) return 0;
    return s_banks[bank].vol;
}

void dc_load_breath(void);      // platform.cpp

// Files played under the game's level. Bgm_05, the stinger when Barry shoots the zombie that
// followed Jill into the dining room (room music group 0, also group 24), is the loudest music
// file on the disc: RMS 7424 and clipped, against 2304 for the room's own music and ~4860 for
// the other stingers (Brian, disc 11: "a little loud"). -4 dB puts it with the other stingers.
struct Trim { const char* name; int mb; };
const Trim kTrims[] = {
    { "bgm_05.wav", -400 },
};

// The menus' own sounds are not in the room: no echo on them (dc_reverb.cpp).
const char* const kDry[] = {
    "cursor.wav", "cancel.wav", "decide.wav", "mapled.wav",
    "select01.wav", "select02.wav", "select03.wav", "select04.wav", "select05.wav", "select06.wav",
};

namespace {

// Open a WAV and make it ready to play: on the chip, whole in RAM, or open for streaming.
// Fills nb (not yet in a slot; InstallBank puts it in one). False if it cannot be used.
bool LoadWav(const char* norm, uint32_t hash, Bank& nb, uint32_t* dataBytesOut)
{
    file_t fd = fs_open(norm, O_RDONLY);
    if (fd == FILEHND_INVALID) {
        printf("[AUDIO] no file: %s\n", norm);
        return false;
    }

    memset(&nb, 0, sizeof(nb));
    nb.fd = FILEHND_INVALID;
    nb.chn = -1;
    nb.nameHash = hash;
    {   // /voice/ holds the dialogue; the music files are sound/Bgm_xx.wav
        const char* base = strrchr(norm, '/');
        base = base ? base + 1 : norm;
        if (strstr(norm, "/voice/") != NULL) nb.kind = 2;
        else if ((base[0] == 'B' || base[0] == 'b') && (base[1] == 'G' || base[1] == 'g') &&
                 (base[2] == 'M' || base[2] == 'm')) nb.kind = 1;
        for (const Trim& t : kTrims)
            if (strcasecmp(base, t.name) == 0) nb.trim = t.mb;
        for (const char* d : kDry)
            if (strcasecmp(base, d) == 0) nb.dry = true;
    }
    uint32_t dataBytes = 0;
    if (!ParseWav(fd, nb, &dataBytes)) {
        printf("[AUDIO] not a PCM WAV: %s\n", norm);
        fs_close(fd);
        return false;
    }
    const uint32_t frameBytes = (uint32_t)(nb.bytesPerSample * nb.channels);
    nb.totalFrames = dataBytes / frameBytes;
    nb.step = (uint32_t)(((uint64_t)nb.sampleRate << 16) / OUT_RATE);
    nb.pan = 400;      // same default as the other backends
    FadeReset(nb);
    UpdateGain(nb);

    // A short sound that is not music goes to the chip: read, made signed (8-bit WAVs
    // are unsigned) and split into left and right halves (stereo), each padded to 32
    // bytes, and copied into sound RAM. Nothing stays in main RAM, and while it is made only the
    // sound itself is (a mono one is read straight into place): a 130 KB storm sound once took
    // four times that for a moment, at any time in a room.
    if (nb.kind != 1 && nb.totalFrames > 0 && nb.totalFrames <= CHIP_FRAMES_MAX && s_chipPool != 0) {
        const uint32_t chanBytes = nb.totalFrames * (uint32_t)nb.bytesPerSample;
        // one sample more than the sound: the guard sample a loop ends at (see ChipPlay)
        const uint32_t padded = (chanBytes + (uint32_t)nb.bytesPerSample + 31) & ~31u;
        const bool mono = nb.channels == 1;
        BYTE* planar = (BYTE*)memalign(32, padded * (uint32_t)nb.channels);   // copied to sound RAM 32 bytes at a time
        BYTE* raw = mono ? planar : (BYTE*)malloc(dataBytes);
        const uint32_t readBytes = mono ? chanBytes : dataBytes;
        if (raw != NULL && planar != NULL && fs_seek(fd, (off_t)nb.dataOffset, SEEK_SET) >= 0 &&
            fs_read(fd, raw, readBytes) == (ssize_t)readBytes) {
            if (mono) memset(planar + chanBytes, 0, padded - chanBytes);
            else memset(planar, 0, padded * (uint32_t)nb.channels);
            for (int c = 0; c < nb.channels; c++) {
                BYTE* out = planar + padded * (uint32_t)c;
                if (mono) {
                    if (nb.bytesPerSample == 1) for (uint32_t f = 0; f < nb.totalFrames; f++) out[f] ^= 0x80;
                } else {
                    for (uint32_t f = 0; f < nb.totalFrames; f++) {
                        const BYTE* in = raw + (f * (uint32_t)nb.channels + (uint32_t)c) * (uint32_t)nb.bytesPerSample;
                        if (nb.bytesPerSample == 1) out[f] = (BYTE)(in[0] ^ 0x80);
                        else { out[f * 2] = in[0]; out[f * 2 + 1] = in[1]; }
                    }
                }
                // the chip plays it at its own rate the same way: the same lift (see StreamCallback),
                // on 16-bit sounds below 44.1 kHz, scaled down as a whole if it would clip. Two passes
                // in place: the peak, then each sample from the originals kept a step behind.
                // Not ULTRA's storm: made for the chip at its own low rates, where the lift lands on the top
                // of a narrow band (a grit on the old wind gusts, now gone).
                if (dc_audio_clear && nb.bytesPerSample == 2 && nb.sampleRate < 44100 && nb.totalFrames > 2 &&
                    strstr(norm, "/atmos/") == NULL) {
                    int16_t* smp = (int16_t*)out;
                    const uint32_t n = nb.totalFrames;
                    int32_t x1 = smp[0], x2 = smp[0], peak = 1;
                    for (uint32_t f = 0; f < n; f++) {
                        const int32_t x = smp[f];
                        int32_t y = (1352 * x1 - 164 * (x2 + x)) >> 10;
                        if (y < 0) y = -y;
                        if (f > 0 && y > peak) peak = y;
                        x2 = x1; x1 = x;
                    }
                    int32_t last = (1352 * x1 - 164 * x2) >> 10;
                    if ((last < 0 ? -last : last) > peak) peak = last < 0 ? -last : last;
                    const int32_t k = peak > 32767 ? (int32_t)((32767ll << 12) / peak) : 4096;
                    x1 = smp[0]; x2 = smp[0];
                    for (uint32_t f = 0; f < n; f++) {
                        const int32_t x = smp[f];
                        if (f > 0) smp[f - 1] = (int16_t)((((1352 * x1 - 164 * (x2 + x)) >> 10) * k) >> 12);
                        x2 = x1; x1 = x;
                    }
                    smp[n - 1] = (int16_t)((((1352 * x1 - 164 * x2) >> 10) * k) >> 12);
                }
                // the guard sample: a copy of the first, after the last
                memcpy(out + chanBytes, out, (size_t)nb.bytesPerSample);
            }
            // Sound RAM full: the oldest parked sounds are freed until it fits. KOS reports each
            // failed try on the serial line past stdout's lock, racing the game's own lines,
            // and one lost race switches the serial line off for good (scif_write's timeout):
            // sweeps ultB and ultD went silent mid-run on a burst of them. Hushed meanwhile.
            const int level = dbglog_level;
            int freed = 0;
            dbglog_set_level(DBG_CRITICAL);
            for (;;) {
                mutex_lock(&s_lock);
                nb.sfx = ChipNew(padded, nb.totalFrames, nb.sampleRate, nb.bytesPerSample, nb.channels);
                const bool more = nb.sfx == SFXHND_INVALID && ParkFreeChip();
                mutex_unlock(&s_lock);
                if (!more) break;
                freed++;
            }
            dbglog_set_level(level);
            dc_snd_evicted += (uint32_t)freed;
            if (nb.sfx == SFXHND_INVALID) dc_snd_no_room++;
            // the copy itself without s_lock: the sound thread goes on mixing (CHIP_UPLOAD_CHUNK)
            if (nb.sfx != SFXHND_INVALID) {
                ChipUpload(nb.sfx->locl, planar, padded);
                if (!mono) ChipUpload(nb.sfx->locr, planar + padded, padded);
            }
#ifdef RE1_DC_TRACE
            if (freed > 0 || nb.sfx == SFXHND_INVALID)
                printf("[AUDIO] sound RAM full: %d parked sounds freed, %s\n", freed, nb.sfx != SFXHND_INVALID ? "it fits" : "still no room");
#endif
        }
        if (!mono) free(raw);
        free(planar);
        if (nb.sfx != SFXHND_INVALID) {
            fs_close(fd);
            UpdateGain(nb);
            *dataBytesOut = dataBytes;
            return true;
        }
    }
    // ULTRA's storm (dc_storm.cpp) is only ever on the chip: with sound RAM full even of parked
    // sounds that one is skipped, never kept in main RAM (sweep ultE: two thunders parked there
    // held 240 KB of the heap through stage 4) nor streamed against the music.
    if (strstr(norm, "/atmos/") != NULL) {
        fs_close(fd);
        return false;
    }

    if (dataBytes <= RAM_BANK_MAX && s_ramTotal + dataBytes <= RAM_TOTAL_MAX) {
        mutex_lock(&s_lock);
        ParkMakeRoom(dataBytes);
        mutex_unlock(&s_lock);
        nb.pcm = (BYTE*)malloc(dataBytes);
        if (nb.pcm != NULL) {
            fs_seek(fd, (off_t)nb.dataOffset, SEEK_SET);
            if (fs_read(fd, nb.pcm, dataBytes) != (ssize_t)dataBytes) {
                free(nb.pcm);
                nb.pcm = NULL;
            } else {
                nb.pcmBytes = dataBytes;
            }
        }
    }
    if (nb.pcm != NULL) {
        fs_close(fd);
    } else {
        const uint32_t frameBytes = (uint32_t)(nb.bytesPerSample * nb.channels);
        // Up to eight streamed banks can be open at once, so the long windows share WINDOW_BUDGET;
        // past it a bank gets the short ones it always had. Music had only those, 32 KB = 1.5 s of
        // its 8-bit mono: too little on a console drive once SHARP PICTURES read more beside it
        // (Brian, disc 16: "distorted" music after the character select, with it on only).
        uint32_t wb = (uint32_t)nb.sampleRate * frameBytes * WINDOW_SECONDS;
        if (wb < WINDOW_MIN) wb = WINDOW_MIN;
        if (wb > WINDOW_MAX) wb = WINDOW_MAX;
        mutex_lock(&s_lock);
        // Past the budget a bank takes what is left of it, not straight down to WINDOW_MIN: Se_46
        // (stereo, 1158 KB) found 380 KB left of the 384 it wanted and got 32 KB = 371 ms windows,
        // silent 180-370 ms eight times in 12 s through a room load on the slow drive (sweep ab20).
        if (wb > WINDOW_MIN && s_winLong + 2 * wb > WINDOW_BUDGET) {
            const uint32_t left = s_winLong < WINDOW_BUDGET ? (WINDOW_BUDGET - s_winLong) / 2 : 0;
            wb = left > WINDOW_MIN ? left : WINDOW_MIN;
        }
        wb -= wb % (frameBytes * 16);                    // whole frames, and a round number of them
        if (wb > WINDOW_MIN) s_winLong += 2 * wb;
        mutex_unlock(&s_lock);
        nb.winBytes = wb;
        nb.window = (BYTE*)malloc(wb);
        nb.next = (BYTE*)malloc(wb);
        if (nb.window == NULL || nb.next == NULL) {
            mutex_lock(&s_lock);
            if (wb > WINDOW_MIN) s_winLong -= 2 * wb;
            mutex_unlock(&s_lock);
            free(nb.window); free(nb.next); fs_close(fd); return false;
        }
        nb.fd = fd;
    }
    *dataBytesOut = dataBytes;
    return true;
}

// Free what LoadWav took for a bank that found no slot.
void DiscardBank(Bank& nb)
{
    if (nb.sfx != SFXHND_INVALID) { ChipFree(nb.sfx); return; }
    if (nb.window != NULL && nb.winBytes > WINDOW_MIN) {
        mutex_lock(&s_lock);
        s_winLong -= 2 * nb.winBytes;
        mutex_unlock(&s_lock);
    }
    free(nb.pcm);
    free(nb.window);
    free(nb.next);
    if (nb.fd != FILEHND_INVALID) fs_close(nb.fd);
}

// Put a loaded bank in a free slot. 0 when there is none (its memory is given back).
int InstallBank(Bank& nb, uint32_t dataBytes)
{
    mutex_lock(&s_lock);
    int bank = 0;
    for (int i = 1; i < MAX_BANKS; ++i) {
        if (!s_banks[i].active) { bank = i; break; }
    }
    if (bank != 0) {
        nb.active = true;
        s_banks[bank] = nb;
        if (nb.sfx != SFXHND_INVALID) s_chipBytes += dataBytes;
        else s_ramTotal += nb.pcmBytes;
    }
    mutex_unlock(&s_lock);
    if (bank == 0) DiscardBank(nb);
    return bank;
}

// What a bank was loaded as (trace).
void TraceBank(int bank, const char* norm, const Bank& nb, uint32_t dataBytes)
{
#ifdef RE1_DC_TRACE
    if (nb.sfx != SFXHND_INVALID) {
        printf("[AUDIO] bank %d %s: %lu KB on the sound chip (%lu KB there, %lu KB of sound RAM free)\n", bank, norm,
               (unsigned long)(dataBytes / 1024), (unsigned long)(s_chipBytes / 1024),
               (unsigned long)(snd_mem_available() / 1024));
        return;
    }
    printf("[AUDIO] bank %d %s: %lu KB %s (RAM banks total %lu KB, window %lu KB = %lu ms, long windows %lu KB)%s\n", bank, norm,
           (unsigned long)(dataBytes / 1024), nb.pcm ? "in RAM" : "streamed",
           (unsigned long)(s_ramTotal / 1024), (unsigned long)(nb.winBytes / 1024),
           (unsigned long)(nb.winBytes ? (uint64_t)nb.winBytes * 1000 / ((uint32_t)nb.sampleRate * (uint32_t)(nb.bytesPerSample * nb.channels)) : 0),
           (unsigned long)(s_winLong / 1024), nb.trim != 0 ? " (played under the game's level: kTrims)" : "");
#else
    (void)bank; (void)norm; (void)nb; (void)dataBytes;
#endif
}

}  // namespace

int DirectSound::CreateSound(const char* wavName)
{
    if (wavName == NULL) return 0;
    dc_load_breath();

    // Callers build the path with the compile-time root; remap it to the
    // configured one, as the other backends do.
    char resolved[260], norm[260];
    const char* actualPath = ResolveAssetRoot(wavName, resolved, sizeof(resolved));
    plat_normalize_path(actualPath, norm, sizeof(norm));

    const uint32_t hash = NameHash(norm);
    Bank nb;

    // parked by the room just left: take it back, no disc
    mutex_lock(&s_lock);
    int found = -1, slot = 0;
    for (int i = 0; i < s_parkedCount; ++i) {
        if (s_parked[i].hash == hash) { found = i; break; }
    }
    if (found >= 0) {
        for (int i = 1; i < MAX_BANKS; ++i) {
            if (!s_banks[i].active) { slot = i; break; }
        }
    }
    if (found >= 0 && slot != 0) {
        nb = s_parked[found].bank;
        s_parkedBytes -= nb.pcmBytes;
        s_parked[found] = s_parked[--s_parkedCount];
        nb.active = true;
        nb.playing = false;
        nb.loop = false;
        nb.status = 0;
        nb.pos = 0;
        nb.frac = 0;
        nb.vol = 0;
        nb.pan = 400;
        nb.bgm = false;
        nb.reap = false;
        nb.chn = -1;
        FadeReset(nb);
        UpdateGain(nb);
        s_banks[slot] = nb;
        s_ramTotal += nb.pcmBytes;
        s_parkHits++;
    }
    mutex_unlock(&s_lock);
    if (found >= 0 && slot != 0) {
#ifdef RE1_DC_TRACE
        printf("[AUDIO] bank %d %s: taken back from the parked list (%lu taken, %lu read so far)\n", slot, norm,
               (unsigned long)s_parkHits, (unsigned long)s_parkMisses);
#endif
        return slot;
    }
    s_parkMisses++;

    // A line of dialogue, or one of ULTRA's sounds of the house (dc_storm.cpp, Sound/atmos/): the bank
    // now, the file read by the sound thread (LoadPending), so no frame waits on the drive for it.
    const bool atmosSound = strstr(norm, "/atmos/") != NULL;
    if ((atmosSound || strstr(norm, "/voice/") != NULL) && strlen(norm) < sizeof(s_pendingPath[0])) {
        mutex_lock(&s_lock);
        int bank = 0;
        for (int i = 1; i < MAX_BANKS; ++i) {
            if (!s_banks[i].active) { bank = i; break; }
        }
        if (bank != 0) {
            Bank& b = s_banks[bank];
            memset(&b, 0, sizeof(b));
            b.fd = FILEHND_INVALID;
            b.chn = -1;
            b.active = true;
            b.pending = true;
            b.kind = atmosSound ? 0 : 2;
            b.nameHash = hash;
            b.pan = 400;
            FadeReset(b);
            UpdateGain(b);
            strcpy(s_pendingPath[bank], norm);
        }
        mutex_unlock(&s_lock);
        return bank;
    }

    uint32_t dataBytes = 0;
    if (!LoadWav(norm, hash, nb, &dataBytes)) return 0;
    const int bank = InstallBank(nb, dataBytes);
    if (bank != 0) TraceBank(bank, norm, s_banks[bank], dataBytes);
    return bank;
}

void DirectSound::ErrorRoutine(int) {}

// ---------------------------------------------------------------------------
// Engine lifecycle
// ---------------------------------------------------------------------------

void InitializeSoundSystem(void)
{
    DirectSound* mgr = new DirectSound(NULL);
    g_pDirectSound = mgr;
    g_SoundManager = (void*)mgr;

    for (int i = 0; i < MAX_BANKS; ++i) { s_banks[i].fd = FILEHND_INVALID; s_banks[i].chn = -1; }

    snd_stream_init();
    // the channels the music stream will take: the two lowest free (snd_sfx_chn_alloc's order)
    const int dry0 = snd_sfx_chn_alloc();
    if (dry0 >= 0) snd_sfx_chn_free(dry0);
    s_dryCh = dry0 >= 0 ? dry0 : 0;
    s_stream = snd_stream_alloc(StreamCallback, STREAM_BUFFER);
    if (s_stream == SND_STREAM_INVALID) {
        printf("[AUDIO] no sound stream\n");
        return;
    }
    const int wet0 = snd_sfx_chn_alloc();       // and the second stream's
    if (wet0 >= 0) snd_sfx_chn_free(wet0);
    s_streamWet = snd_stream_alloc(StreamCallback, STREAM_BUFFER);
    snd_stream_volume(s_stream, 255);
    snd_stream_start(s_stream, OUT_RATE, 1);
    if (s_streamWet != SND_STREAM_INVALID) {
        snd_stream_volume(s_streamWet, 255);
        snd_stream_start(s_streamWet, OUT_RATE, 1);
    }
    // channels for the chip banks, after the streams have taken their own
    for (int i = 0; i < CHIP_CHANNELS; ++i) {
        const int c = snd_sfx_chn_alloc();
        if (c < 0 || c > 63) break;
        s_chipPool |= (uint64_t)1 << c;
    }

    dc_reverb_init(dry0, dry0 + 1, s_streamWet != SND_STREAM_INVALID ? wet0 : -1);

    kthread_attr_t attr = {};
    attr.prio = PRIO_DEFAULT - 1;   // ahead of the game thread
    attr.label = "sound";
    thd_create_ex(&attr, PollThread, NULL);
    kthread_attr_t disc = {};
    disc.prio = PRIO_DEFAULT;
    disc.label = "sound disc";
    thd_create_ex(&disc, DiscThread, NULL);
    printf("[AUDIO] stream open: %d Hz stereo; %d channels for sounds on the chip\n", OUT_RATE,
           __builtin_popcountll(s_chipPool));
}

void CleanupSoundManagerResources(void) {}

// ---------------------------------------------------------------------------
// Movie sound (video.cpp). PCM is s16 at OUT_RATE, mono or stereo. Frames that
// do not fit in the ring are dropped.
// ---------------------------------------------------------------------------

void plat_audio_movie_write(const int16_t* pcm, int frames, int channels)
{
    mutex_lock(&s_lock);
    for (int f = 0; f < frames; ++f) {
        if (s_movieWrite - s_movieRead >= MOVIE_FIFO_FRAMES) { s_movieDropped += (uint32_t)(frames - f); break; }
        int16_t* m = s_movie + (s_movieWrite % MOVIE_FIFO_FRAMES) * 2;
        m[0] = pcm[f * channels];
        m[1] = pcm[f * channels + (channels > 1 ? 1 : 0)];
        s_movieWrite++;
    }
    if (s_movieWrite - s_movieRead > s_movieHigh) s_movieHigh = s_movieWrite - s_movieRead;
    mutex_unlock(&s_lock);
}

void plat_audio_movie_reset(void)
{
    if (s_movieHigh != 0) {
        printf("[AUDIO] movie sound: ring held at most %lu of %u frames, %lu frames did not fit and were lost\n",
               (unsigned long)s_movieHigh, (unsigned)MOVIE_FIFO_FRAMES, (unsigned long)s_movieDropped);
        s_movieDropped = 0;
        s_movieHigh = 0;
    }
    mutex_lock(&s_lock);
    s_movieRead = s_movieWrite = 0;
    s_movieHold = false;
    s_movieMark = false;
    s_movieHeardMs = 0;
    mutex_unlock(&s_lock);
}

void plat_audio_movie_hold(int on)
{
    mutex_lock(&s_lock);
    if (s_movieHold && on == 0) {       // let go: note when the first of it is heard
        s_movieMark = true;
        s_movieHeardMs = 0;
    }
    s_movieHold = on != 0;
    mutex_unlock(&s_lock);
}

// When the movie's sound let go last will be heard (timer ms), 0 while it is not known yet (no
// sound mixed since: a silent movie never gets one).
uint32_t plat_audio_movie_heard_ms(void)
{
    return s_movieHeardMs;
}

void plat_audio_movie_fade_in(int ms)
{
    mutex_lock(&s_lock);
    s_movieFade = 0;
    s_movieFadeLen = (uint32_t)(ms > 0 ? ms : 0) * OUT_RATE / 1000;
    mutex_unlock(&s_lock);
}
