// video.cpp - Dreamcast movie player (the plat_video_* backend).
//
// The disc carries the movies as .GDV under their original .avi names
// (dc/make_movies.py): MPEG-1 pictures, decoded here with pl_mpeg, each
// followed by the raw PCM that plays during it. One sequential read off the
// disc, no audio decoding.
//
// src/video/VideoPlayback.cpp owns the state machine (skip masks, the
// prologue's cut); this file opens, decodes, shows and times the pictures.
// Timing is the wall clock from the moment playback starts. Each picture goes
// into one 512x256 RGB565 texture and is drawn as a full-screen quad in a PVR
// scene of its own - the game is not drawing while a movie is up.
//
// Not done: the overlay callback (PS1 credits and subtitles drawn over the
// movie) is accepted and never called.
#include <kos.h>
#include <dc/pvr.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform.h"
#include "third_party/pl_mpeg.h"
#include "dc_settings.h"

void plat_audio_movie_write(const int16_t* pcm, int frames, int channels);
void plat_audio_movie_reset(void);
void plat_audio_movie_fade_in(int ms);     // audio.cpp: the movie sound rises from silence
void plat_audio_movie_hold(int on);        // audio.cpp: the movie sound waits (still taken in) while on
uint32_t plat_audio_movie_heard_ms(void);  // audio.cpp: when the sound let go will be heard, 0 = not known yet
static char s_moviePath[128];   // the movie playing, for its subtitles
uint32_t plat_script_cont_buttons(void);   // input.cpp: a test script's presses as CONT_* buttons
void plat_input_poll(void);                // input.cpp: the pads and the test script, once a frame
// The sound mixer's lead: what it mixes now is heard up to this much later (its buffer on the chip).
#define SOUND_LEAD_MS 372

#define MOVIE_W   320
#define MOVIE_H   240
#define TEX_W     512
#define TEX_H     256
#define PCM_MAX   (16 * 1024)   // bytes of sound for one picture

// Test only: extra milliseconds burned on every picture decoded, to see how the
// player behaves on a decoder too slow for the movie (input script, SLOWMOVIE).
int dc_sim_slow_movie_ms = 0;
extern "C" unsigned dc_sim_seeks;     // kos_fs_iso9660.c: seeks the slow-drive test has counted

