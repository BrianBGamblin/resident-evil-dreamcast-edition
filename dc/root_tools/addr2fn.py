# addr2fn.py <elf> <hex address>... - the function each code address lies in (sh-elf-nm).
import bisect, subprocess, sys
NM = r'C:\DreamSDK\opt\toolchains\dc\sh-elf\bin\sh-elf-nm.exe'
out = subprocess.run([NM, '-n', '-C', sys.argv[1]], capture_output=True, text=True).stdout
syms = []
for l in out.splitlines():
    p = l.split(None, 2)
    if len(p) == 3 and p[1] in 'tTwW':
        try: syms.append((int(p[0], 16), p[2]))
        except ValueError: pass
addrs = [a for a, _ in syms]
for a in sys.argv[2:]:
    v = int(a, 16)
    i = bisect.bisect_right(addrs, v) - 1
    print('%s  %s +0x%x' % (a, syms[i][1], v - syms[i][0]))
