#!/usr/bin/env python3
"""make_battle_arenas.py - the Battle Game's 15 arena rooms, built from the campaign's own rooms.

The Saturn's Battle Game (src/game/saturn/SaturnBattle.*) runs through 15 arena RDTs,
STAGE8/ROOM8010..80F0, and the asset migrator's Saturn tab writes them from a Saturn disc.
This builds the same 15 files from the PC rooms instead, for a player who has no Saturn disc.

Every arena is a copy of one campaign room (SATURN_VERSION_ANALYSIS.md 4.0: the cameras of all
15 match a campaign room's, and the game carries the table, kArenaCampaignRoom). What the
Saturn changed is the room's script: a fight arena spawns its enemies and nothing else, a rest
room has the item box and a door to the next arena. The enemies here are the campaign room's
own enemy_set records - the room's native creatures, so its sound banks have their sounds. The
Saturn's own arena 5 record (a Yawn, behaviour 2, death flag 0x18, at x 0x2AF8 z 0x2710, 4g)
is byte for byte the campaign ROOM2100's, which is the reason to expect the others did the same.
The one exception is arena 8, Plant 42's room, whose fight is run by room events: the Battle
Game is given Hunters there instead (the PC's own records from ROOM3090, moved into the room).

Each output RDT is the campaign RDT with:
  * a new initialization script (header +0x60) appended at the end of the file,
  * an empty per-frame script (+0x64), so none of the campaign's story events run.
Everything else - cameras, collision, lights, models, messages - is the campaign room's.

Usage: make_battle_arenas.py <assets tree with USA/> <output dir: .../SATURN/Stage8>
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mine_room_scd import CMDS

OP_DOOR, OP_ACTION, OP_ENEMY, OP_OMODEL = 0x0C, 0x0D, 0x1B, 0x1F

# kArenaCampaignRoom (SaturnBattle.cpp): (0-based stage, room) per arena 1..15
ARENA_ROOM = [None,
              (0, 0x00), (0, 0x03), (2, 0x02), (0, 0x17), (1, 0x10),
              (0, 0x00), (3, 0x04), (3, 0x0C), (2, 0x09), (2, 0x0C), (2, 0x0E),
              (4, 0x09), (4, 0x0F), (4, 0x10), (4, 0x13)]
# kArenaSpawn (SaturnBattle.cpp): facing, x, z per arena 1..15
ARENA_SPAWN = [None,
               (992, 3800, 7400), (0, 3000, 3000), (1024, 23200, 29200), (1024, 2900, 10600),
               (0, 6100, 3600), (3072, 3800, 2700), (0, 12000, 13000), (0, 2500, 11000),
               (0, 4100, 26800), (1024, 10800, 13000), (3072, 4600, 2500), (1024, 3600, 2700),
               (1024, 12600, 20560), (1024, 22000, 16500), (1024, 4700, 25500)]
REST_ROOMS = (1, 6, 11)

# Which enemy types each fight arena takes from its room, and how many at most.
# 0x00/0x01 zombies, 0x02 Cerberus, 0x03 web spinner, 0x04 Black Tiger, 0x05 crow, 0x06 Hunter,
# 0x09 Chimera, 0x0C Tyrant, 0x0D Yawn.
ARENA_ENEMIES = {
    2: ((0x00,), 3), 3: ((0x02,), 3), 4: ((0x05,), 6), 5: ((0x0D,), 1),
    7: ((0x03,), 2), 9: ((0x06,), 2), 10: ((0x04,), 1), 12: ((0x01,), 4),
    13: ((0x09,), 3), 14: ((0x09,), 3), 15: ((0x0C,), 1),
}
# Arena 8: Hunters, the records of ROOM3090, set down at these points of Plant 42's room.
ARENA8_SOURCE = (2, 0x09)
ARENA8_POINTS = ((0x0800, 6000, 6500), (0x0C00, 9500, 9000))


def rdt_path(tree, stage, room):
    return os.path.join(tree, 'Stage%d' % (stage + 1), 'ROOM%d%02X0.RDT' % (stage + 1, room))


def commands(data):
    """Every command of the init script: (opcode, args bytes), in order, flattening the ifs."""
    p = struct.unpack_from('<I', data, 0x60)[0]
    out = []
    while True:
        size = struct.unpack_from('<H', data, p)[0]
        if size == 0:
            return out
        q, end = p + 2, p + size
        while q < end:
            op = data[q]
            name, width, _ = CMDS.get(op, ('??', None, ''))
            if width is None or op == 0x00:
                break
            out.append((op, bytes(data[q + 1:q + 1 + width])))
            q += 1 + width
        p = end


def pick_enemies(cmds, types, limit):
    """The room's enemy records of those types, one per slot, awake and in the room."""
    seen, picked = set(), []
    for op, a in cmds:
        if op != OP_ENEMY or a[0] not in types:
            continue
        x, z, slot = struct.unpack_from('<H', a, 11)[0], struct.unpack_from('<H', a, 15)[0], a[17]
        if slot in seen or (a[1] & 0x80) or x == 30000 or z == 30000:
            continue        # a second branch for the same slot, a parked or hidden spawn
        seen.add(slot)
        picked.append(bytearray(a))
        if len(picked) == limit:
            break
    return picked