namespace {

struct Movie {
    file_t        fd = FILEHND_INVALID;
    plm_buffer_t* buffer = NULL;
    plm_video_t*  decoder = NULL;
    uint32_t      fps1000 = 0;
    uint32_t      pictures = 0;      // in the file
    uint32_t      channels = 2;
    uint32_t      nextRecord = 0;    // next picture record to read from the file
    uint32_t      shown = 0;         // pictures decoded so far
    uint32_t      endPicture = 0;    // the segment being played stops here
    uint32_t      startPicture = 0;  // the picture shown at startMs
    DWORD         startMs = 0;
    bool          active = false;    // a segment is playing
    bool          endEvent = false;
    bool          havePicture = false;
    // how the decoder keeps up (printed when the movie closes)
    uint32_t      decodeUs = 0, decoded = 0;   // pl_mpeg, per picture
    uint32_t      showUs = 0, showed = 0;      // colour conversion + texture upload
    uint32_t      doubles = 0;                 // pictures that came out more than one picture late
    uint32_t      dropped = 0;                 // pictures passed over to get back in step
    uint32_t      ticks = 0, tickGapMax = 0, lastTick = 0, upLate = 0, idleUs = 0;   // trace
    bool          clockStarted = false;        // startMs is set once the first record is in (see the tick)
    DWORD         soundOut = 0;                // when the segment's sound was let go (| 1; 0 = still held)
    DWORD         leadInUntil = 0;             // the boot logo: black and silent until then (see the tick)
};

Movie s_movie;
// the decoder thread (see Worker)
kthread_t* s_worker = NULL;
volatile bool s_workerStop = false;
volatile bool s_ready = false;         // a decoded picture waits in s_pixels (the tick takes it)
volatile uint32_t s_due = 0;           // the picture due now, from the tick
volatile bool s_clockRunning = false;  // the pictures' clock has started (Pump reads further ahead)
volatile uint32_t s_readyPic = 0;      // which picture s_pixels holds
plm_frame_t* volatile s_held = NULL;   // decoded, not yet in s_pixels (the decoder's frame)
uint32_t s_heldPic = 0;
volatile bool s_decoding = false;      // the decoder thread is inside DecodeNext
void WorkerStop(void);
pvr_ptr_t s_texture = NULL;
uint16_t* s_pixels = NULL;           // TEX_W x TEX_H, 32-byte aligned
uint8_t*  s_record = NULL;           // one picture's MPEG-1 bytes
uint32_t  s_recordCap = 0;
int16_t   s_pcm[PCM_MAX / 2];

// The movie file is read in whole 32 KB pieces, one after another, and the records
// are taken out of memory. Asking the file system for a record's 8-byte sizes, then
// its picture, then its sound made it fetch the same disc sector again whenever a
// piece ended inside one, and to a drive that is a step backwards: a seek of a tenth
// of a second or more. In the slow-drive test that alone cost 16 pictures a movie.
#define IO_BYTES (32 * 1024)
uint8_t* s_io = NULL;
uint32_t s_ioPos = 0, s_ioLen = 0;

void IoReset(void) { s_ioPos = s_ioLen = 0; }

bool IoRead(void* dst, uint32_t n)
{
    uint8_t* out = (uint8_t*)dst;
    while (n > 0) {
        if (s_ioPos >= s_ioLen) {
            if (s_io == NULL) s_io = (uint8_t*)memalign(32, IO_BYTES);
            if (s_io == NULL) return false;
            ssize_t got = fs_read(s_movie.fd, s_io, IO_BYTES);
            if (got <= 0) return false;
            s_ioLen = (uint32_t)got;
            s_ioPos = 0;
        }
        uint32_t take = s_ioLen - s_ioPos;
        if (take > n) take = n;
        memcpy(out, s_io + s_ioPos, take);
        s_ioPos += take; out += take; n -= take;
    }
    return true;
}
// Read the next picture record: its MPEG-1 bytes into s_record, its sound to
// the mixer (unless `silent`). Returns the video byte count, 0 at the end.
uint32_t ReadRecord(bool silent)
{
    Movie& m = s_movie;
    if (m.nextRecord >= m.pictures) return 0;

    uint32_t sizes[2];
    if (!IoRead(sizes, 8)) return 0;
    uint32_t videoBytes = sizes[0], audioBytes = sizes[1];
    if (videoBytes > s_recordCap) {
        free(s_record);
        s_recordCap = videoBytes + 16 * 1024;
        s_record = (uint8_t*)malloc(s_recordCap);
        if (s_record == NULL) { s_recordCap = 0; return 0; }
    }
    if (!IoRead(s_record, videoBytes)) return 0;

    while (audioBytes > 0) {
        uint32_t n = audioBytes < PCM_MAX ? audioBytes : PCM_MAX;
        if (!IoRead(s_pcm, n)) return 0;
        if (!silent) plat_audio_movie_write(s_pcm, (int)(n / (2 * m.channels)), (int)m.channels);
        audioBytes -= n;
    }
    m.nextRecord++;
    return videoBytes;
}

// A record that starts a group of pictures: the decoder can begin on it.
bool GroupStart(const uint8_t* p, uint32_t n)
{
    return n >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 1 && (p[3] == 0xB3 || p[3] == 0xB8);
}

// Records read ahead of the decoder. The sound of a record goes to the mixer the
// moment the record is read, so reading has to keep to the clock whatever the
// decoder is doing: about half a second of records is kept read (Pump), their
// pictures waiting here. Before this the decoder pulled each record as it
// needed it, and a slow decoder starved the sound and then ran it late.
#define QUEUE_MAX 16
struct Queued { uint8_t* data; uint32_t cap, size; };
Queued s_queue[QUEUE_MAX];
uint32_t s_queueHead = 0, s_queueCount = 0;

void QueueClear(void) { s_queueHead = s_queueCount = 0; }

// Read one record into the queue. FALSE at the end of the file or when it is full.
bool QueueRead(void)
{
    if (s_queueCount >= QUEUE_MAX) return false;
    uint32_t n = ReadRecord(false);
    if (n == 0) return false;
    Queued& q = s_queue[(s_queueHead + s_queueCount) % QUEUE_MAX];
    if (n > q.cap) {
        free(q.data);
        q.cap = n + 4 * 1024;
        q.data = (uint8_t*)malloc(q.cap);
        if (q.data == NULL) { q.cap = 0; return false; }
    }
    memcpy(q.data, s_record, n);
    q.size = n;
    s_queueCount++;
    return true;
}

// Keep the records up to half a second past the picture due now read. One record
// past the segment's end is allowed: the decoder finishes a picture when it sees
// the start of the next.
void Pump(uint32_t due)
{
    Movie& m = s_movie;
    // half a second past the mixer, which takes the sound in up to SOUND_LEAD_MS before the picture it
    // goes with once the clock runs. Before that the sound is held (or the mixer is just starting on it).
    // The ring it waits in (audio.cpp MOVIE_FIFO_FRAMES) holds 1.1 s, room for all of it.
    const uint32_t aheadMs = 500 + (s_clockRunning ? SOUND_LEAD_MS : 0);
    const uint32_t ahead = due + (uint32_t)((uint64_t)m.fps1000 * aheadMs / 1000000) + 1;
    uint32_t limit = m.endPicture + 1 < m.pictures ? m.endPicture + 1 : m.pictures;
    while (m.nextRecord < ahead && m.nextRecord < limit) {
        if (!QueueRead()) break;
    }
}

// Set by the tick when the decoder has fallen well behind the clock (a console
// that cannot decode a picture in the time one is shown for). A picture that
// leans on the one before cannot be left out by itself, so the waiting pictures
// are passed over up to the next group start. The picture hitches once and is
// back with the clock, and with the sound, which never left it.
bool s_skipToGroup = false;

// pl_mpeg ran out of data: hand it the next picture.
void LoadCallback(plm_buffer_t* buffer, void*)
{
    Movie& m = s_movie;
    for (;;) {
        if (s_queueCount == 0) {
            const uint32_t limit = m.endPicture + 1 < m.pictures ? m.endPicture + 1 : m.pictures;
            if (m.nextRecord >= m.pictures) { plm_buffer_signal_end(buffer); return; }
            if (m.nextRecord >= limit || !QueueRead()) return;     // the segment's end: nothing more for now
        }
        Queued& q = s_queue[s_queueHead];
        s_queueHead = (s_queueHead + 1) % QUEUE_MAX;
        s_queueCount--;
        if (s_skipToGroup && !GroupStart(q.data, q.size)) { m.shown++; m.dropped++; continue; }
        s_skipToGroup = false;
        plm_buffer_write(buffer, q.data, q.size);
        return;
    }
}
void OpenDecoder(void)
{
    Movie& m = s_movie;
    if (m.decoder != NULL) plm_video_destroy(m.decoder);   // frees the buffer too
    m.buffer = plm_buffer_create_with_capacity(128 * 1024);
    plm_buffer_set_load_callback(m.buffer, LoadCallback, NULL);
    m.decoder = plm_video_create_with_buffer(m.buffer, 1);
    plm_video_set_no_delay(m.decoder, 1);   // no B-frames: a picture comes out as it is decoded
}

void Draw(void)
{
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t hdr;
    pvr_poly_cxt_txr(&cxt, PVR_LIST_OP_POLY, PVR_TXRFMT_YUV422 | PVR_TXRFMT_NONTWIDDLED,
                     TEX_W, TEX_H, s_texture, PVR_FILTER_BILINEAR);
    cxt.gen.culling = PVR_CULLING_NONE;
    pvr_poly_compile(&hdr, &cxt);

    const float u1 = (float)MOVIE_W / TEX_W, v1 = (float)MOVIE_H / TEX_H;
    pvr_vertex_t v[4];
    memset(v, 0, sizeof(v));
    for (int i = 0; i < 4; i++) { v[i].flags = PVR_CMD_VERTEX; v[i].z = 1.0f; v[i].argb = 0xFFFFFFFF; }
    v[0].x = 0.0f;   v[0].y = 480.0f; v[0].u = 0.0f; v[0].v = v1;
    v[1].x = 0.0f;   v[1].y = 0.0f;   v[1].u = 0.0f; v[1].v = 0.0f;
    v[2].x = 640.0f; v[2].y = 480.0f; v[2].u = u1;   v[2].v = v1;
    v[3].x = 640.0f; v[3].y = 0.0f;   v[3].u = u1;   v[3].v = 0.0f;
    v[3].flags = PVR_CMD_VERTEX_EOL;
    for (int i = 0; i < 4; i++) dc_picture_xform(&v[i].x, &v[i].y);

    pvr_wait_ready();
    pvr_set_bg_color(0.0f, 0.0f, 0.0f);
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_OP_POLY);
    if (s_movie.havePicture) {
        pvr_prim(&hdr, sizeof(hdr));
        pvr_prim(v, sizeof(v));
    }
    pvr_list_finish();
    pvr_list_begin(PVR_LIST_TR_POLY);
    dc_subs_draw_raw();     // SUBTITLES (dc_subtitles.cpp)
    pvr_list_finish();
    pvr_scene_finish();
}

