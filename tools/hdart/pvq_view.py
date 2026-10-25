"""pvq_view.py - decode a .pvq the way the PowerVR does (codebook + twiddled indices) to a PNG.
    pvq_view.py <file.pvq> <out.png> [--composite <rdt> <cam> <bg.pvq>]"""
import os
import struct
import sys
import zlib

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pvq import twiddle_index  # noqa: E402


def load(path):
    raw = open(path, 'rb').read()
    assert raw[:4] == b'PVQ1'
    w, h, tw, th, fmt, scale, n, packed = struct.unpack_from('<6H2I', raw, 4)
    data = zlib.decompress(raw[24:]) if packed else raw[24:24 + n]
    cb = np.frombuffer(data, '<u2', 1024).reshape(256, 4).astype(np.uint32)
    idx = np.frombuffer(data, np.uint8, (tw // 2) * (th // 2), 2048)
    order = twiddle_index(tw // 2, th // 2).reshape(-1)
    grid = idx[order].reshape(th // 2, tw // 2)
    t = cb[grid]                                   # th/2, tw/2, 4  (texel = x*2 + y)
    if fmt == 0:
        r, g, b, a = (t >> 11) * 255 // 31, ((t >> 5) & 63) * 255 // 63, (t & 31) * 255 // 31, t * 0 + 255
    else:
        r, g, b, a = ((t >> 10) & 31) * 255 // 31, ((t >> 5) & 31) * 255 // 31, (t & 31) * 255 // 31, (t >> 15) * 255
    px = np.stack([r, g, b, a], -1).reshape(th // 2, tw // 2, 2, 2, 4)   # by, bx, tx, ty
    img = px.transpose(0, 3, 1, 2, 4).reshape(th, tw, 4).astype(np.uint8)
    return img, (w, h, scale)


if __name__ == '__main__':
    img, (w, h, s) = load(sys.argv[1])
    if '--composite' in sys.argv:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from rooms import mask_pieces
        i = sys.argv.index('--composite')
        rdt, cam, bgp = open(sys.argv[i + 1], 'rb').read(), int(sys.argv[i + 2]), sys.argv[i + 3]
        bg, (bw, bh, _) = load(bgp)
        bg = bg[:bh * 2, :bw * 2].copy()
        # every piece, with its see-through, then outline the pieces' solid texels in red on a copy
        for u, v, x, y, pw, ph in mask_pieces(rdt, cam):
            src = img[2 * v:2 * (v + ph), 2 * u:2 * (u + pw)]
            dst = bg[2 * y:2 * (y + ph), 2 * x:2 * (x + pw)]
            hh, ww = min(src.shape[0], dst.shape[0]), min(src.shape[1], dst.shape[1])
            m = src[:hh, :ww, 3] > 0
            dst[:hh, :ww][m] = src[:hh, :ww][m]
        img = bg
    Image.fromarray(img).save(sys.argv[2])
