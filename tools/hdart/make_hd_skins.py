#!/usr/bin/env python3
"""make_hd_skins.py - the SHARP PICTURES character and enemy skins: each palette of a model's
texture at twice the size, as HD/USA/Enemy/<EMD>_M<palette>.pvq (pvq.py; dc_sharp_model reads it).

    make_hd_skins.py <assets (USA/)> <Seamless HD Project folder> <out> [-j N]

A model's texture is the last block its .EMD names: an 8-bit TIM, 256 or 128 wide and 256 tall,
with one or two palette rows. The game makes one texture of it per row (MarniSystem.cpp,
VTable_CreateTextureHandle), the whole page in that row's colours; the pack has a picture of the
256x256 page in each row (Eduardo Cruells' table, HdPackTable.inc: ModelPalette0/1, or ModelWhole
for a model drawn in one). See-through is the game's: palette index 0, made smooth at twice the size.
"""
import argparse
import glob
import os
import re
import struct
import sys
from multiprocessing import Pool

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pvq  # noqa: E402
from make_hd_art import TABLE, bleed, place, to_size  # noqa: E402


def find_tim(data):
    """The texture TIM of a model: an .EMD names it last; a door (.DOR) carries one 8-bit TIM."""
    t = struct.unpack_from('<I', data, (len(data) & ~3) - 4)[0] & ~3
    if t + 8 <= len(data) and struct.unpack_from('<II', data, t) == (0x10, 9):
        return t
    i = 0
    while True:
        i = data.find(struct.pack('<II', 0x10, 9), i)
        assert i >= 0, 'no 8-bit TIM'
        if i % 4 == 0:
            return i
        i += 1


def emd_tim(data):
    """-> (index image h x w uint8, [palette rows as 256 x 3 uint8])"""
    t = find_tim(data)
    magic, flags = struct.unpack_from('<II', data, t)
    assert magic == 0x10 and flags & 7 == 1 and flags & 8, 'not an 8-bit TIM with a palette'
    clen, _, _, cw, ch = struct.unpack_from('<IhhHH', data, t + 8)
    clut = np.frombuffer(data, '<u2', cw * ch, t + 20).reshape(ch, cw).astype(np.uint32)
    ilen, _, _, iw, ih = struct.unpack_from('<IhhHH', data, t + 8 + clen)
    w = iw * 2
    idx = np.frombuffer(data, np.uint8, w * ih, t + 8 + clen + 12).reshape(ih, w)
    rows = [(np.stack([c & 31, (c >> 5) & 31, (c >> 10) & 31], -1) * 255 // 31).astype(np.uint8) for c in clut]
    return idx, rows


def build(job):
    emd, model, pics, out = job
    idx, rows = emd_tim(open(emd, 'rb').read())
    h, w = idx.shape
    clear = idx == 0
    a2 = np.asarray(Image.fromarray((~clear).astype(np.uint8) * 255).resize((w * 2, h * 2), Image.BILINEAR), np.float32) >= 128
    done = []
    if pics[1] is None and pics[0] is not None and len(rows) > 1:
        pics = [pics[0]] * len(rows)     # one picture for the whole model: every palette's texture
    for p, pic in enumerate(pics):
        if pic is None or p >= len(rows):
            continue
        im = np.asarray(Image.open(pic).convert('RGB'))
        k = im.shape[0] // 256                       # the pack draws the 256x256 page k times over
        sharp = to_size(np.ascontiguousarray(im[:h * k, :w * k]), w * 2, h * 2)
        alpha = not a2.all()
        if alpha:
            img = bleed(np.concatenate([sharp, a2[..., None] * 255.0], -1))
        else:
            img = sharp
        tw, th = pvq.pot(w * 2), pvq.pot(h * 2)
        data, _ = pvq.encode(place(img, tw, th), (w * 2, h * 2), alpha=alpha)
        dst = os.path.join(out, 'HD', 'USA', model.split('/')[0], '%s_M%d.pvq' % (model.split('/')[1].upper(), p))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        pvq.write(dst, data, w, h, tw, th, pvq.FMT_ARGB1555 if alpha else pvq.FMT_RGB565)
        done.append(dst)
    return model, done


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('assets')
    ap.add_argument('pack')
    ap.add_argument('out')
    ap.add_argument('-j', type=int, default=max(1, (os.cpu_count() or 2) - 1))
    a = ap.parse_args()
    s = open(TABLE).read()
    pics = {}
    for h, kind, asset in re.findall(r'\{"([0-9A-F]+)", HdPackKind::(Model\w+|FileWhole), "([^"]+)"\}', s):
        if kind == 'FileWhole' and not asset.startswith('Item_m1/'):
            continue                      # the doors; the other whole files are not models
        slot = {'ModelPalette0': 0, 'ModelPalette1': 1, 'ModelWhole': 0, 'FileWhole': 0}[kind]
        p = pics.setdefault(asset, [None, None])
        for folder in ('skin', 'skin2', 'misc'):
            f = os.path.join(a.pack, 'hires', folder, h + '.webp')
            if os.path.exists(f):
                p[slot] = f
                break
    jobs = []
    for model, p in sorted(pics.items()):
        folder, name = model.split('/')
        found = [f for f in glob.glob(os.path.join(a.assets, 'USA', folder, '*'))
                 if os.path.splitext(os.path.basename(f))[0].upper() == name.upper()
                 and f.upper().endswith(('.EMD', '.DOR'))]
        if found:
            jobs.append((found[0], model, p, a.out))
    with Pool(a.j) as pool:
        n = 0
        for model, done in pool.imap_unordered(build, jobs):
            n += len(done)
            print(model, len(done), flush=True)
    print('%d skins from %d models' % (n, len(jobs)))


if __name__ == '__main__':
    main()
