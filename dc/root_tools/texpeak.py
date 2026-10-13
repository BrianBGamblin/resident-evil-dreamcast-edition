# texpeak.py <log> - replay the [TEX] + / - lines of a trace log: the most video memory the
# live textures held (stored size: sides rounded up to powers of two, 16 bits a texel),
# what they were at that moment, and which code made them.
import re, sys, collections

def pot(v):
    p = 8
    while p < v: p <<= 1
    return p

live = {}; peak = 0; peak_at = 0; peak_set = None; room = ''; n = 0; cur = 0
for line in open(sys.argv[1], errors='replace'):
    n += 1
    m = re.match(r'\[TEX\] \+ (\d+) (\d+)x(\d+) from (\S+)', line)
    if m:
        h = int(m.group(1)); w = int(m.group(2)); hh = int(m.group(3))
        b = pot(w) * pot(hh) * 2
        if h in live: cur -= live[h][0]
        live[h] = (b, '%dx%d' % (w, hh), m.group(4)); cur += b
        if cur > peak: peak = cur; peak_at = n; peak_set = dict(live); peak_room = room
        continue
    m = re.match(r'\[TEX\] - (\d+)', line)
    if m:
        v = live.pop(int(m.group(1)), None)
        if v: cur -= v[0]
        continue
    if line.startswith('[SWEEP]') or 'room_set start' in line: room = line.strip()[:60]
print('peak %d KB at line %d (%s), %d textures' % (peak // 1024, peak_at, peak_room, len(peak_set)))
c = collections.Counter(); kb = collections.Counter()
for b, size, src in peak_set.values(): c[(size, src)] += 1; kb[(size, src)] += b
for k, v in sorted(kb.items(), key=lambda kv: -kv[1]): print('  %5d KB  %2d x %-9s from %s' % (v // 1024, c[k], k[0], k[1]))