// The Gamblin Games card, after the Capcom logo and before the title movie (Brian, 11/22: "after
// the capcom screen I would like to do one screen of Gamblin Games logo"). /cd/gglogo.bin
// (tools/make_gg_logo.py): 'GGL1', width, height, RGB565 rows; the middle of a 640x480 picture.
// Up from black, held, back to black, no sound; A or START, newly pressed, ends it early. The
// game waits here: nothing else is on screen between the two movies. No file = no card.
void LogoCard(void)
{
    const uint32_t FADE_MS = 500, HOLD_MS = 2500, TEX = 512, CHUNK = 16;    // rows read at a time
    file_t f = fs_open("/cd/gglogo.bin", O_RDONLY);
    if (f == FILEHND_INVALID) return;
    uint16_t head[4] = { 0, 0, 0, 0 };
    pvr_ptr_t tex = NULL;
    uint16_t* rows = (uint16_t*)memalign(32, TEX * 2 * CHUNK);
    const bool good = fs_read(f, head, 8) == 8 && memcmp(head, "GGL1", 4) == 0 && head[2] == TEX &&
                      head[3] > 0 && head[3] <= TEX;
    if (good && rows != NULL) tex = pvr_mem_malloc(TEX * TEX * 2);
    if (tex == NULL) { free(rows); fs_close(f); return; }
    const uint32_t h = head[3];
    for (uint32_t y = 0; y < TEX; y += CHUNK) {             // the rows below the card are black
        const uint32_t want = y < h ? ((h - y < CHUNK ? h - y : CHUNK) * TEX * 2) : 0;
        memset(rows, 0, TEX * 2 * CHUNK);
        if (want != 0 && fs_read(f, rows, want) != (ssize_t)want) memset(rows, 0, TEX * 2 * CHUNK);
        pvr_txr_load(rows, (pvr_ptr_t)((uint8_t*)tex + y * TEX * 2), TEX * 2 * CHUNK);
    }
    free(rows);
    fs_close(f);

    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t hdr;
    pvr_poly_cxt_txr(&cxt, PVR_LIST_OP_POLY, PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED, TEX, TEX, tex, PVR_FILTER_BILINEAR);
    cxt.gen.culling = PVR_CULLING_NONE;
    pvr_poly_compile(&hdr, &cxt);
    const float x0 = 320.0f - TEX / 2, y0 = 240.0f - h / 2, v1 = (float)h / TEX;
    pvr_vertex_t v[4];
    memset(v, 0, sizeof(v));
    for (int i = 0; i < 4; i++) { v[i].flags = PVR_CMD_VERTEX; v[i].z = 1.0f; }
    v[0].x = x0;       v[0].y = y0 + h; v[0].u = 0.0f; v[0].v = v1;
    v[1].x = x0;       v[1].y = y0;     v[1].u = 0.0f; v[1].v = 0.0f;
    v[2].x = x0 + TEX; v[2].y = y0 + h; v[2].u = 1.0f; v[2].v = v1;
    v[3].x = x0 + TEX; v[3].y = y0;     v[3].u = 1.0f; v[3].v = 0.0f;
    v[3].flags = PVR_CMD_VERTEX_EOL;
    for (int i = 0; i < 4; i++) dc_picture_xform(&v[i].x, &v[i].y);

    printf("[VIDEO] the Gamblin Games card: 512x%lu\n", (unsigned long)h);
    const uint32_t total = FADE_MS + HOLD_MS + FADE_MS;
    uint32_t start = plat_time_ms();
    uint32_t prev = 0xFFFFFFFFu;        // a button still down from skipping the Capcom logo is not a press
    for (;;) {
        uint32_t t = plat_time_ms() - start;
        if (t >= total) break;
        plat_input_poll();
        maple_device_t* dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
        cont_state_t* st = dev ? (cont_state_t*)maple_dev_status(dev) : NULL;
        const uint32_t now = (st ? st->buttons : 0) | plat_script_cont_buttons();
        if (((now & ~prev) & (CONT_A | CONT_START)) && t < FADE_MS + HOLD_MS) {
            // straight to the fade-out, from the brightness it has now
            const uint32_t level = t < FADE_MS ? t : FADE_MS;
            start = plat_time_ms() - (total - level);
            t = total - level;
        }
        prev = now;
        uint32_t level = 255;
        if (t < FADE_MS) level = t * 255 / FADE_MS;
        else if (t > FADE_MS + HOLD_MS) level = (total - t) * 255 / FADE_MS;
        for (int i = 0; i < 4; i++) v[i].argb = 0xFF000000u | (level << 16) | (level << 8) | level;

        pvr_wait_ready();
        pvr_set_bg_color(0.0f, 0.0f, 0.0f);
        pvr_scene_begin();
        pvr_list_begin(PVR_LIST_OP_POLY);
        pvr_prim(&hdr, sizeof(hdr));
        pvr_prim(v, sizeof(v));
        pvr_list_finish();
        pvr_list_begin(PVR_LIST_TR_POLY);
        pvr_list_finish();
        pvr_scene_finish();
    }
    pvr_wait_ready();                   // the last picture drawn is black: nothing is still reading the texture
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_OP_POLY);
    pvr_list_finish();
    pvr_list_begin(PVR_LIST_TR_POLY);
    pvr_list_finish();
    pvr_scene_finish();
    pvr_wait_ready();
    pvr_mem_free(tex);
}

