r"""subs_build.py - the disc's subtitle file from Whisper's draft plus the hand corrections.

  python tools\subs_build.py [--install]

  subs\draft.jsonl   tools/subs_transcribe.py's output (every voice clip)
  subs\movies_draft.jsonl  the same for the PC movies' sound (keyed by movie name: ou, ed1...)
  subs\fixes.txt     read-through corrections, one line each, tab-separated:
                       <clip>  <start>  <end>  <text>   replaces ALL of that clip's draft lines
                                                        (several lines for one clip: all kept)
                       <clip>  =  <text>                new words over the draft's timing (whole clip)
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
        elif len(f) >= 3 and f[1].strip() == '=':
            fixes[name] = ('=', f[2].strip())       # new words, the draft's timing
        elif len(f) >= 4:
            fixes.setdefault(name, []).append((float(f[1]), float(f[2]), f[3].strip()))
    return fixes


# Whisper's stock phrases for sound that is not speech (YouTube outros, captions)
INVENTED = re.compile(r'(thanks?|thank you) (you )?for watching|see you in the next video|subscribe|available noises', re.I)
KEEP_CAPS = {'I', 'OK', 'S.T.A.R.S.', 'T-002', 'B.O.W.', 'R&D'}
NAMES = {'chris', 'jill', 'barry', 'wesker', 'rebecca', 'richard', 'brad', 'enrico', 'forest',
         'kenneth', 'joseph', 'umbrella', 'raccoon', 'tyrant', 'brian', 'kyle', 'lisa', 'redfield',
         'valentine', 'burton', 'chambers', 'marini', 'vickers', 'aiken', 'speyer', 'frost', 'god'}


def tidy(t):
    """House style over Whisper's spelling: the team's name, "all right" (as Brian's note),
    sentence case for shouted lines, and only characters the game's font has."""
    first = t[:1]
    t = t.replace('…', '...').replace('—', '-').replace('–', '-')
    t = t.replace('‘', "'").replace('’', "'").replace('“', '"').replace('”', '"')
    t = re.sub(r"\b(STARS|Stars|stars|S\.T\.A\.R\.S|S\.T\.A\.R\.S\.)(?=\W|$)", 'S.T.A.R.S.', t)
    t = re.sub(r"\b[Ss]tar's\b", 'S.T.A.R.S.', t)
    t = re.sub(r'\ba S\.T\.A\.R\.S\.', 'a S.T.A.R.S.', t)
    t = re.sub(r'S\.T\.A\.R\.S\.\.', 'S.T.A.R.S.', t)
    t = re.sub(r'\b([Aa])lright\b', lambda m: m.group(1) + 'll right', t)
    t = re.sub(r'\bKris\b', 'Chris', t)

    def word(m):
        w = m.group(0)
        if w in KEEP_CAPS or len(w) < 2 or not w.isupper():
            return w
        w = w.lower()
        return w.capitalize() if w.strip(".'!?") in NAMES else w
    t = re.sub(r"[A-Za-z][A-Za-z.'&-]*", word, t)
    t = re.sub(r'((?<!S\.T\.A\.R\.S)[.?!]\s+)([a-z])', lambda m: m.group(1) + m.group(2).upper(), t)
    if first.isupper():
        t = t[:1].upper() + t[1:]       # a line that goes on from the last one keeps its small letter
    return t.encode('ascii', 'replace').decode('ascii')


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
    lines = []
    for draft in ('draft.jsonl', 'movies_draft.jsonl'):
        path = os.path.join(SUBS, draft)
        if os.path.exists(path):
            lines += [(draft, l) for l in open(path, encoding='utf-8')]
    for draft, line in lines:
        rec = json.loads(line)
        name, dur = rec['name'], rec['dur']
        # The movies are mostly music, which Whisper fills with invented words ("Thanks for
        # watching!"): a movie's lines are kept only when fixes.txt gives them.
        if draft == 'movies_draft.jsonl' and name not in fixes:
            continue
        if name in fixes:
            if fixes[name] is None:
                continue
            if isinstance(fixes[name], tuple):
                segs = [x for x in rec['segs'] if x['t']] or [{'s': 0.0, 'e': dur}]
                cues = split_long(segs[0]['s'], segs[-1]['e'], tidy(fixes[name][1]))
            else:
                cues = fixes[name]
        else:
            cues = []
            for seg in rec['segs']:
                t = seg['t']
                if not t or CRY.match(t) or seg['ns'] >= 0.6 or INVENTED.search(t):
                    continue
                if (seg['lp'] < -0.8 or seg['ns'] > 0.5) and len(t) < 8:
                    continue        # a doubtful scrap ("You" at the end of a clip)
                if cues and t[:1].islower():
                    s0, e0, t0 = cues[-1]          # the rest of a sentence Whisper broke
                    cues[-1] = (s0, seg['e'], t0 + ' ' + t)
                else:
                    cues.append((seg['s'], seg['e'], t))
        cues = sorted(c for s, e, t in cues for c in split_long(s, e, tidy(t)))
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
