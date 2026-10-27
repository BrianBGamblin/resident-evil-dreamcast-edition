"""disc_order.py - lay the disc out in the order the game uses its files.

    python dc/disc_order.py ../runs/a.stdout.log ../runs/b.stdout.log ...

Reads the file opens from test-run logs (a -CdLog build prints every open as an OPEN line), in
the order given, and writes dc/layout_sort.txt for mkisofs -sort (make_disc.sh uses it when it
exists). Adapted from the tool chest's disc_order.py.

  1. files the runs opened, in first-use order: the small ones first and packed together, the
     large streamed ones (movies, long sounds) after them;
  2. then every stage folder's room files grouped by room (ROOM<s><rr>*.RDT with its
     RC<s><rr>*.PAK backgrounds), so a room nobody recorded still loads from one stretch;
  3. files in neither group keep mkisofs's own order behind all of these.

A drive command costs a seek unless it continues where the last one ended, so a room that
loads thirty small files scattered over the disc waits thirty seeks.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..', 'cd_root'))
PREFIX = '../cd_root/'          # how make_disc.sh names the disc folder to mkisofs
BIG = 1024 * 1024


def main():
    actual = {}
    for folder, _, files in os.walk(ROOT):
        for name in files:
            full = os.path.join(folder, name)
            rel = os.path.relpath(full, ROOT).replace('\\', '/')
            actual[rel.lower()] = (rel, os.path.getsize(full))

    order, seen, unknown = [], set(), 0
    for log in sys.argv[1:]:
        for line in open(log, encoding='latin1'):
            m = re.match(r'^OPEN \d+ \d+ (.+?)(?: @\d+)?$', line.rstrip())
            if not m:
                continue
            key = m.group(1).lstrip('/').lower()
            if key.startswith('cd/'):
                key = key[3:]
            if key in seen:
                continue
            seen.add(key)
            if key in actual:
                order.append(key)
            else:
                unknown += 1
    small = [k for k in order if actual[k][1] < BIG]
    big = [k for k in order if actual[k][1] >= BIG]

    # stage folders, room by room
    rooms = []
    for key in sorted(actual):
        if key in seen:
            continue
        m = re.match(r'^(?:usa|dc)/stage(\w)/(?:room|rc)(\w)(\w\w)', key)
        if m:
            rooms.append(((key.split('/')[0], m.group(1), m.group(3)), key))
    rooms.sort()
    grouped = [key for _, key in rooms]

    out = os.path.join(HERE, 'layout_sort.txt')
    weight = 1900000
    with open(out, 'w', newline='\n') as f:
        for key in small + big + grouped:
            f.write('%s%s %d\n' % (PREFIX, actual[key][0], weight))
            weight -= 1
    print('%d files in use order (%d small, %d large), %d room files grouped, %d opens of files not on the disc -> %s'
          % (len(order), len(small), len(big), len(grouped), unknown, out))


if __name__ == '__main__':
    main()
