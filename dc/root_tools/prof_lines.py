# prof_lines.py - where inside one function the sampling profiler found the program counter,
# by source line.   python tools/prof_lines.py runs/x.stdout.log "FlushTmdObjects()" 140 168
# The last two numbers are the window in P lines (one a second of the game thread), as in
# dc\prof_report.ps1. Needs the build that made the log still in port\build\dc.
import collections, os, re, subprocess, sys

BIN = r'C:\DreamSDK\opt\toolchains\dc\sh-elf\bin'
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
elf = os.path.join(root, 'port', 'build', 'dc', 're1.elf')
log, func = sys.argv[1], sys.argv[2]
first = int(sys.argv[3]) if len(sys.argv) > 3 else 0
last = int(sys.argv[4]) if len(sys.argv) > 4 else 10 ** 9

nm = subprocess.run([os.path.join(BIN, 'sh-elf-nm.exe'), '-n', '-C', elf], capture_output=True, text=True).stdout.splitlines()
syms = [(int(l[:8], 16), l[11:]) for l in nm if re.match(r'^[0-9a-f]{8} [tTwW] ', l)]
lo = [a for a, n in syms if n.startswith(func)][0]
hi = min(a for a, n in syms if a > lo)
lines = [l for l in open(log, errors='ignore') if l.startswith('P ')]
hits = collections.Counter()
total = 0
for l in lines[first:last]:
    for rec in l.split()[1:]:
        pc = int(re.sub(r'[^0-9a-fA-F]', '', rec.split(':')[0]) or '0', 16)
        total += 1
        if lo <= pc < hi:
            hits[pc] += 1
addrs = ['%x' % a for a in hits]
out = subprocess.run([os.path.join(BIN, 'sh-elf-addr2line.exe'), '-e', elf] + addrs, capture_output=True, text=True).stdout.splitlines()
by_line = collections.Counter()
for a, o in zip(hits, out):
    by_line[os.path.basename(o.replace('\\', '/')).split(' ')[0]] += hits[a]
print('%d samples in the window, %d in %s' % (total, sum(hits.values()), func))
for k, v in by_line.most_common(36):
    print('%5.1f%%  %s' % (100.0 * v / total, k))