def build_script(cmds):
    body = bytearray()
    for op, a in cmds:
        body.append(op)
        body += a
    body.append(0x00)                       # block_end
    if len(body) % 2:
        body.append(0x00)
    return struct.pack('<H', len(body) + 2) + body + b'\0\0'


def arena_script(tree, arena, data):
    cmds = commands(data)
    out = []
    if arena in REST_ROOMS:
        door = next(bytearray(a) for op, a in cmds if op == OP_DOOR)
        box = next(bytes(a) for op, a in cmds if op == OP_ACTION and a[9] == 0x08)
        face, x, z = ARENA_SPAWN[arena + 1]
        door[0] = 0                         # slot
        door[12] = 0                        # the arrival camera: the next room's zones correct it
        door[13] = 0                        # not locked
        door[14] = arena + 1                # the next arena, same stage
        struct.pack_into('<HhHh', door, 15, x, 0, z, face)
        door[23] = 0                        # no key
        out = [(OP_DOOR, bytes(door)), (OP_ACTION, box)]
        return out
    if arena == 8:
        src = open(rdt_path(tree, *ARENA8_SOURCE), 'rb').read()
        hunters = pick_enemies(commands(src), (0x06,), len(ARENA8_POINTS))
        for rec, (face, x, z) in zip(hunters, ARENA8_POINTS):
            struct.pack_into('<H', rec, 7, face)
            struct.pack_into('<HhH', rec, 11, x, 0, z)
        enemies = hunters
    else:
        types, limit = ARENA_ENEMIES[arena]
        enemies = pick_enemies(cmds, types, limit)
    if not enemies:
        raise SystemExit('arena %d: no enemies found in its room' % arena)
    for n, rec in enumerate(enemies):
        rec[17] = n                         # slots 0..n-1 (arena 12's slot 0 is Zombie Wesker)
        rec[1] &= 0x3F                      # awake, not handed to a room script
        out.append((OP_ENEMY, bytes(rec)))
    # The room's object models stay where the campaign puts them first.
    seen = set()
    for op, a in cmds:
        if op == OP_OMODEL and a[0] not in seen:
            seen.add(a[0])
            out.append((op, a))
    return out


def main():
    tree = os.path.join(sys.argv[1], 'USA')
    outdir = sys.argv[2]
    os.makedirs(outdir, exist_ok=True)
    for arena in range(1, 16):
        stage, room = ARENA_ROOM[arena]
        data = bytearray(open(rdt_path(tree, stage, room), 'rb').read())
        script = build_script(arena_script(tree, arena, data))
        # In the place of the campaign's own start-up script, which always has room for it: the
        # file's tail cannot take it, because the room load reuses everything from the sound
        # data (header +0x90) on as its next load buffer (RoomInit.cpp, room_set).
        init, frame = struct.unpack_from('<II', data, 0x60)
        if frame <= init or len(script) > frame - init:
            raise SystemExit('arena %d: the new script (%d bytes) does not fit in %d' % (arena, len(script), frame - init))
        data[init:frame] = script + bytes(frame - init - len(script))
        # the per-frame script: the script's own closing zero, so it is empty
        struct.pack_into('<I', data, 0x64, init + len(script) - 2)
        name = 'ROOM80%X0.RDT' % arena
        open(os.path.join(outdir, name), 'wb').write(data)
        enemies = sum(1 for op, a in commands(data) if op == OP_ENEMY)
        print('%s  from ROOM%d%02X0  %d enemies' % (name, stage + 1, room, enemies))


if __name__ == '__main__':
    main()
