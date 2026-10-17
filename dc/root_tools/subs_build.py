r"""subs_build.py - the disc's subtitle file from Whisper's draft plus the hand corrections.

  python tools\subs_build.py [--install]

  subs\draft.jsonl   tools/subs_transcribe.py's output (every voice clip)
  subs\fixes.txt     read-through corrections, one line each, tab-separated:
                       <clip>  <start>  <end>  <text>   replaces ALL of that clip's draft lines
                                                        (several lines for one clip: all kept)
                       <clip>  -                        drop the clip (a scream, a breath)
  -> subs\subtitles.txt, and with --install cd_root\USA\Voice\subs.txt (dc_subtitles.cpp reads it).

Draft lines that are only a cry ("Aaah!", "Ugh") are dropped; each line stays up at least
1.2 s and until 0.4 s after it was said (never into the next one). The text is the game's,
so subs\ and cd_root\ stay out of the source tree.
"""
import json
import os
import re
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SUBS = os.path.join(ROOT, 'subs')
CRY = re.compile(r"^[\W_]*(a+h*|a*h+|u+g*h+|o+h+|h+m+|u+h+|e+h+|g+a+h+|n+o+|w+a+h+|hah|huh|ha)[\W_]*$", re.I)


def load_fixes():
    fixes = {}
    path = os.path.join(SUBS, 'fixes.txt')
    if not os.path.exists(path):
        return fixes
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        if not line.strip() or line.startswith('#'):
            continue
        f = line.split('\t')
        name = f[0].strip().lower()
        if len(f) >= 2 and f[1].strip() == '-':
            fixes[name] = None
        elif len(f) >= 4:
            fixes.setdefault(name, []).append((float(f[1]), float(f[2]), f[3].strip()))
    return fixes


def split_long(s, e, t, most=76):
    """A line longer than two screen rows becomes several, cut at sentence ends, the time
    shared by length (Whisper times segments, not sentences)."""
    if len(t) <= most:
        return [(s, e, t)]
    parts = re.split(r'(?<=[.?!])\s+', t)
    chunks, cur = [], ''
    for p in parts:
        if cur and len(cur) + 1 + len(p) > most:
            chunks.append(cur); cur = p
        else:
            cur = (cur + ' ' + p).strip()
    if cur:
        chunks.append(cur)
    total = sum(len(c) for c in chunks)
    out, at = [], s
    for c in chunks:
        d = (e - s) * len(c) / total
        out.append((round(at, 2), round(at + d, 2), c))
        at += d
    return out


def main():
    fixes = load_fixes()
    out = []
    for line in open(os.path.join(SUBS, 'draft.jsonl'), encoding='utf-8'):
        rec = json.loads(line)
        name, dur = rec['name'], rec['dur']
        if name in fixes:
            if fixes[name] is None:
                continue
            cues = fixes[name]
        else:
            cues = [(s['s'], s['e'], s['t']) for s in rec['segs']
                    if s['t'] and not CRY.match(s['t']) and s['ns'] < 0.6]
        cues = sorted(c for s, e, t in cues for c in split_long(s, e, t))
        for i, (s, e, t) in enumerate(cues):
            nxt = cues[i + 1][0] if i + 1 < len(cues) else dur + 1.0
            e = max(e + 0.4, s + 1.2)
            e = min(e, nxt) if nxt > s else e
            out.append(f'{name}\t{s:.2f}\t{e:.2f}\t{t}')
    dst = os.path.join(SUBS, 'subtitles.txt')
    with open(dst, 'w', encoding='ascii', errors='replace', newline='\n') as f:
        f.write('# clip\tstart\tend\ttext   (tools/subs_build.py; "|" breaks a line)\n')
        f.write('\n'.join(out) + '\n')
    print(f'{len(out)} lines -> {dst}')
    if '--install' in sys.argv:
        inst = os.path.join(ROOT, 'cd_root', 'USA', 'Voice', 'subs.txt')
        shutil.copyfile(dst, inst)
        print('installed', inst)


if __name__ == '__main__':
    main()
