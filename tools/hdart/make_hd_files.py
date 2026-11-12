#!/usr/bin/env python3
"""make_hd_files.py - the SHARP PICTURES menu pictures: the status screen, the faces, the item box,
the character select and the death screen, at twice the size, as HD/USA/Data/<FILE>_O0.pvq
(dc_sharp_from_file: a texture made from a loaded file is named by the file and where in it the
loader's bytes start - the file's start for all of these).

    make_hd_files.py <assets (USA/)> <Seamless HD Project folder> <out>

The pictures are the pack's (Eduardo Cruells' table, HdPackTable.inc: kind File), each checked
against the game's own: a texture smaller than the pack's 256x256 page is either the page's top-left
or the whole page stretched, whichever matches; one that matches neither is left out. TITLE is left
out on purpose: the Dreamcast Edition has a title picture of its own.
"""
import glob
import os
import re
import struct
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pvq  # noqa: E402
from make_hd_art import TABLE, bleed, place, to_size  # noqa: E402

FOLDERS = ('Data/', 'Item_m2/')
SKIP = {'DATA/TITLE'}
# Parts kept as the game draws them, each texel doubled (x, y, w, h in the game's texels). STATUS:
# the item counts and the unlimited sign. The pack redraws the digits a little to the right of the
# game's and fills the page around them with bands of colour, so a digit cut to the game's own
# shape took its left column from a band: a brown line through a handgun's "15".
OWN = {'DATA/STATUS': [(0x80, 0, 0x18, 80), (0xC0, 0, 8, 80), (152, 112, 10, 8)]}


def game_texture(path):
    """-> (rgb h x w x 3 uint8, see-through h x w bool) as the game makes it: a TIM in its first
    palette (index 0 see-through), or a raw 320x240 16-bit .pix (opaque)."""
    d = open(path, 'rb').read()
    if d[:4] != b'\x10\x00\x00\x00':
        words = np.frombuffer(d, '<u2', 320 * 240).reshape(240, 320).astype(np.uint32)
        rgb = (np.stack([words & 31, (words >> 5) & 31, (words >> 10) & 31], -1) * 255 // 31).astype(np.uint8)
        return rgb, np.zeros((240, 320), bool)
    flags = struct.unpack_from('<I', d, 4)[0]
    bpp, p, clut = flags & 7, 8, None
    if flags & 8:
        clen, _, _, cw, ch = struct.unpack_from('<IhhHH', d, 8)
        clut = np.frombuffer(d, '<u2', cw, 20).astype(np.uint32)
        p += clen
    _, _, _, w, h = struct.unpack_from('<IhhHH', d, p)
    body = np.frombuffer(d, np.uint8, len(d) - p - 12, p + 12)
    if bpp == 2:
        words = body[:w * h * 2].view('<u2').reshape(h, w).astype(np.uint32)
        clear = words == 0
    elif bpp == 1:
        idx = body[:w * 2 * h].reshape(h, w * 2)
        words, clear = clut[idx], idx == 0
    else:
        idx = np.stack([body & 15, body >> 4], -1).reshape(-1)[:w * 4 * h].reshape(h, w * 4)
        words, clear = clut[idx], idx == 0
    rgb = (np.stack([words & 31, (words >> 5) & 31, (words >> 10) & 31], -1) * 255 // 31).astype(np.uint8)
    return rgb, clear


def ncc(a, b):
    return float(((a - a.mean()) * (b - b.mean())).mean() / (a.std() * b.std() + 1e-6))


def main():
    assets, pack, out = sys.argv[1:4]
    s = open(TABLE).read()
    made = 0
    for h, asset in re.findall(r'\{"([0-9A-F]+)", HdPackKind::File, "([^"]+)"\}', s):
        if not asset.startswith(FOLDERS) or asset.upper() in SKIP or re.match(r'Item_m2/(I\d\dV|ING)$', asset):
            continue
        folder, name = asset.split('/')
        found = [f for f in glob.glob(os.path.join(assets, 'USA', folder, '*'))
                 if os.path.splitext(os.path.basename(f))[0].upper() == name.upper()]
        pics = glob.glob(os.path.join(pack, 'hires', '*', h + '.webp'))
        if not found or not pics:
            continue
        rgb, clear = game_texture(found[0])
        th_, tw_ = clear.shape
        im = Image.open(pics[0]).convert('RGB')
        # the two ways the pack holds a texture smaller than its page
        cands = [('whole', im)]
        if (tw_, th_) not in ((320, 240), (256, 256)):
            # the texture is some top-left part of the pack's page: every size in 16ths is tried
            W, H = im.size
            cands = [('top-left %d/16 x %d/16' % (fx, fy), im.crop((0, 0, W * fx // 16, H * fy // 16)))
                     for fx in range(2, 17) for fy in range(2, 17)]
        g = rgb.astype(np.float32).mean(-1)
        best = None
        for how, c in cands:
            small = np.asarray(c.resize((tw_, th_), Image.BOX), np.float32).mean(-1)
            m = ~clear
            v = ncc(g[m], small[m]) if m.any() else 0.0
            if best is None or v > best[0]:
                best = (v, how, c)
        # a small texture must be the very picture (BLUE and STAITEM are laid out otherwise in the
        # pack); a full one only has to be the same scene (the pack recolours STATUS and Chris02)
        if best[0] < (0.5 if (tw_, th_) in ((320, 240), (256, 256)) else 0.85):
            print('  NOT THIS PICTURE, left as the game has it: %s (%.2f)' % (asset, best[0]))
            continue
        sharp = to_size(np.asarray(best[2]), tw_ * 2, th_ * 2)
        alpha = bool(clear.any())
        a2 = np.asarray(Image.fromarray((~clear).astype(np.uint8) * 255).resize((tw_ * 2, th_ * 2), Image.BILINEAR), np.float32) >= 128
        for x, y, w, h in OWN.get(asset.upper(), ()):
            part = (slice(y * 2, (y + h) * 2), slice(x * 2, (x + w) * 2))
            sharp[part] = rgb[y:y + h, x:x + w].repeat(2, 0).repeat(2, 1)
            a2[part] = ~clear[y:y + h, x:x + w].repeat(2, 0).repeat(2, 1)
        if alpha:
            img = bleed(np.concatenate([sharp, a2[..., None] * 255.0], -1))
        else:
            img = sharp
        tw, th = pvq.pot(tw_ * 2), pvq.pot(th_ * 2)
        data, _ = pvq.encode(place(img, tw, th), (tw_ * 2, th_ * 2), alpha=alpha)
        dst = os.path.join(out, 'HD', 'USA', folder, '%s_O0.pvq' % name.upper())
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        pvq.write(dst, data, tw_, th_, tw, th, pvq.FMT_ARGB1555 if alpha else pvq.FMT_RGB565)
        made += 1
        print('%s %dx%d %s (%.2f)' % (asset, tw_, th_, best[1], best[0]))
    print('%d pictures' % made)


if __name__ == '__main__':
    main()
