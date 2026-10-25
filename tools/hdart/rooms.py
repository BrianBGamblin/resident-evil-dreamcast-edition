"""rooms.py - the room facts the sharp-picture builder needs, read from the game's own files.

A camera's background is StageN/RC<stage><room hex><cam>.pak (a 320x240 16-bit TIM); its cut-out
page is Objspr/OSP0<stage><room decimal, 2 digits><cam>.pak (an 8-bit TIM, 256 or 128 square),
and the room file (StageN/ROOM<stage><room hex><player>.RDT) says where each cut-out piece of
the page sits on the screen (Room_LoadCameraSprites, src/game/Room.cpp).
"""
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from pak_view import PakDecoder, find_tims, parse_tim  # noqa: E402

RDT_HEADER = 0x94
CAMERA_SIZE = 0x2C


def _555(v):
    v = v.astype(np.uint32)
    rgb = np.stack([v & 31, (v >> 5) & 31, (v >> 10) & 31], -1) * 255 // 31
    return rgb.astype(np.uint8), v == 0     # PSX order; 0x0000 is the see-through key


def tim_bytes(path):
    data = open(path, 'rb').read()
    return bytes(PakDecoder(data).run()) if path.lower().endswith('.pak') else data


def read_tim(raw, off=None):
    """A TIM (bytes, or a .pak/.tim path; the first TIM in it) -> (rgb uint8 HxWx3, see-through
    bool HxW). 16-bit pixels and 4/8-bit palettes, in the PlayStation's own colour order."""
    if isinstance(raw, str):
        raw = tim_bytes(raw)
    if off is None:
        magic, flags = struct.unpack_from('<II', raw, 0)
        # a file that starts with a TIM is that TIM (find_tims skips palette TIMs and can take a
        # 0x10 in the pixels for one)
        off = 0 if magic == 0x10 and flags in (0, 1, 2, 3, 8, 9) else (find_tims(raw) or [0])[0]
    flags = struct.unpack_from('<I', raw, off + 4)[0]
    bpp = flags & 7
    p = off + 8
    clut = None
    if bpp in (0, 1):
        clen = struct.unpack_from('<I', raw, p)[0]
        clut = np.frombuffer(raw, '<u2', max(0, min(clen - 12, len(raw) - p - 12)) // 2, p + 12)
        if len(clut) == 0:
            raise ValueError('no palette')
        p += clen
    ilen, _x, _y, w, h = struct.unpack_from('<IhhHH', raw, p)
    body = np.frombuffer(raw, np.uint8, min(ilen - 12, len(raw) - p - 12), p + 12)
    if bpp == 2:
        px = body[:len(body) // 2 * 2].view('<u2'); W = w
    elif bpp == 1:
        px = clut[body]; W = w * 2
    else:
        idx = np.stack([body & 15, body >> 4], -1).reshape(-1); px = clut[idx]; W = w * 4
    n = W * h
    if len(px) < n:
        px = np.concatenate([px, np.repeat(px[-1:], n - len(px))])
    rgb, clear = _555(px[:n])
    return rgb.reshape(h, W, 3), clear.reshape(h, W)


def rdt_cameras(rdt):
    """[(mask_pointer, tim_mask_pointer)] per camera, as file offsets."""
    count = rdt[1]
    out = []
    for c in range(count):
        mp, tp = struct.unpack_from('<II', rdt, RDT_HEADER + c * CAMERA_SIZE)
        out.append((mp, tp))
    return out


def mask_pieces(rdt, cam):
    """Cut-out pieces of one camera: [(u, v, x, y, w, h)] - page texel (u, v) is screen pixel
    (x, y) of the 320x240 picture."""
    mp, _ = rdt_cameras(rdt)[cam]
    if mp == 0:
        return []
    groups = struct.unpack_from('<I', rdt, mp)[0]
    hdr = mp + 4
    spr = hdr + groups * 8
    out = []
    for g in range(groups):
        n, _clut, gx, gy = struct.unpack_from('<4H', rdt, hdr + g * 8)
        for _ in range(n):
            u, v, sx, sy = rdt[spr], rdt[spr + 1], rdt[spr + 2], rdt[spr + 3]
            flags = struct.unpack_from('<H', rdt, spr + 6)[0]
            if flags & 0xF000 == 0:
                w, h = struct.unpack_from('<HH', rdt, spr + 8)
                spr += 12
            else:
                w = h = (flags & 0xF1FF) >> 9
                spr += 8
            out.append((u, v, ((sx + gx + 0x8000) & 0xFFFF) - 0x8000, ((sy + gy + 0x8000) & 0xFFFF) - 0x8000, w, h))
    return out
