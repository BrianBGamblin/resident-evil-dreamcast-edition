# sweep_diff.py - compare the screenshots of two sweeps of the same room list, shot for shot.
#   python tools/sweep_diff.py sweepA2 sweepA3 [threshold]
# Prints the shots that differ most (share of pixels that changed by more than a little) and
# writes runs/<b>_vs_<a>.png: old and new side by side for the worst ones. Characters stand
# still while a sweep is parked in a room, so a large difference is the picture, not the action.
import sys, glob, os, re
import numpy as np
from PIL import Image, ImageDraw

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'runs')
a, b = sys.argv[1], sys.argv[2]
limit = float(sys.argv[3]) if len(sys.argv) > 3 else 1.0
rooms = {}
rf = os.path.join(root, a + '_rooms.txt')
if os.path.exists(rf):
    for line in open(rf):
        m = re.match(r'(\d+) = (.*)', line.strip())
        if m: rooms[int(m.group(1))] = m.group(2)
rows = []
for fa in glob.glob(os.path.join(root, a + '_*.png')):
    m = re.search(r'_(\d+)\.png$', fa)
    if not m: continue
    t = int(m.group(1))
    fb = os.path.join(root, '%s_%d.png' % (b, t))
    if not os.path.exists(fb): continue
    ia = Image.open(fa).convert('RGB'); ib = Image.open(fb).convert('RGB')
    if ia.size != ib.size: ib = ib.resize(ia.size)
    d = np.abs(np.asarray(ia, dtype=np.int16) - np.asarray(ib, dtype=np.int16)).max(axis=2)
    d[:90, :130] = 0            # the memory card's screen (the heartbeat moves)
    d[-40:, :70] = 0            # the emulator's frame counter
    rows.append((100.0 * (d > 24).mean(), t, fa, fb))
rows.sort(reverse=True)
print('%d shots compared' % len(rows))
worst = [r for r in rows if r[0] >= limit]
for share, t, fa, fb in worst[:40]:
    room = next((rooms[k] for k in sorted(rooms, reverse=True) if k <= t), '?')
    print('%6.2f%%  shot %5d  %s' % (share, t, room))
print('%d shots differ by %.1f%% of the picture or more' % (len(worst), limit))
if worst:
    n = min(len(worst), 12)
    sheet = Image.new('RGB', (960, 360 * n))
    for i, (share, t, fa, fb) in enumerate(worst[:n]):
        sheet.paste(Image.open(fa).convert('RGB').resize((480, 360)), (0, i * 360))
        sheet.paste(Image.open(fb).convert('RGB').resize((480, 360)), (480, i * 360))
        ImageDraw.Draw(sheet).text((4, i * 360 + 4), '%d  %.1f%%' % (t, share), fill=(255, 255, 0))
    out = os.path.join(root, '%s_vs_%s.png' % (b, a))
    sheet.save(out); print('wrote', out)
