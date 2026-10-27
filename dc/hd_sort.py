"""hd_sort.py <layout_sort.txt> - the disc order with the SHARP PICTURES files (dc_sharp.cpp) in it.

Prints the whole mkisofs -sort list: layout_sort.txt's files (disc_order.py) in their order, and
each group's .pvq files as one stretch right behind that group's last file - a room's backgrounds
(RC<s><rr>*), a room's cut-out pages (OSP0<s><rr>*), a room file's own pages, a model's or a
door's skins. The game reads a group's sharp files together (dc_sharp_cache_pages reads a room's
pages after all its paks), so a load still goes one way along the disc; side by side with their
originals, file by file, the drive went back and forth for every camera.

Weights are layout_sort.txt's times 64: a group's .pvq files take the 63 below its last file.
Files the runs never opened (most models, many doors) follow, each with its skins, under them all.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..', 'cd_root'))
PREFIX = '../cd_root/'


def group_of(stem):
    """The group a file belongs to: a room's backgrounds or pages share all but the camera digit."""
    m = re.match(r'(.*/RC[0-9A-F]{3})[0-9A-F]$', stem) or re.match(r'(.*/OSP0[0-9A-F]{3})[0-9A-F]$', stem)
    return m.group(1) if m else stem


def main():
    hd = {}
    for folder, _, files in os.walk(os.path.join(ROOT, 'HD')):
        for f in sorted(files):
            rel = os.path.relpath(os.path.join(folder, f), ROOT).replace(os.sep, '/')
            # USA/STAGE1/RC1060, USA/ENEMY/EM1010_M0 (a skin), USA/DATA/STATUS_O0 (a picture in a file)
            stem = re.sub(r'_[MO][0-9A-F]+$', '', rel[3:-4].upper())
            hd.setdefault(group_of(stem), []).append(rel)

    lines = []
    for line in open(sys.argv[1]):
        parts = line.split()
        if len(parts) == 2 and parts[0].startswith(PREFIX):
            lines.append((parts[0], int(parts[1])))
    # the last (lowest weight) file of each group in the layout, which its .pvq files follow
    last = {}
    for path, w in lines:
        g = group_of(os.path.splitext(path[len(PREFIX):])[0].upper())
        if g in hd:
            last[g] = path
    placed = set()
    for path, w in lines:
        print('%s %d' % (path, w * 64))
        g = group_of(os.path.splitext(path[len(PREFIX):])[0].upper())
        if last.get(g) == path:
            for i, f in enumerate(hd[g][:63]):
                print('%s%s %d' % (PREFIX, f, w * 64 - 1 - i))
            placed.add(g)
    # files no test run opened: each beside its .pvq files, below everything the runs ordered
    weight = 63 * 1000
    for folder, _, files in os.walk(ROOT):
        for f in sorted(files):
            rel = os.path.relpath(os.path.join(folder, f), ROOT).replace(os.sep, '/')
            if rel.startswith('HD/'):
                continue
            g = group_of(os.path.splitext(rel)[0].upper())
            if g not in hd or g in placed:
                continue
            print('%s%s %d' % (PREFIX, rel, weight))
            for i, h in enumerate(hd[g][:62]):
                print('%s%s %d' % (PREFIX, h, weight - 1 - i))
            placed.add(g)
            weight -= 63
            if weight <= 63:
                return


if __name__ == '__main__':
    main()
