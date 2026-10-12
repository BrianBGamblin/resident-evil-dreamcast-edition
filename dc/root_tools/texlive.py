import re,sys,collections
live={}; ctx=''; n=0; titles=0
for line in open(sys.argv[1],errors='replace'):
    n+=1
    m=re.match(r'\[TEX\] \+ (\d+) (\d+x\d+) from (\S+)',line)
    if m: live[int(m.group(1))]=(m.group(2),m.group(3),n,ctx,titles); continue
    m=re.match(r'\[TEX\] - (\d+)',line)
    if m: live.pop(int(m.group(1)),None); continue
    if 'Evil01' in line:
        titles+=1
        c=collections.Counter((v[1],v[0],v[4]) for v in live.values())
        print('== title',titles,'line',n,'live',len(live))
        for k,v in sorted(c.items(), key=lambda kv:(kv[0][2],kv[0][0])): print('   born in cycle',k[2],k[0],k[1],'x',v)
    if not line.startswith(('[AUDIO]','[BINS]','[WORK]','[MEM]','[assets]')): ctx=line.strip()[:70]
print('== survivors at end')
for h,v in sorted(live.items(), key=lambda kv:kv[1][2]): print(h,v)
