"""make_movies_clean.py [src_dir] [out_dir] [plain] - a copy of port/dc/make_movies.py with three
additions, all made before or inside the encoder so the .GDV files and the player stay as they are:

  1. PS1 pictures (PS1_FOR): for the clips where the PlayStation disc's movie is proven to be the same
     footage, its frames take the place of the PC clip's pictures, on the PC clip's timeline and with
     the PC clip's sound, length and levels. This is the change that is in use.
  2. Bit rate (RATES / RATE_LIMIT): only for the clips of 1., which are encoded again anyway.
  3. CLEAN: the source frames can be cleaned before the in-between frames are made (CLEANERS,
     CLEAN_FOR). Tried and judged by eye: none of the cleaners is in use (CLEAN_FOR is empty).

A clip that none of these touch comes out byte for byte as make_movies.py makes it.

Everything else is make_movies.py: the PC release's movies (Cinepak AVI, 320x240, 10 fps) as .GDV
files for src/platform/dreamcast/video.cpp: MPEG-1 video without B-frames (decoded with pl_mpeg) and
the sound as raw PCM at the mixer's rate, interleaved per picture so playback is one sequential read
off the disc.

The output keeps the .avi name: the game looks for <root>/Movie/<name>.avi and hands that path
to the player, which checks for the GDV1 tag.

GDV layout (little endian):
  'GDV1', u32 fps*1000, u32 pictures, u32 audio rate, u32 channels
  per picture: u32 video bytes, u32 audio bytes, the MPEG-1 bytes (sequence/GOP headers kept in
  front of the picture they precede), then the PCM (s16 interleaved) that plays during it.

MPEG-1 has no 10 or 15 fps: the stream is written as 24 fps with exactly one picture per frame,
and the header carries the real rate, which is what the player times by.

Smoothing: the PC movies are only 10 fps. Sources slower than SMOOTH_FPS get in-between frames
up to SMOOTH_FPS with RIFE (tools/rife); across a hard cut those slots repeat the nearer source
frame. Without RIFE it falls back to ffmpeg's minterpolate.

Needs ffmpeg and ffprobe on PATH. Default: ../assets/USA/Movie -> ./out. Files that are up to date
are skipped. The PS1 step also needs numpy and Pillow, and ../ps1movies/*.mp4 (port/tools/str_to_video.py).
Environment (experiments): MOVIE_CLEAN=<cleaner> forces one cleaner for every clip ('none' = off),
MOVIE_RATE=<e.g. 800k> forces one bit rate, MOVIE_PS1=off leaves the PS1 pictures out.
"""
import os, shutil, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..', '..')
SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'assets', 'USA', 'Movie')
OUT = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, 'movies_clean', 'out')
RATE, CH = 22050, 2
SMOOTH_FPS = 0 if (len(sys.argv) > 3 and sys.argv[3] == 'plain') else 15
MINTERP = 'minterpolate=fps=%d:mi_mode=mci:mc_mode=aobmc:me_mode=bidir:vsbmc=1:scd=fdiff'
RIFE = os.path.join(ROOT, 'tools', 'rife', 'rife-ncnn-vulkan-20221029-windows', 'rife-ncnn-vulkan.exe')
ESRGAN = os.path.join(ROOT, 'movies_clean', 'tools', 'realesrgan', 'realesrgan-ncnn-vulkan.exe')
WAIFU = os.path.join(ROOT, 'movies_clean', 'tools', 'waifu2x', 'waifu2x-ncnn-vulkan-20220728-windows', 'waifu2x-ncnn-vulkan.exe')
CUT_SCORE = 0.15        # scene score of a hard cut (ed1's cuts score 0.16-0.36, dm1's fastest move 0.05)
CUT_DIFF = 40           # of 255
FF = shutil.which('ffmpeg') or os.path.expanduser(r'~\AppData\Local\Microsoft\WinGet\Links\ffmpeg.exe')
FP = shutil.which('ffprobe') or os.path.expanduser(r'~\AppData\Local\Microsoft\WinGet\Links\ffprobe.exe')
# The rates are against the stream's nominal 24 fps: at the real 15 fps, 700k is about 440 kbit/s.
BITRATE = os.environ.get('MOVIE_RATE', '700k')
# Measured (scripts/exp_encode.py): on most clips the encoder is already at its finest step at 700k and
# a higher rate changes nothing at all (dm1, dm2, dm3, dm7, ed8 come out identical; the endings and the
# prologue gain under 0.2 dB). It buys something only on the busy clips, which are also the ones
# heaviest for the console's decoder. So: the PC-only clips keep 700k (and so stay byte-identical to
# the shipping files), and a clip with PS1 pictures gets the highest of RATES whose real average stays
# at or under RATE_LIMIT kbit/s - about what dme has today (543), the clip the decoder was timed on;
# dm8 today is 583.
RATES = ['900k', '800k', '700k']
RATE_LIMIT = 550.0


