#!/usr/bin/env python3
"""delta.py - a file of ours that is built on files of the game, kept as only what is ours.

    delta.py make  <game tree> <result file> <out.delta> <source> [<source> ...]
    delta.py apply <game tree> <in.delta> <result file>

Some files on the disc are made from the game's own: the Lost Brothers stand on Barry's skeleton
and animations, their note is set in the game's own letters. Such a file cannot be given away
whole. A delta holds the bytes that are not in the game's files, and for everything else only
"copy this many bytes from there" - so it is useless without the game, and with the game it
gives back the file exactly.

<source> is a path inside the game tree (USA/Enemy/EM1022.EMD). apply checks each source it
needs against the checksum taken when the delta was made, and the result against its own, so a
different release of the game is refused with a clear message instead of making a broken file.

Layout (little endian): 'RE1D1\\n', u32 source count, then per source: u16 name length, the name
(UTF-8, forward slashes), 20 bytes SHA-1. u32 result length, 20 bytes SHA-1 of the result. Then
operations until 'E': 'C' u8 source, u32 offset, u32 length | 'D' u32 length, the bytes.
"""
import hashlib
import os
import struct
import sys

MAGIC = b'RE1D1\n'
BLOCK = 12          # a run this long found in a source is copied from it


def find_file(tree, name):
    """The game's file, whatever the case of its folders and name (Voice / voice, .EMD / .emd)."""
    path = tree
    for part in name.split('/'):
        hit = None
        for entry in os.listdir(path):
            if entry.lower() == part.lower():
                hit = entry
                break
        if hit is None:
            raise SystemExit('not in the game tree: %s (looked in %s)' % (name, path))
        path = os.path.join(path, hit)
    return path


def make(tree, result_path, out_path, names):
    result = open(result_path, 'rb').read()
    sources = [open(find_file(tree, n), 'rb').read() for n in names]
    index = {}
    for si, data in enumerate(sources):
        for off in range(0, len(data) - BLOCK + 1):
            index.setdefault(data[off:off + BLOCK], (si, off))     # the first place is enough
    ops, literal, pos, used = [], bytearray(), 0, set()
    while pos < len(result):
        hit = index.get(result[pos:pos + BLOCK]) if pos + BLOCK <= len(result) else None
        if hit is None:
            literal.append(result[pos])
            pos += 1
            continue
        si, off = hit
        data, n = sources[si], BLOCK
        while pos + n < len(result) and off + n < len(data) and result[pos + n] == data[off + n]:
            n += 1
        if literal:
            ops.append(('D', bytes(literal)))
            literal = bytearray()
        ops.append(('C', si, off, n))
        used.add(si)
        pos += n
    if literal:
        ops.append(('D', bytes(literal)))
    keep = sorted(used)                                             # only the sources it copies from
    renumber = {si: i for i, si in enumerate(keep)}
    with open(out_path, 'wb') as f:
        f.write(MAGIC)
        f.write(struct.pack('<I', len(keep)))
        for si in keep:
            name = names[si].replace('\\', '/').encode('utf-8')
            f.write(struct.pack('<H', len(name)) + name + hashlib.sha1(sources[si]).digest())
        f.write(struct.pack('<I', len(result)) + hashlib.sha1(result).digest())
        ours = 0
        for op in ops:
            if op[0] == 'C':
                f.write(b'C' + struct.pack('<BII', renumber[op[1]], op[2], op[3]))
            else:
                f.write(b'D' + struct.pack('<I', len(op[1])) + op[1])
                ours += len(op[1])
        f.write(b'E')
    print('%s: %d bytes, %d of them ours (%d%%), the rest copied from %s' % (
        os.path.basename(result_path), len(result), ours, ours * 100 // max(1, len(result)),
        ', '.join(names[si] for si in keep) or 'nothing'))


def apply(tree, delta_path, result_path):
    f = open(delta_path, 'rb')
    if f.read(len(MAGIC)) != MAGIC:
        raise SystemExit('%s is not a delta' % delta_path)
    sources = []
    for _ in range(struct.unpack('<I', f.read(4))[0]):
        name = f.read(struct.unpack('<H', f.read(2))[0]).decode('utf-8')
        want = f.read(20)
        data = open(find_file(tree, name), 'rb').read()
        if hashlib.sha1(data).digest() != want:
            raise SystemExit('%s is not the file this was made from (another release of the game?): '
                             '%s cannot be made' % (name, os.path.basename(result_path)))
        sources.append(data)
    length, want = struct.unpack('<I', f.read(4))[0], f.read(20)
    out = bytearray()
    while True:
        op = f.read(1)
        if op == b'C':
            si, off, n = struct.unpack('<BII', f.read(9))
            out += sources[si][off:off + n]
        elif op == b'D':
            out += f.read(struct.unpack('<I', f.read(4))[0])
        elif op == b'E':
            break
        else:
            raise SystemExit('%s is damaged' % delta_path)
    if len(out) != length or hashlib.sha1(out).digest() != want:
        raise SystemExit('%s did not come out right from %s' % (os.path.basename(result_path), delta_path))
    os.makedirs(os.path.dirname(os.path.abspath(result_path)), exist_ok=True)
    open(result_path, 'wb').write(out)


if __name__ == '__main__':
    if len(sys.argv) >= 6 and sys.argv[1] == 'make':
        make(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5:])
    elif len(sys.argv) == 5 and sys.argv[1] == 'apply':
        apply(sys.argv[2], sys.argv[3], sys.argv[4])
    else:
        raise SystemExit(__doc__)