void CloseMovie(void)
{
    WorkerStop();
    Movie& m = s_movie;
    const char* closing = strrchr(s_moviePath, '/');
    closing = closing ? closing + 1 : s_moviePath;
    const bool wasCompanyLogo = m.fd != FILEHND_INVALID && strcasecmp(closing, "capcom.avi") == 0;
    if (m.decoded > 0) {
        const unsigned long each = (unsigned long)(m.decodeUs / m.decoded);
        const unsigned long show = (unsigned long)(m.showed ? m.showUs / m.showed : 0);
#ifdef RE1_DC_TRACE
        printf("[VIDEO] ticks %lu, longest gap %lu ms, put up a picture late %lu, decoder idle %lu ms\n", (unsigned long)m.ticks, (unsigned long)m.tickGapMax, (unsigned long)m.upLate, (unsigned long)(m.idleUs / 1000));
#endif
        printf("[VIDEO] %lu pictures decoded, %lu us each; %lu shown, %lu us each to convert and upload; %lu late; %lu dropped; %u drive seeks so far\n",
               (unsigned long)m.decoded, each, (unsigned long)m.showed, show, (unsigned long)m.doubles, (unsigned long)m.dropped, dc_sim_seeks);
        // With the performance meter on, the same on screen: a console has no log.
        if (g_dcSet.meter) {
            char a[40], b[40];
            snprintf(a, sizeof(a), "MOVIE %lu + %lu MS A PICTURE", each / 1000, show / 1000);
            snprintf(b, sizeof(b), "%lu LATE  %lu DROPPED OF %lu", (unsigned long)m.doubles, (unsigned long)m.dropped,
                     (unsigned long)(m.decoded + m.dropped));
            dc_notice(a, b);
        }
    }
    s_skipToGroup = false;
    dc_subs_stop();
    QueueClear();
    IoReset();
    if (m.decoder != NULL) plm_video_destroy(m.decoder);
    if (m.fd != FILEHND_INVALID) fs_close(m.fd);
    m = Movie();
    plat_audio_movie_reset();
    if (wasCompanyLogo) LogoCard();
}

