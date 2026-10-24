#!/usr/bin/env python3
"""make_zombie_wesker.py - the Battle Game's Zombie Wesker, built from the PC's own models.

The Saturn's arena 12 loads em1017 for its first zombie (saturn_battle_model_override): the
naked zombie's skeleton and animations under a mesh of Wesker. The asset migrator writes that
file from a Saturn disc; this builds one from the PC's em1001 (the naked zombie) and em1024
(Wesker), for a player who has no Saturn disc.

The result is em1001 - its skeleton, joint offsets and every animation - with Wesker's mesh and
texture in place of the zombie's. Both skeletons have 15 joints but in a different order, and
the zombie is modelled with its arms out sideways (a T) where Wesker's hang down, so each of
Wesker's 15 mesh parts is moved to its zombie joint: re-expressed relative to that joint's
bind position, and for the arms turned a quarter about the shoulder so the zombie's animations,
which start from the T, raise them right. Wesker's skin is turned a dead grey-green.

EMD layout (LoadEntityEMD): a 5-word directory at the end - [1] skeleton (u16 armature
offset, frame base, joint count, frame stride; joint offsets short[3] from +8), [3] mesh
(u32 length, 0, object count, then 7 words per object relative to the object table:
vertices, count, normals, count, triangles, count, 0 - vertices and normals short[4]),
[4] the TIM.

Usage: make_zombie_wesker.py <assets tree with USA/> <output dir: .../SATURN/Enemy>
"""
import os
import struct
import sys

# zombie joint -> Wesker joint, and the arm turn: 0 none, -1 the arm out along -z, +1 along +z
JOINT_MAP = [2, 0, 1, 12, 13, 14, 9, 10, 11, 6, 7, 8, 3, 4, 5]
ARM_TURN = [0, 0, 0, -1, -1, -1, 1, 1, 1, 0, 0, 0, 0, 0, 0]
ARM_ROOT = {-1: (3, 12), 1: (6, 9)}     # the shoulder: zombie joint, Wesker joint


def directory(d):
    end = len(d) & ~3
    return list(struct.unpack_from('<5I', d, end - 0x14))


def skeleton(d, off):
    arm_off, base, count, stride = struct.unpack_from('<4H', d, off)
    offs = [struct.unpack_from('<3h', d, off + 8 + 6 * i) for i in range(count)]
    parent = [-1] * count
    for j in range(count):
        n, at = struct.unpack_from('<2H', d, off + arm_off + 4 * j)
        for k in range(n):
            parent[d[off + arm_off + at + k]] = j
    pos = [None] * count
    for j in range(count):          # parents come first in both files
        p = parent[j]
        base_pos = (0, 0, 0) if p < 0 else pos[p]
        o = (0, 0, 0) if p < 0 else offs[j]   # the root's offset is its height, not a bone
        pos[j] = (base_pos[0] + o[0], base_pos[1] + o[1], base_pos[2] + o[2])
    return pos


def turn(v, side):
    x, y, z = v
    if side < 0:
        return (x, z, -y)           # down (+y) to -z
    if side > 0:
        return (x, -z, y)           # down (+y) to +z
    return v


def clamp16(v):
    return max(-32768, min(32767, int(round(v))))


def build(zombie, wesker):
    zd, wd = directory(zombie), directory(wesker)
    zpos, wpos = skeleton(zombie, zd[1]), skeleton(wesker, wd[1])
    if len(zpos) != 15 or len(wpos) != 15:
        raise SystemExit('expected two 15-joint skeletons')

    mesh = bytearray(wesker[wd[3]:wd[4]])
    count = struct.unpack_from('<I', mesh, 8)[0]
    table = 12
    objs = [list(struct.unpack_from('<7I', mesh, table + 28 * i)) for i in range(count)]
    done = set()
    for zj in range(15):
        wj = JOINT_MAP[zj]
        side = ARM_TURN[zj]
        vtx, nv, nrm, nn = objs[wj][0], objs[wj][1], objs[wj][2], objs[wj][3]
        if (vtx, nrm) in done:
            raise SystemExit('Wesker part %d shares its arrays' % wj)
        done.add((vtx, nrm))
        if side:
            sz, sw = ARM_ROOT[side]
            shoulder_z, shoulder_w = zpos[sz], wpos[sw]
        for i in range(nv):
            p = table + vtx + 8 * i
            v = struct.unpack_from('<3h', mesh, p)
            a = tuple(wpos[wj][k] + v[k] for k in range(3))        # where it sits on Wesker
            if side:
                r = turn(tuple(a[k] - shoulder_w[k] for k in range(3)), side)
                a = tuple(shoulder_z[k] + r[k] for k in range(3))
            struct.pack_into('<3h', mesh, p, *(clamp16(a[k] - zpos[zj][k]) for k in range(3)))
        if side:
            for i in range(nn):
                p = table + nrm + 8 * i
                struct.pack_into('<3h', mesh, p, *turn(struct.unpack_from('<3h', mesh, p), side))
    for zj in range(15):            # the object table in the zombie's joint order
        struct.pack_into('<7I', mesh, table + 28 * zj, *objs[JOINT_MAP[zj]])

    tim = bytearray(wesker[wd[4]:len(wesker) & ~3][:-0x14])
    clut_len = struct.unpack_from('<I', tim, 8)[0]
    for p in range(20, 8 + clut_len, 2):            # dead skin: grey, a little green
        c = struct.unpack_from('<H', tim, p)[0]
        if c & 0x7FFF == 0:
            continue
        r, g, b = c & 31, (c >> 5) & 31, (c >> 10) & 31
        y = (r * 77 + g * 150 + b * 29) >> 8
        r, g, b = (r + 2 * y) // 3 - 1, (g + 2 * y) // 3 + 1, (b + 2 * y) // 3 - 1
        r, g, b = (max(0, min(31, x)) for x in (r, g, b))
        struct.pack_into('<H', tim, p, (c & 0x8000) | (b << 10) | (g << 5) | r)

    out = bytearray(zombie[:zd[3]])
    mesh_off = len(out)
    out += mesh
    while len(out) % 4:
        out.append(0)
    tim_off = len(out)
    out += tim
    while len(out) % 4:
        out.append(0)
    out += struct.pack('<5I', zd[0], zd[1], zd[2], mesh_off, tim_off)
    return bytes(out)


def main():
    enemy = os.path.join(sys.argv[1], 'USA', 'enemy')
    zombie = open(os.path.join(enemy, 'em1001.emd'), 'rb').read()
    wesker = open(os.path.join(enemy, 'em1024.emd'), 'rb').read()
    data = zombie if os.environ.get('ZW_PLAIN') else build(zombie, wesker)   # ZW_PLAIN: the zombie as it is, to compare
    os.makedirs(sys.argv[2], exist_ok=True)
    for name in ('EM1017.EMD', 'EM1117.EMD'):       # the Chris and Jill blocks' file
        open(os.path.join(sys.argv[2], name), 'wb').write(data)
    print('EM1017.EMD / EM1117.EMD: %d bytes' % len(data))


if __name__ == '__main__':
    main()
