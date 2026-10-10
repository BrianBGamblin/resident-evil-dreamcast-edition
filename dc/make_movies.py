"""make_movies.py [src_dir] [out_dir] - the PC release's movies (Cinepak AVI, 320x240, 10 fps) as
.GDV files for src/platform/dreamcast/video.cpp: MPEG-1 video without B-frames (decoded with
pl_mpeg) and the sound as raw PCM at the mixer's rate, interleaved per picture so playback is one
sequential read off the disc. Adapted from the tool chest's make_videos.py.

The output keeps the .avi name: the game looks for <root>/Movie/<name>.avi and hands that path
to the player, which checks for the GDV1 tag.

GDV layout (little endian):
  'GDV1', u32 fps*1000, u32 pictures, u32 audio rate, u32 channels
  per picture: u32 video bytes, u32 audio bytes, the MPEG-1 bytes (sequence/GOP headers kept in
  front of the picture they precede), then the PCM (s16 interleaved) that plays during it.

MPEG-1 has no 10 or 15 fps: the stream is written as 24 fps with exactly one picture per frame,
and the header carries the real rate, which is what the player times by.

Smoothing: the PC movies are only 10 fps. Sources slower than SMOOTH_FPS get in-between frames
up to SMOOTH_FPS. 15 is about what the console's decoder can keep up with at 320x240.
'make_movies.py <src> <out> plain' leaves the rate alone.
  The in-betweens come from RIFE (tools/rife, rife-ncnn-vulkan, a neural interpolator that runs
  on the graphics card): it keeps things whole where ffmpeg's minterpolate left a see-through
  ghost on sudden moves (the dog through the window in dm1). Across a hard cut no in-between is
  right, so those slots repeat the nearer source frame. Without RIFE it falls back to minterpolate.

Needs ffmpeg and ffprobe on PATH. Default: ../assets/USA/Movie -> ../movies_out. Files that are
up to date are skipped.
"""
import os, shutil, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, '..', '..', 'assets', 'USA', 'Movie')
OUT = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, '..', '..', 'movies_out')
RATE, CH = 22050, 2
SMOOTH_FPS = 0 if (len(sys.argv) > 3 and sys.argv[3] == 'plain') else 15
MINTERP = 'minterpolate=fps=%d:mi_mode=mci:mc_mode=aobmc:me_mode=bidir:vsbmc=1:scd=fdiff'
RIFE = os.path.join(HERE, '..', '..', 'tools', 'rife', 'rife-ncnn-vulkan-20221029-windows', 'rife-ncnn-vulkan.exe')
CUT_SCORE = 0.15        # scene score of a hard cut (ed1's cuts score 0.16-0.36, dm1's fastest move 0.05)
CUT_DIFF = 40           # of 255
FF = shutil.which('ffmpeg') or os.path.expanduser(r'~\AppData\Local\Microsoft\WinGet\Links\ffmpeg.exe')
FP = shutil.which('ffprobe') or os.path.expanduser(r'~\AppData\Local\Microsoft\WinGet\Links\ffprobe.exe')
# The rates are against the stream's nominal 24 fps: at the real 15 fps, 700k is about 440 kbit/s.
# Measured on dme (the heaviest for the decoder): against 900k this decodes 12% faster for 0.002
# of SSIM, with the encoder's slower, better block decisions making up most of the difference.
# A group of 6 pictures (0.4 s) costs nothing measurable over 15 and gives the player a place to
# rejoin every 0.4 s when a console's decoder falls behind (video.cpp, s_skipToGroup).
VENC = ['-an', '-c:v', 'mpeg1video', '-b:v', '700k', '-maxrate', '1000k', '-bufsize', '900k',
        '-mbd', 'rd', '-trellis', '2', '-cmp', '2', '-subcmp', '2',
        '-bf', '0', '-g', '6', '-r', '24', '-f', 'mpeg1video']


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


def smooth_rife(src, fps, tmp, m1v):
    """RIFE in-betweens from fps to SMOOTH_FPS; returns False when the rates do not fit"""
    if abs(fps * 3 - SMOOTH_FPS * 2) > 0.01: return False       # written for 10 -> 15: two source frames, three out
    fin, fout = os.path.join(tmp, 'in'), os.path.join(tmp, 'out')
    os.mkdir(fin); os.mkdir(fout)
    subprocess.run([FF, '-v', 'error', '-y', '-i', src, os.path.join(fin, '%08d.png')], check=True)
    n = len(os.listdir(fin))
    subprocess.run([RIFE, '-i', fin, '-o', fout, '-m', os.path.join(os.path.dirname(RIFE), 'rife-v4.6'), '-n', str(n * 3 // 2)],
                   check=True, capture_output=True)
    hard = cuts(src)
    for k in range(n * 3 // 2):         # picture k shows source time 2k/3 = i + r/3 (files count from 1)
        i, r = divmod(2 * k, 3)
        if r and i in hard and i + 1 < n:
            shutil.copyfile(os.path.join(fin, '%08d.png' % (i + (1 if r == 1 else 2))), os.path.join(fout, '%08d.png' % (k + 1)))
    subprocess.run([FF, '-v', 'error', '-y', '-framerate', '24', '-i', os.path.join(fout, '%08d.png')] + VENC + [m1v], check=True)
    return True


def convert(src, dst):
    fps = source_fps(src)
    tmp = tempfile.mkdtemp()
    m1v, pcm = os.path.join(tmp, 'v.m1v'), os.path.join(tmp, 'a.raw')
    if SMOOTH_FPS and fps < SMOOTH_FPS - 0.5 and os.path.exists(RIFE) and smooth_rife(src, fps, tmp, m1v):
        fps = float(SMOOTH_FPS)
    elif SMOOTH_FPS and fps < SMOOTH_FPS - 0.5:
        # interpolate to SMOOTH_FPS, then renumber the frames as 24 a second: one picture each
        vf = (MINTERP % SMOOTH_FPS) + ',setpts=N/(24*TB)'
        subprocess.run([FF, '-v', 'error', '-y', '-i', src, '-vf', vf] + VENC + [m1v], check=True)
        fps = float(SMOOTH_FPS)
    else:
        # '-r 24' in front of the input reads the source's frames as 24 a second: one picture each
        subprocess.run([FF, '-v', 'error', '-y', '-r', '24', '-i', src] + VENC + [m1v], check=True)
    subprocess.run([FF, '-v', 'error', '-y', '-i', src, '-vn', '-ac', str(CH), '-ar', str(RATE), '-f', 's16le', pcm], check=True)
    es, au = open(m1v, 'rb').read(), open(pcm, 'rb').read()
    shutil.rmtree(tmp)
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
    print('%s: %d pictures at %.3f fps (%.1f s), video %d KB, %d KB' % (os.path.basename(dst), len(pics), fps, len(pics) / fps, len(es) // 1024, len(out) // 1024))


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