// Start playing at picture `from`, up to `to`. Pictures before `from` are
// skipped without decoding, up to a record that starts a group of pictures
// (the decoder can only start on one).
void StartSegment(uint32_t from, uint32_t to)
{
    Movie& m = s_movie;
    s_skipToGroup = false;
    if (from > m.nextRecord) {
        QueueClear();              // read ahead for the part being jumped over
        OpenDecoder();
        uint32_t pending = 0;
        while (m.nextRecord < m.pictures) {
            pending = ReadRecord(true);
            if (pending == 0) break;
            const bool groupStart = GroupStart(s_record, pending);
            if (m.nextRecord > from && groupStart) break;
            pending = 0;
        }
        if (pending != 0) plm_buffer_write(m.buffer, s_record, pending);
        m.shown = m.nextRecord > 0 ? m.nextRecord - 1 : 0;
        plat_audio_movie_reset();
    }
    s_ready = false;
    s_held = NULL;
    m.startPicture = m.shown;
    s_due = m.startPicture;
    m.endPicture = to < m.pictures ? to : m.pictures;
    m.startMs = plat_time_ms();
    m.clockStarted = false;
    m.soundOut = 0;
    s_clockRunning = false;
    m.active = true;
    m.endEvent = false;
}

// ---- YCbCr 4:2:0 -> the chip's own YUV422 texture format ----
// The chip turns YUV into colour as it draws, so the processor only interleaves bytes:
// U Y0 V Y1 for each pair of pixels, the pair's chroma shared by both rows of a 4:2:0
// block. Two table look-ups a pixel instead of the RGB565 path's five, and no colour
// sums (it was 6.8 ms a picture in the emulator, ~13 ms on a console, of the 66 ms one
// picture is shown for). The tables stretch MPEG's video range (Y 16-235, C 16-240) to
// the full range the chip expects.
uint8_t t_yy[256], t_cc[256];
bool s_yuvReady = false;

