"""hd_sort.py <sort file in> - the disc order for the SHARP PICTURES files (dc_sharp.cpp).

Each .pvq is placed beside the file it stands in for, at that file's weight in layout_sort.txt
(disc_order.py), so a room still loads from one stretch of the disc: HD/USA/Stage1/RC1060.pvq
next to USA/Stage1/RC1060.pak, HD/USA/Objspr/OSP00060.pvq next to its .pak, a model's
HD/USA/Enemy/EM1010_M0.pvq next to its .EMD, a page kept in a room file next to that .RDT.
Prints mkisofs -sort lines.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..', 'cd_root'))
PREFIX = '../cd_root/'


def main():
    hd = {}
    base = os.path.join(ROOT, 'HD')
    for folder, _, files in os.walk(base):
        for f in files:
            rel = os.path.relpath(os.path.join(folder, f), ROOT).replace(os.sep, '/')
            stem = rel[3:-4].upper()                          # USA/STAGE1/RC1060, USA/ENEMY/EM1010_M0
            key = re.sub(r'_M\d$', '', stem)                  # a model's palettes / a room file's pages
            hd.setdefault(key, []).append(rel)
    placed = set()
    for line in open(sys.argv[1]):
        parts = line.split()
        if len(parts) != 2 or not parts[0].startswith(PREFIX):
            continue
        rel = parts[0][len(PREFIX):]
        stem = os.path.splitext(rel)[0].upper()
        for f in sorted(hd.get(stem, [])):
            print('%s%s %s' % (PREFIX, f, parts[1]))
        placed.add(stem)
    # The files no test run opened (most models, many doors): each still goes beside its .pvq files,
    # behind everything the runs ordered (weights under theirs, above the unlisted files' 0).
    weight = 1000
    for folder, _, files in os.walk(ROOT):
        for f in sorted(files):
            rel = os.path.relpath(os.path.join(folder, f), ROOT).replace(os.sep, '/')
            stem = os.path.splitext(rel)[0].upper()
            if rel.startswith('HD/') or stem in placed or stem not in hd:
                continue
            print('%s%s %d' % (PREFIX, rel, weight))
            for h in sorted(hd[stem]):
                print('%s%s %d' % (PREFIX, h, weight))
            weight -= 1
            if weight <= 1:
                return


if __name__ == '__main__':
    main()