def venc(rate=None):
    return ['-an', '-c:v', 'mpeg1video', '-b:v', rate or BITRATE, '-maxrate', '1000k', '-bufsize', '900k',
            '-mbd', 'rd', '-trellis', '2', '-cmp', '2', '-subcmp', '2',
            '-bf', '0', '-g', '6', '-r', '24', '-f', 'mpeg1video']


# ---- cleaning the source frames (a folder of PNGs, changed in place) ----
def _through(tool_cmd, frames, big, down):
    """run an upscaler from `frames` into `big`, then bring each picture back to its size with `down`"""
    os.mkdir(big)
    subprocess.run(tool_cmd, check=True, capture_output=True)
    names = sorted(os.listdir(frames))
    assert sorted(os.listdir(big)) == names, 'the upscaler did not write every frame'
    subprocess.run([FF, '-v', 'error', '-y', '-start_number', '1', '-i', os.path.join(big, '%08d.png'),
                    '-vf', down, '-start_number', '1', os.path.join(frames, '%08d.png')], check=True)
    shutil.rmtree(big)


def clean_esrgan(frames):       # Real-ESRGAN x4plus, 4x up, Lanczos back down
    _through([ESRGAN, '-i', frames, '-o', frames + '_big', '-n', 'realesrgan-x4plus', '-s', '4', '-f', 'png'],
             frames, frames + '_big', 'scale=320:240:flags=lanczos')


def clean_waifu(frames):        # waifu2x photo model, noise level 1, 2x up, Lanczos back down
    _through([WAIFU, '-i', frames, '-o', frames + '_big', '-n', '1', '-s', '2', '-f', 'png',
              '-m', os.path.join(os.path.dirname(WAIFU), 'models-upconv_7_photo')],
             frames, frames + '_big', 'scale=320:240:flags=lanczos')


CLEANERS = {'none': None, 'esrgan': clean_esrgan, 'waifu': clean_waifu}
CLEAN_DEFAULT = 'none'
CLEAN_FOR = {}                  # clip name (no extension, lower case) -> cleaner


def cleaner_for(src):
    forced = os.environ.get('MOVIE_CLEAN')
    name = forced or CLEAN_FOR.get(os.path.splitext(os.path.basename(src))[0].lower(), CLEAN_DEFAULT)
    return CLEANERS[name]


def pictures(es):
    """split an MPEG-1 elementary stream at picture start codes; headers go with the next picture"""
    starts = []
    i = es.find(b'\x00\x00\x01\x00')
    while i >= 0:
        starts.append(i)
        i = es.find(b'\x00\x00\x01\x00', i + 4)
    bounds = [0]
    for k in range(1, len(starts)):
        b = starts[k]
        for code in (b'\x00\x00\x01\xb3', b'\x00\x00\x01\xb8'):     # sequence / GOP header
            h = es.find(code, starts[k - 1] + 4, starts[k])
            if 0 <= h < b: b = h
        bounds.append(b)
    bounds.append(len(es))
    return [es[bounds[k]:bounds[k + 1]] for k in range(len(starts))]