void YuvTables(void)
{
    if (s_yuvReady) return;
    s_yuvReady = true;
    for (int i = 0; i < 256; i++) {
        int y = (i - 16) * 255 / 219, c = (i - 128) * 255 / 224 + 128;
        t_yy[i] = (uint8_t)(y < 0 ? 0 : y > 255 ? 255 : y);
        t_cc[i] = (uint8_t)(c < 0 ? 0 : c > 255 ? 255 : c);
    }
}

void ToYuv422(plm_frame_t* f, uint16_t* out)
{
    int w = (int)f->width < MOVIE_W ? (int)f->width : MOVIE_W;
    int h = (int)f->height < MOVIE_H ? (int)f->height : MOVIE_H;
    for (int y = 0; y < h; y += 2) {
        const uint8_t* y0 = f->y.data + y * f->y.width;
        const uint8_t* y1 = y0 + f->y.width;
        const uint8_t* cb = f->cb.data + (y >> 1) * f->cb.width;
        const uint8_t* cr = f->cr.data + (y >> 1) * f->cr.width;
        uint32_t* o0 = (uint32_t*)(out + y * TEX_W);
        uint32_t* o1 = (uint32_t*)(out + (y + 1) * TEX_W);
        for (int x = 0; x < w; x += 2) {
            const uint32_t uv = (uint32_t)t_cc[*cb++] | ((uint32_t)t_cc[*cr++] << 16);
            *o0++ = uv | ((uint32_t)t_yy[y0[x]] << 8) | ((uint32_t)t_yy[y0[x + 1]] << 24);
            *o1++ = uv | ((uint32_t)t_yy[y1[x]] << 8) | ((uint32_t)t_yy[y1[x + 1]] << 24);
        }
    }
}

// Black in YUV422 (Y 0, U and V at their middle), for the texture outside the picture:
// the filtered edge of the picture reads one column and one row past it.
void ClearYuv(uint16_t* out)
{
    for (int i = 0; i < TEX_W * TEX_H; i++) out[i] = 0x0080;
}

// ---- the decoder thread ----
// Decoding a picture takes most of the time a picture is shown for on a console (about
// 36 ms decoding + the conversion, of 66). Done between the frames the game thread draws,
// it lost the time spent waiting for the screen each frame and fell behind - pictures late
// and dropped in the logo with a console-speed decoder (SLOWMOVIE 25: 48 late of 114).
// This thread reads the records and decodes the next picture whenever the last one has
// gone up; the game thread only puts it up when it is due and draws.

plm_frame_t* DecodeNext(uint32_t due);

void* Worker(void*)
{
    Movie& m = s_movie;
    while (!s_workerStop) {
        const uint32_t due = s_due;
        Pump(due);
        bool busy = false;
        // the next picture is decoded while the last one still waits to go up (the decoder's
        // own frame holds it), and converted into s_pixels once that is free
        if (s_held == NULL && m.shown < m.endPicture) {
            s_decoding = true;
            plm_frame_t* f = DecodeNext(due);
            s_heldPic = m.shown - 1;
            s_held = f;
            s_decoding = false;
            busy = true;
        }
        if (s_held != NULL && !s_ready) {
            const uint64_t t1 = timer_us_gettime64();
            ToYuv422(s_held, s_pixels);
            m.showUs += (uint32_t)(timer_us_gettime64() - t1);
            s_readyPic = s_heldPic;
            s_held = NULL;
            s_ready = true;
            busy = true;
        }
        if (!busy) { const uint64_t t = timer_us_gettime64(); thd_sleep(2); m.idleUs += (uint32_t)(timer_us_gettime64() - t); }
    }
    return NULL;
}

void WorkerStart(void)
{
    s_workerStop = false;
    s_worker = thd_create(0, Worker, NULL);
}

void WorkerStop(void)
{
    if (s_worker == NULL) return;
    s_workerStop = true;
    thd_join(s_worker, NULL);
    s_worker = NULL;
}

