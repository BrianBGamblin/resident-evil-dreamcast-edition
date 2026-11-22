# tools/make_gg_logo.py - the Gamblin Games card shown after the Capcom logo (video.cpp LogoCard).
# The same mark as on Golden Axe: The Revenge of Death Adder for Dreamcast (a white die seen from
# its corner, the one-pip face up and red; GAMBLIN in slanted gold block capitals; GAMES between
# two red rules), drawn here for a 640x480 picture, with DREAMCAST EDITION BY above it so nobody
# takes it for a Capcom partner's mark. Black field. All of it is our own art.
#
#   python tools/make_gg_logo.py [preview.png]      -> dc/gglogo.bin (make_disc.sh puts it on the disc)
#
# gglogo.bin: 'GGL1', width u16, height u16, then width x height RGB565 little-endian. The card is
# the middle 512 columns of the picture and only the rows the mark uses; the game centres it.
import math, os, struct, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont

FONT = r'C:\Windows\Fonts\ariblk.ttf'
S = 2                   # picture pixels to one unit of the 320x240 design grid
GK = 4 * S              # the drawing is this many times the design grid, then filtered down
W, H = 320, 240


def die(d, cx, cy, s):
    c30 = math.cos(math.radians(30))
    P = lambda x, y: ((cx + x * s) * GK, (cy + y * s) * GK)
    T, R, L, C, B, BR, BL = (0, -1), (c30, -.5), (-c30, -.5), (0, 0), (0, 1), (c30, .5), (-c30, .5)
    for pts, col in (((L, T, R, C), (255, 255, 255)), ((L, C, B, BL), (214, 216, 224)), ((C, R, BR, B), (150, 154, 168))):
        d.polygon([P(*q) for q in pts], fill=col)
    for a, b in ((L, T), (T, R), (R, BR), (BR, B), (B, BL), (BL, L)):
        d.line([P(*a), P(*b)], fill=(72, 76, 92), width=GK)
    for a, b in ((C, L), (C, R), (C, B)):                    # the three near edges catch the light
        d.line([P(*a), P(*b)], fill=(255, 255, 255), width=GK)

    def pips(o, u, v, spots, col, r):
        for a, b in spots:
            ring = []
            for k in range(48):
                ca, sa = math.cos(k * math.pi / 24) * r, math.sin(k * math.pi / 24) * r
                ring.append(P(o[0] + u[0] * (a + ca) + v[0] * (b + sa), o[1] + u[1] * (a + ca) + v[1] * (b + sa)))
            d.polygon(ring, fill=col)
    pips(L, (c30, -.5), (c30, .5), [(.5, .5)], (216, 0, 0), .2)                                   # top: one
    pips(L, (c30, .5), (0, 1), [(.24, .24), (.5, .5), (.76, .76)], (16, 16, 24), .12)              # left: three
    pips(C, (c30, -.5), (0, 1), [(.27, .27), (.73, .73)], (16, 16, 24), .12)                       # right: two


def word(txt, cap, pitch=0, slant=0.0):
    """a word as a smooth mask at GK scale, its capitals cap design units tall"""
    f = ImageFont.truetype(FONT, 200)
    capf = f.getbbox('E')[3] - f.getbbox('E')[1]
    f = ImageFont.truetype(FONT, int(200 * cap * GK / capf))
    ws = [f.getlength(c) + pitch * GK for c in txt]
    m = Image.new('L', (int(sum(ws)) + 4 * cap * GK, 3 * cap * GK), 0)
    d = ImageDraw.Draw(m)
    x = cap * GK
    for c, w in zip(txt, ws):
        d.text((x, 2 * cap * GK), c, font=f, fill=255, anchor='ls')
        x += w
    if slant:
        m = m.transform(m.size, Image.AFFINE, (1, slant, -slant * 2 * cap * GK, 0, 1, 0), Image.BILINEAR)
    return m.crop(m.getbbox())


def card():
    big = Image.new('RGB', (W * GK, H * GK), (0, 0, 0))
    d = ImageDraw.Draw(big)
    # DREAMCAST EDITION BY: small spaced capitals, quiet
    by = word('DREAMCAST EDITION BY', 6, 4)
    big.paste(Image.new('RGB', by.size, (150, 150, 156)), ((W * GK - by.width) // 2 + 2 * GK, 34 * GK), by)
    die(d, 160, 86, 30)
    # GAMBLIN: gold, pale at the top, a white horizon, deep orange below it rising back to gold
    m = word('GAMBLIN', 30, 1, 0.22)
    h = m.height
    y = np.arange(h)[:, None] / (h - 1.0)
    top = np.array([255, 240, 150]) + (np.array([255, 255, 236]) - np.array([255, 240, 150])) * np.clip(y / .5, 0, 1)
    bot = np.array([120, 52, 0]) + (np.array([255, 200, 40]) - np.array([120, 52, 0])) * np.clip((y - .54) / .46, 0, 1)
    row = np.where(y < .52, top, bot)
    face = Image.fromarray(np.broadcast_to(row[:, None, :], (h, m.width, 3)).astype(np.uint8))
    x0, y0 = (W * GK - m.width) // 2, 130 * GK
    edge = Image.new('RGB', m.size, (96, 36, 0))
    for k in range(1, 3 * GK + 1):                            # the block's side: three units down and right
        big.paste(edge, (x0 + k, y0 + k), m)
    big.paste(face, (x0, y0), m)
    # GAMES: spaced capitals between two rules
    g = word('GAMES', 11, 9)
    gy = 178 * GK
    gx = (W * GK - g.width) // 2 + 4 * GK
    big.paste(Image.new('RGB', g.size, (236, 236, 236)), (gx, gy), g)
    mid = gy + g.height // 2
    for xa, xb in ((x0 + 2 * GK, gx - 12 * GK), (gx + g.width + 8 * GK, x0 + m.width)):
        d.rectangle([xa, mid - GK, xb, mid + GK - 1], fill=(200, 0, 0))
    return big.resize((W * S, H * S), Image.LANCZOS)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    full = card()
    a = np.asarray(full).astype(np.uint16)
    ys, xs = np.nonzero(a.sum(2) > 24)
    assert xs.min() >= 64 + 2 and xs.max() < 576 - 2, 'the mark is wider than the 512 columns kept'
    top = (ys.min() - 4) & ~1
    rows = (ys.max() + 5 - top + 1) & ~1
    cut = a[top:top + rows, 64:576]
    p = ((cut[:, :, 0] >> 3) << 11 | (cut[:, :, 1] >> 2) << 5 | (cut[:, :, 2] >> 3)).astype('<u2')
    out = os.path.join(here, '..', 'dc', 'gglogo.bin')
    open(out, 'wb').write(b'GGL1' + struct.pack('<HH', 512, rows) + p.tobytes())
    print('gglogo.bin  512x%d  rows %d-%d of the picture  %d bytes' % (rows, top, top + rows - 1, 8 + p.nbytes))
    if len(sys.argv) > 1:
        seen = Image.new('RGB', (640, 480), (0, 0, 0))       # as the game shows it: the rows, centred
        seen.paste(full.crop((64, top, 576, top + rows)), (64, 240 - rows // 2))
        seen.save(sys.argv[1])


main()