def source_fps(src):
    out = subprocess.run([FP, '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream=r_frame_rate',
                          '-of', 'csv=p=0', src], capture_output=True, text=True, check=True).stdout.strip()
    num, den = out.split('/')
    return float(num) / float(den)


def cuts(src):
    """source frame pairs (n, n+1) that are a hard cut, by ffmpeg's scene score of frame n+1"""
    out = subprocess.run([FF, '-v', 'error', '-i', src, '-vf', "select='gte(scene,0)',metadata=print:key=lavfi.scene_score:file=-",
                          '-f', 'null', '-'], capture_output=True, text=True, check=True).stdout
    hard, n = set(), 0
    for line in out.splitlines():
        if line.startswith('frame:'): n = int(line[6:].split()[0])
        elif 'scene_score=' in line and float(line.split('=')[1]) >= CUT_SCORE: hard.add(n - 1)
    # the scene score only marks the first of two cuts in a row (a one-frame white flash in pu):
    # also take any pair whose whole picture differs by more than CUT_DIFF on average
    raw = subprocess.run([FF, '-v', 'error', '-i', src, '-vf', 'tblend=all_mode=difference,format=gray,scale=8:8:flags=area',
                          '-f', 'rawvideo', '-'], capture_output=True, check=True).stdout
    for j in range(1, len(raw) // 64):          # picture j of the difference = frames j-1 and j
        if sum(raw[j * 64:j * 64 + 64]) / 64.0 > CUT_DIFF: hard.add(j - 1)
    return hard


def prepare_pc(src, tmp):
    """the pictures to encode from the PC clip, one PNG each, in a folder under tmp -> (folder, real fps).
    Source frames -> cleaner (if any) -> in-between frames (if the source is slower than SMOOTH_FPS)."""
    fps = source_fps(src)
    fin, fout = os.path.join(tmp, 'in'), os.path.join(tmp, 'out')
    os.mkdir(fin)
    subprocess.run([FF, '-v', 'error', '-y', '-i', src, os.path.join(fin, '%08d.png')], check=True)
    n = len(os.listdir(fin))
    clean = cleaner_for(src)
    if clean: clean(fin)
    if not (SMOOTH_FPS and fps < SMOOTH_FPS - 0.5): return fin, fps
    if os.path.exists(RIFE) and abs(fps * 3 - SMOOTH_FPS * 2) <= 0.01:     # written for 10 -> 15: two source frames, three out
        os.mkdir(fout)
        subprocess.run([RIFE, '-i', fin, '-o', fout, '-m', os.path.join(os.path.dirname(RIFE), 'rife-v4.6'), '-n', str(n * 3 // 2)],
                       check=True, capture_output=True)
        hard = cuts(src)                # found on the untouched source, so cleaning cannot move a cut
        for k in range(n * 3 // 2):     # picture k shows source time 2k/3 = i + r/3 (files count from 1)
            i, r = divmod(2 * k, 3)
            if r and i in hard and i + 1 < n:
                shutil.copyfile(os.path.join(fin, '%08d.png' % (i + (1 if r == 1 else 2))), os.path.join(fout, '%08d.png' % (k + 1)))
        return fout, float(SMOOTH_FPS)
    # no RIFE: ffmpeg's interpolation, one PNG per picture
    os.mkdir(fout)
    subprocess.run([FF, '-v', 'error', '-y', '-framerate', '%g' % fps, '-i', os.path.join(fin, '%08d.png'),
                    '-vf', MINTERP % SMOOTH_FPS, os.path.join(fout, '%08d.png')], check=True)
    return fout, float(SMOOTH_FPS)


# ---- pictures from the PlayStation disc, on the PC clip's timeline ----
# Where the PS1 movie is the same footage as the PC one, its frames are better pictures: 15 a second
# for real (the PC clip has 10; every in-between picture made from those is a soft blend) and coded
# less harshly than Cinepak. Its sound and length are NOT used: picture k of the PC timeline (PC time
# k/15 s) is replaced by PS1 frame k + D, where D is the whole-number offset found by
# scripts/ps1_plan.py (best match on the real PC frames; one constant D over a stretch = same cut).
# Every replacement is checked against the PC picture it replaces (PS1_LIMIT); a picture that fails
# stays the PC one. The PS1 frames are scaled to 320x240 (the creature movies are 256 wide) and given
# the PC clip's levels: one curve per colour channel for the whole clip, from the matched pairs
# (the PC movies have black at about 24 of 255 where the PS1 ones have 0).
#   clip: (PS1 movie, [(first PC frame, last PC frame, D), ...])
PS1_DIR = os.path.join(ROOT, 'ps1movies')
PS1_FOR = {
    'dm1': ('DM1', [(0, 9999, 1)]),
    'dm4': ('DM4', [(0, 9999, 2)]),
    'dm6': ('DM6', [(0, 9999, 0)]),
    'dmb': ('DMB', [(0, 9999, 0)]),
    'dmc': ('DMC', [(0, 9999, 0)]),
    'dmd': ('DMD', [(0, 9999, 1)]),
    'dme': ('DME', [(0, 9999, -1)]),
    'ed3': ('ED3', [(0, 284, 0), (308, 9999, -1)]),
    'ed6': ('ED6', [(0, 9999, 0)]),
    'ed7': ('ED7', [(0, 9999, 0)]),
    'ou':  ('OJ',  [(0, 9999, 0)]),
}
PS1_LIMIT = 6.0         # mean difference (of 255, on an 80x60 grey average) a PS1 picture may have from the PC one
PS1_STILL = 1.0         # ... and how little the PC picture must have moved for the last PS1 frame to be held
PS1_MIN_SHARE = 0.5     # use the PS1 pictures only when at least this share of the clip passes
PS1_BLACK, PS1_SHADOW = 2, 8    # PS1 luma at or under BLACK where the PC luma is SHADOW or more = shadow detail lost
PS1_MAX_LOST = 0.08     # ... and the share of the picture (clip average) where that may happen (dm4 4%, fine by eye; dm1 15%, dmd 27%)
if os.environ.get('MOVIE_PS1') == 'off': PS1_FOR = {}


def ps1_pictures(src, folder, report=None):
    """replace the pictures in `folder` (PNG, numbered from 1) by PS1 frames where they pass the check;
    -> (pictures from PS1, pictures holding the last PS1 frame, pictures left as the PC ones)"""
    name = os.path.splitext(os.path.basename(src))[0].lower()
    if name not in PS1_FOR: return None
    ps_name, stretches = PS1_FOR[name]
    ps_path = os.path.join(PS1_DIR, ps_name + '.mp4')
    if not os.path.exists(ps_path): return None
    import numpy as np
    from PIL import Image

    raw = subprocess.run([FF, '-v', 'error', '-i', ps_path, '-vf', 'scale=320:240:flags=lanczos', '-pix_fmt', 'rgb24',
                          '-f', 'rawvideo', '-'], capture_output=True, check=True).stdout
    ps = np.frombuffer(raw, np.uint8).reshape(-1, 240, 320, 3)
    n = len(os.listdir(folder))
    pc = [np.asarray(Image.open(os.path.join(folder, '%08d.png' % (k + 1))).convert('RGB')) for k in range(n)]

    def offsets(k):                 # the D to try for picture k: its stretch's, or between two stretches both
        i = 2.0 * k / 3.0
        inside = [d for a, b, d in stretches if a <= i <= b]
        return inside or sorted(set(d for a, b, d in stretches))

    def small(a):
        return a.astype(np.float32).mean(2).reshape(60, 4, 80, 4).mean((1, 3))

    # levels: over the pairs at real PC frames (every third picture), each PS1 value of a channel goes to
    # the average PC value found at the same pixels. (Matching the two histograms instead sends the PS1
    # picture's clipped black - a large share of a dark clip - to a mid shadow level, tinted.)
    luts = []
    pairs = [(k, k + offsets(k)[0]) for k in range(0, n, 3)
             if len(offsets(k)) == 1 and 0 <= k + offsets(k)[0] < len(ps)]
    for c in range(3):
        cnt, tot = np.zeros(256), np.zeros(256)
        for k, j in pairs:
            v = ps[j][..., c].ravel()
            cnt += np.bincount(v, minlength=256)
            tot += np.bincount(v, weights=pc[k][..., c].ravel().astype(np.float64), minlength=256)
        have = cnt >= 200                                   # values seen often enough to trust
        lut = np.interp(np.arange(256), np.flatnonzero(have), tot[have] / cnt[have])
        top = np.flatnonzero(have).max()                    # above the brightest value seen: carry on 1:1
        lut[top:] = np.minimum(255, lut[top] + np.arange(256 - top))
        lut = np.maximum.accumulate(lut)                    # never falling
        lut[1:] = np.convolve(np.pad(lut[1:], 2, mode='edge'), np.ones(5) / 5, mode='valid')   # black itself stays put
        luts.append(np.clip(lut + 0.5, 0, 255).astype(np.uint8))
    # Shadows: the PS1 movies clip to black where the PC ones still show something. Where that is a large
    # part of the picture the PS1 frames lose more than they bring (dm1, dmd: flat, blotchy darks).
    lost = float(np.mean([((ps[j].astype(np.float32).mean(2) <= PS1_BLACK) & (pc[k].astype(np.float32).mean(2) >= PS1_SHADOW)).mean()
                          for k, j in pairs]))
    if report is not None: report.update(luts=[l.tolist() for l in luts], lost=lost)
    if lost > PS1_MAX_LOST:
        if report is None: return 0, 0, n

    def levelled(j):
        return np.stack([luts[c][ps[j][..., c]] for c in range(3)], 2)

    # The check is made where the PC picture is a real frame of the PC clip (every third picture; the
    # two between are blends, no reference for anything). A picture between two real frames takes the
    # PS1 frame only when both pass: the PS1 frames between two proven ones are the footage between.
    choice, diffs, D = [None] * n, [None] * n, {}
    for k in range(0, n, 3):
        ref, best = small(pc[k]), None
        for d in offsets(k):
            if not 0 <= k + d < len(ps): continue
            e = float(np.abs(small(levelled(k + d)) - ref).mean())
            if best is None or e < best[0]: best = (e, d)
        if best:
            diffs[k] = best[0]
            if best[0] < PS1_LIMIT: D[k] = best[1]
    for k in range(n):
        r = k % 3
        a, b = k - r, k - r + 3
        if r == 0 or b >= n: d = D.get(a)                   # a real frame, or past the last one
        elif a in D and b in D: d = D[a] if r == 1 else D[b]  # the nearer one's offset, should they differ
        else: d = None
        if d is not None and 0 <= k + d < len(ps): choice[k] = k + d
    used = sum(1 for c in choice if c is not None)
    if report is not None: report.update(diffs=diffs, choice=list(choice), ps_frames=len(ps))
    if used < PS1_MIN_SHARE * n: return 0, 0, n
    # past the PS1 movie's end (or a failed picture): hold the last PS1 frame while the PC picture stands
    # still; the same before its first frame
    held, last = 0, None
    for k in range(n):
        if choice[k] is not None: last = k
        elif last is not None and float(np.abs(small(pc[k]) - small(pc[last])).mean()) < PS1_STILL:
            choice[k] = choice[last]; held += 1
    first = min(k for k in range(n) if choice[k] is not None)
    for k in range(first - 1, -1, -1):
        if float(np.abs(small(pc[k]) - small(pc[first])).mean()) >= PS1_STILL: break
        choice[k] = choice[first]; held += 1
    for k in range(n):
        if choice[k] is not None:
            Image.fromarray(levelled(choice[k])).save(os.path.join(folder, '%08d.png' % (k + 1)))
    if report is not None: report.update(final=list(choice))
    return used, held, n - used - held


def prepare(src, tmp):
    """the pictures to encode -> (folder, real fps): the PC route, then PS1 frames where they are proven"""
    folder, fps = prepare_pc(src, tmp)
    got = ps1_pictures(src, folder) if abs(fps - 15.0) < 0.01 else None
    if got: print('  %s: %d pictures from the PS1 movie, %d holding its last frame, %d from the PC clip' % ((os.path.basename(src),) + got))
    return folder, fps, bool(got and got[0])


def encode(folder, m1v, rate=None):
    # '-framerate 24' reads the pictures as 24 a second: one MPEG-1 picture each
    subprocess.run([FF, '-v', 'error', '-y', '-framerate', '24', '-i', os.path.join(folder, '%08d.png')] + venc(rate) + [m1v], check=True)


def pack(es, au, fps, dst):
    pics = pictures(es)
    per = RATE / fps
    want = int(round(len(pics) * per)) * CH * 2
    if len(au) < want: au += bytes(want - len(au))      # sound a little shorter than the pictures: pad with silence
    out = bytearray(b'GDV1' + struct.pack('<4I', int(round(fps * 1000)), len(pics), RATE, CH))
    done = 0
    for n, p in enumerate(pics):
        upto = int(round((n + 1) * per)) * CH * 2
        a = au[done:upto]
        done = upto
        out += struct.pack('<2I', len(p), len(a)) + p + a
    open(dst, 'wb').write(out)
    return len(pics), len(out)


def convert(src, dst):
    tmp = tempfile.mkdtemp()
    m1v, pcm = os.path.join(tmp, 'v.m1v'), os.path.join(tmp, 'a.raw')
    folder, fps, from_ps1 = prepare(src, tmp)
    rates = RATES if from_ps1 and 'MOVIE_RATE' not in os.environ else [BITRATE]
    for rate in rates:
        encode(folder, m1v, rate)
        kbit = os.path.getsize(m1v) * 8 / (len(os.listdir(folder)) / fps) / 1000.0
        if kbit <= RATE_LIMIT: break
    if len(rates) > 1: print('  %s: encoded at %s, %.0f kbit/s' % (os.path.basename(src), rate, kbit))
    subprocess.run([FF, '-v', 'error', '-y', '-i', src, '-vn', '-ac', str(CH), '-ar', str(RATE), '-f', 's16le', pcm], check=True)
    es, au = open(m1v, 'rb').read(), open(pcm, 'rb').read()
    shutil.rmtree(tmp)
    n, size = pack(es, au, fps, dst)
    print('%s: %d pictures at %.3f fps (%.1f s), video %d KB, %d KB' % (os.path.basename(dst), n, fps, n / fps, len(es) // 1024, size // 1024))
    sys.stdout.flush()


def main():
    os.makedirs(OUT, exist_ok=True)
    total = 0
    for name in sorted(os.listdir(SRC)):
        if not name.lower().endswith('.avi'): continue
        src, dst = os.path.join(SRC, name), os.path.join(OUT, name.lower())
        if not os.path.exists(dst) or os.path.getmtime(dst) < os.path.getmtime(src):
            convert(src, dst)
        total += os.path.getsize(dst)
    print('total %d MB in %s' % (total // (1024 * 1024), os.path.abspath(OUT)))


if __name__ == '__main__':
    main()