// Decode the next picture, ahead of its time. NULL at the end of the segment.
plm_frame_t* DecodeNext(uint32_t due)
{
    Movie& m = s_movie;
    if (m.shown >= m.endPicture) return NULL;
    // more than a third of a second behind: give up on catching up picture by picture
    if (due > m.shown + m.fps1000 / 3000) s_skipToGroup = true;
    const uint64_t t0 = timer_us_gettime64();
    plm_frame_t* f = plm_video_decode(m.decoder);
    if (f == NULL) { m.shown = m.endPicture; return NULL; }
    if (dc_sim_slow_movie_ms > 0) {        // test: a decoder this much slower (input script SLOWMOVIE)
        const uint64_t until = timer_us_gettime64() + (uint64_t)dc_sim_slow_movie_ms * 1000;
        while (timer_us_gettime64() < until) {}
    }
    m.decodeUs += (uint32_t)(timer_us_gettime64() - t0);
    m.decoded++;
    m.shown++;
    if (m.shown < due) {                   // more than a picture behind
        m.doubles++;
#ifdef RE1_DC_TRACE
        if (m.doubles <= 12) printf("[VIDEO] late: picture %lu decoded at due %lu, %lu ms, %lu bytes in\n", (unsigned long)(m.shown - 1), (unsigned long)due,
                                    (unsigned long)((timer_us_gettime64() - t0) / 1000), (unsigned long)m.nextRecord);
#endif
    }
    return f;
}

}  // namespace

void plat_video_set_overlay_callback(PlatVideoOverlayCallback) {}


BOOL plat_video_init(void) { return TRUE; }

BOOL plat_video_open_and_play(const char* path, int playToMs)
{
    CloseMovie();
    YuvTables();

    // Dreamcast Options, Intro Movies off: no company logo, no title movie.
    if (!g_dcSet.intro) {
        const char* name = strrchr(path, '/');
        name = name ? name + 1 : path;
        if (strcasecmp(name, "capcom.avi") == 0 || strcasecmp(name, "ou.avi") == 0) return FALSE;
    }

    if (s_texture == NULL) s_texture = pvr_mem_malloc(TEX_W * TEX_H * 2);
    if (s_pixels == NULL) s_pixels = (uint16_t*)memalign(32, TEX_W * TEX_H * 2);
    if (s_texture == NULL || s_pixels == NULL) return FALSE;
    ClearYuv(s_pixels);
    pvr_txr_load(s_pixels, s_texture, TEX_W * TEX_H * 2);    // the edges the pictures do not cover

    Movie& m = s_movie;
    m.fd = fs_open(path, O_RDONLY);
    if (m.fd == FILEHND_INVALID) return FALSE;
    strncpy(s_moviePath, path, sizeof(s_moviePath) - 1);

    uint32_t hdr[5];
    IoReset();
    if (!IoRead(hdr, 20) || hdr[0] != 0x31564447 || hdr[1] == 0) {   // 'GDV1'
        printf("[VIDEO] not a GDV movie: %s\n", path);
        CloseMovie();
        return FALSE;
    }
    m.fps1000 = hdr[1];
    m.pictures = hdr[2];
    m.channels = (hdr[4] == 1) ? 1 : 2;
    OpenDecoder();

    uint32_t to = m.pictures;
    if (playToMs > 0) to = (uint32_t)((uint64_t)playToMs * m.fps1000 / 1000000);
    StartSegment(0, to);
    {
        // The first thing the console shows is the company logo, and its music came in at full
        // volume the instant the disc spun up, with the decoder still filling (Brian, disc 10:
        // "boots into the music and capcom logo so fast that the music just kind of blares on",
        // the frame rate dipping). Now: a moment of black while the start of the movie is read,
        // then the sound rises over the first half second.
        const char* name = strrchr(path, '/');
        name = name ? name + 1 : path;
        if (strcasecmp(name, "capcom.avi") == 0) {
            m.leadInUntil = plat_time_ms() + 900;
            plat_audio_movie_fade_in(600);
        }
    }
    WorkerStart();
    dc_subs_start(path);    // SUBTITLES: the movie's lines, by its file name
    printf("[VIDEO] %s: %lu pictures at %lu.%03lu fps\n", path, (unsigned long)m.pictures,
           (unsigned long)(m.fps1000 / 1000), (unsigned long)(m.fps1000 % 1000));
    return TRUE;
}

void plat_video_play_from(int fromMs)
{
    Movie& m = s_movie;
    if (m.fd == FILEHND_INVALID) return;
    WorkerStop();
    StartSegment((uint32_t)((uint64_t)fromMs * m.fps1000 / 1000000), m.pictures);
    WorkerStart();
    if (s_moviePath[0] != '\0') dc_subs_start_at(s_moviePath, fromMs);
}

void plat_video_stop(void) { CloseMovie(); }

