"""disc_index.py - fill in the disc's file index (dcindex.bin) after mkisofs has laid the disc out.

    python dc/disc_index.py ../disc_out/re1.iso

make_disc.sh puts a placeholder dcindex.bin of the right size in the disc's root; this reads
the finished image's (Joliet) directory tree and writes into the placeholder, in place, one
entry per file and per directory: two hashes of its lower-cased path, its first sector and its
size. The game reads the index once at start-up (kos_fs_iso9660.c, dc_index_load) and from
then on knows where everything is without reading a directory: on a console every first open
of a file otherwise sends the drive to the directory area at the start of the disc and back.

The hashes must match dc_path_hash() in kos_fs_iso9660.c.
"""
import struct
import sys

SECTOR = 2048
NAME = 'dcindex.bin'


def path_hash(path, is_dir):
    a = 2166136261 ^ is_dir
    b = (5381 + is_dir) & 0xFFFFFFFF
    for c in path.lower().encode('ascii'):
        a = ((a ^ c) * 16777619) & 0xFFFFFFFF
        b = (b * 33 + c) & 0xFFFFFFFF
    return (a or 1), b


def main():
    iso = sys.argv[1]
    with open(iso, 'r+b') as f:
        # The image is the disc's second session: its first sector has a number of its own,
        # which every extent in it includes. Sector 16 of the image holds the first descriptor.
        f.seek(16 * SECTOR)
        root = None
        index = 16
        while True:
            f.seek(index * SECTOR)
            vd = f.read(SECTOR)
            if vd[0] == 255 or vd[1:6] != b'CD001':
                break
            if vd[0] == 2 and vd[88:91] in (b'%/@', b'%/C', b'%/E'):
                root = vd[156:190]
            index += 1
        if root is None:
            sys.exit('no Joliet tree in ' + iso)
        root_lba = struct.unpack_from('<I', root, 2)[0]
        # the root directory's own record points at itself: its sector minus where it sits in
        # the image is the session's first sector
        base = None
        for guess in range(root_lba, max(root_lba - 8000, -1), -1):
            f.seek((root_lba - guess) * SECTOR)
            rec = f.read(34)
            if len(rec) == 34 and rec[0] >= 34 and struct.unpack_from('<I', rec, 2)[0] == root_lba and rec[32] == 1 and rec[33] == 0:
                base = guess
                break
        if base is None:
            sys.exit('cannot find the session start')

        entries = {}
        target = None

        def walk(lba, size, path):
            nonlocal target
            f.seek((lba - base) * SECTOR)
            data = f.read(size)
            i = 0
            while i < len(data):
                length = data[i]
                if length == 0:
                    i = (i // SECTOR + 1) * SECTOR
                    continue
                rec = data[i:i + length]
                i += length
                name_len = rec[32]
                raw = rec[33:33 + name_len]
                if raw in (b'\x00', b'\x01'):
                    continue
                name = raw.decode('utf-16-be').split(';')[0]
                extent, fsize = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0]
                is_dir = 1 if rec[25] & 2 else 0
                full = path + name
                key = path_hash(full, is_dir)
                if key in entries:
                    sys.exit('hash collision: ' + full)
                entries[key] = (extent, fsize)
                if is_dir:
                    walk(extent, fsize, full + '/')
                elif full.lower() == NAME:
                    target = (extent, fsize)

        walk(root_lba, struct.unpack_from('<I', root, 10)[0], '')
        if target is None:
            sys.exit(NAME + ' is not on the disc')
        blob = struct.pack('<4sIII', b'DCIX', 1, len(entries), base)
        for (h1, h2), (extent, fsize) in sorted(entries.items()):
            blob += struct.pack('<IIII', h1, h2, extent, fsize)
        if len(blob) > target[1]:
            sys.exit('%s is too small: %d bytes for %d entries' % (NAME, target[1], len(entries)))
        f.seek((target[0] - base) * SECTOR)
        f.write(blob)
        print('disc index: %d entries, %d bytes at sector %d (session starts at %d)' % (len(entries), len(blob), target[0], base))


if __name__ == '__main__':
    main()
