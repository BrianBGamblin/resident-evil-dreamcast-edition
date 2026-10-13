# texdup.py <log> - from the [TEX] + ... hash lines: at each [MEM] line, how much video memory
# is held by textures whose content another live texture already holds.
import re, sys, collections
def pot(v):
    p = 8
    while p < v: p <<= 1
    return p
live = {}; worst = (0, None)
for line in open(sys.argv[1], errors='replace'):
    m = re.match(r'\[TEX\] \+ (\d+) (\d+)x(\d+) from (\S+) hash (\S+)', line)
    if m:
        live[int(m.group(1))] = (pot(int(m.group(2))) * pot(int(m.group(3))) * 2, m.group(2) + 'x' + m.group(3), m.group(4), m.group(5)); continue
    m = re.match(r'\[TEX\] - (\d+)', line)
    if m: live.pop(int(m.group(1)), None); continue
    if line.startswith('[MEM]'):
        c = collections.Counter(v[3] for v in live.values())
        dup = sum(v[0] for v in live.values()) - sum(next(x[0] for x in live.values() if x[3] == h) for h in c)
        tot = sum(v[0] for v in live.values())
        if dup > worst[0]: worst = (dup, dict(live), tot)
print('most duplicated: %d KB of %d KB live' % (worst[0] // 1024, worst[2] // 1024))
c = collections.defaultdict(list)
for v in worst[1].values(): c[v[3]].append(v)
for h, vs in sorted(c.items(), key=lambda kv: -kv[1][0][0] * (len(kv[1]) - 1)):
    if len(vs) > 1: print('  %d x %s (%d KB each) hash %s makers %s' % (len(vs), vs[0][1], vs[0][0] // 1024, h, sorted(set(v[2] for v in vs))))