void plat_video_close(void)
{
    CloseMovie();
    if (s_texture != NULL) { pvr_mem_free(s_texture); s_texture = NULL; }
    free(s_pixels); s_pixels = NULL;
    free(s_record); s_record = NULL; s_recordCap = 0;
    for (int i = 0; i < QUEUE_MAX; i++) { free(s_queue[i].data); s_queue[i].data = NULL; s_queue[i].cap = 0; }
}

BOOL plat_video_is_active(void)
{
    return (s_movie.fd != FILEHND_INVALID && s_movie.active) ? TRUE : FALSE;
}

BOOL plat_video_take_end_event(void)
{
    if (!s_movie.endEvent) return FALSE;
    s_movie.endEvent = false;
    return TRUE;
}

void plat_video_tick(void)
{
    Movie& m = s_movie;
    if (m.fd == FILEHND_INVALID) return;

    if (m.active) {
        // The segment's clock starts when its first record has been read and its first
        // picture decoded, not when it was asked for: on a real drive the seek to the movie
        // takes up to a second, and with the clock already running the player found itself
        // a second behind before the first picture and threw that second away (16 pictures,
        // in the slow-drive test). The sound waits for the clock too.
        if (!m.clockStarted) {
            if (m.soundOut == 0) {
                plat_audio_movie_hold(1);
                if (!s_ready && (s_held != NULL || s_decoding || m.shown < m.endPicture)) { Draw(); return; }     // the decoder thread is on it
                if (m.leadInUntil != 0) {
                    // the boot logo's lead-in: black until then. (Disc 11 read a second of records
                    // here, more sound than the mixer holds, and played it under the black: the
                    // music came in, broke off and came back - Brian: "the audio still stuttered".)
                    if ((int32_t)(plat_time_ms() - m.leadInUntil) < 0) { Draw(); return; }
                    m.leadInUntil = 0;
                }
                m.soundOut = plat_time_ms() | 1;
                plat_audio_movie_hold(0);
            }
            // The first picture waits for its sound to be heard: the mixer's lead (SOUND_LEAD_MS) put
            // the sound behind the pictures by as much. No sound mixed by then (a silent movie): go.
            const DWORD now = plat_time_ms();
            const DWORD heard = plat_audio_movie_heard_ms();
            if (heard == 0 ? (int32_t)(now - m.soundOut) < SOUND_LEAD_MS + 100 : (int32_t)(now - heard) < 0) { Draw(); return; }
            m.startMs = heard != 0 ? heard : now;
#ifdef RE1_DC_TRACE
            printf("[VIDEO] first picture %lu ms after the sound was let go (%s)\n", (unsigned long)(m.startMs - (m.soundOut & ~1u)),
                   heard != 0 ? "when it is heard" : "no sound by then");
#endif
            m.clockStarted = true;
            s_clockRunning = true;
            dc_subs_anchor(m.startMs - (uint32_t)((uint64_t)m.startPicture * 1000000 / m.fps1000));
        }
        // The picture due now goes up the moment it is due; the decoder thread has it ready
        // and starts on the next one as soon as it has gone up. Decoding a picture only once
        // it was due put the decoder's time between the clock and the screen, so on a
        // console (about 50 ms a picture of the 66) every picture came up late by a
        // different amount (Brian, disc 11: the logo's frame rate "still drops"). Every
        // decoded picture is shown: ticks come two to four times as often as pictures, so
        // a fast decoder catches up by itself.
        const uint32_t due = m.startPicture +
                       (uint32_t)((uint64_t)(plat_time_ms() - m.startMs) * m.fps1000 / 1000000);
        s_due = due;
        { const uint32_t now = plat_time_ms(); if (m.ticks && now - m.lastTick > m.tickGapMax) m.tickGapMax = now - m.lastTick; m.lastTick = now; m.ticks++; }
        if (!s_ready && m.shown <= due && m.shown < m.endPicture) m.upLate++;
        if (s_ready && s_readyPic <= due) {
            const uint64_t t0 = timer_us_gettime64();
            pvr_txr_load(s_pixels, s_texture, TEX_W * MOVIE_H * 2);
            m.showUs += (uint32_t)(timer_us_gettime64() - t0);
            m.showed++;
            m.havePicture = true;
            s_ready = false;            // the decoder thread may write s_pixels again
        }
        if (!s_ready && s_held == NULL && !s_decoding && m.shown >= m.endPicture) {
            m.active = false;
            m.endEvent = true;
        }
    }
    Draw();
}

void plat_video_set_window_mode(BOOL) {}
