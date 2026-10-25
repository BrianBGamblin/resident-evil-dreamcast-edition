#!/usr/bin/env python3
"""make_hd_art.py - the SHARP PICTURES set: every room background and cut-out page at twice the
game's size, as .pvq files for the Dreamcast (pvq.py). Run once; dc/make_disc.sh copies the
result onto the disc as HD/.

    make_hd_art.py <assets (USA/, DC/)> <Seamless HD Project folder> <upscales> <out> [-j N] [--only TEXT]

Where a background comes from: the Seamless HD Project picture paired with it by Eduardo
Cruells' table (tools/asset_migrator/src/core/HdPackTable.inc, made by gen_hd_pack_table.py),
or, for the cameras the pack has none of, a Real-ESRGAN x4plus upscale of the game's own picture
(<upscales>/<TREE>_<Stage>_<RC....>.png, made from pak_view.py's pictures).

A cut-out page is cut from the camera's sharp background: every piece of it is a copy of the
background pixels it covers (Room_LoadCameraSprites places piece (u, v) of the page at (x, y) of
the picture; they match the .pak picture to within the 16-bit rounding), so cutting it from the
same sharp picture keeps the two in register whatever the picture's source. What is see-through
comes from the pack's own page where it has one (drawn at four times the size), else from the
game's page made smooth at twice its size. A piece that is not a copy of the background (none
found in the shipped rooms, but the check is cheap) is taken from the pack's page or scaled.
"""
import argparse
import glob
import os
import re
import struct
import sys
import time
from multiprocessing import Pool

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..'))
import pvq  # noqa: E402
from rooms import mask_pieces, read_tim, rdt_cameras, tim_bytes  # noqa: E402

TABLE = os.path.join(HERE, '..', 'asset_migrator', 'src', 'core', 'HdPackTable.inc')
COPY_MAX_ERR = 12.0      # a piece whose texels differ more than this from the picture is its own art


def pack_table():
    s = open(TABLE).read()
    t = {}
    for h, kind, asset in re.findall(r'\{"([0-9A-F]+)", HdPackKind::(\w+), "([^"]+)"\}', s):
        t.setdefault((kind.upper(), asset.upper()), h)
    return t


def row_jump(words):
    a = words.astype(np.int32)
    return np.abs(np.diff(a, axis=0)).mean()


def bg_logical(pak):
    """(w, h) the game uploads this background at: 320x240, or 316x236 for the bordered-screen
    rooms (gen_hd_pack_table.py's reading: RC3062 says so, RC3070-4 hide it under 320x240)."""
    tim = tim_bytes(pak)
    w, h = struct.unpack_from('<HH', tim, 16)
    if len(tim) < 20 + 320 * 240 * 2:
        return w, h
    if (w, h) == (320, 240):
        words = np.frombuffer(tim, '<u2', 320 * 240, 20).reshape(240, 320)
        narrow = np.frombuffer(tim, '<u2', 316 * 236, 20).reshape(236, 316)
        if row_jump(narrow) < row_jump(words):
            return 316, 236
    return w, h


def game_picture(pak, lw, lh):
    tim = tim_bytes(pak)
    n = min(lw * lh, (len(tim) - 20) // 2)
    words = np.frombuffer(tim, '<u2', n, 20)
    if n < lw * lh:      # a short file: its last row repeated (pak_view.py does the same)
        words = np.concatenate([words, np.repeat(words[-1:], lw * lh - n)])
    words = words.reshape(lh, lw).astype(np.uint32)
    return (np.stack([words & 31, (words >> 5) & 31, (words >> 10) & 31], -1) * 255 // 31).astype(np.uint8)


def to_size(img, w, h):
    return np.asarray(Image.fromarray(img).resize((w, h), Image.LANCZOS), np.float32)


def place(img, tw, th):
    """Into a tw x th texture, the edges repeated past the picture (the smoothing reads there)."""
    h, w = img.shape[:2]
    return np.pad(img, ((0, th - h), (0, tw - w), (0, 0)), mode='edge')


def bleed(rgba):
    """See-through texels take a solid neighbour's colour (MarniDX_PVR.cpp does the same to the
    game's pages): smoothed, an edge then blends towards the object, not towards black."""
    out = rgba.copy()
    solid = out[..., 3] >= 128
    for _ in range(3):
        grow = solid.copy()
        acc = np.zeros(out.shape[:2] + (3,), np.float32)
        n = np.zeros(out.shape[:2], np.float32)
        for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
            s = np.roll(solid, (dy, dx), (0, 1))
            c = np.roll(out[..., :3], (dy, dx), (0, 1))
            m = s & ~solid
            acc[m] += c[m]
            n[m] += 1
            grow |= m
        fill = (n > 0) & ~solid
        out[fill, :3] = acc[fill] / n[fill, None]
        solid = grow
    return out


# ---------------------------------------------------------------------------------------------
# one camera: background (+ its cut-out page)


def build_camera(job):
    try:
        return _build_camera(job)
    except Exception as e:      # one odd file is reported, not the end of the run
        import traceback
        return {'bg': '%s/%s/%s' % job[:3], 'origin': 'FAILED', 'size': 0,
                'error': '%r at %s' % (e, traceback.format_exc().strip().splitlines()[-3])}


def _build_camera(job):
    (tree, stage, rc, pak, pack_bg, gap_png, rdt_path, cam, page_src, page_key, pack_mask, out) = job
    t0 = time.time()
    lw, lh = bg_logical(pak)
    if (lw, lh) not in ((320, 240), (316, 236)):
        return {'bg': pak, 'origin': 'skipped %dx%d' % (lw, lh), 'size': 0}
    W, H = lw * 2, lh * 2
    if pack_bg is not None:
        src = np.asarray(Image.open(pack_bg).convert('RGB'))
        if (lw, lh) == (316, 236):
            # the pack draws a bordered room as the whole 320x240 frame, the picture in its top-left
            # 316x236 (matched against the game's: 3.5-7 against 8.6-31 taken whole)
            src = src[:src.shape[0] * 236 // 240, :src.shape[1] * 316 // 320]
        origin = 'pack'
    elif gap_png is not None and os.path.exists(gap_png) and abs(Image.open(gap_png).size[0] * lh - Image.open(gap_png).size[1] * lw) < lw * 8:
        src = np.asarray(Image.open(gap_png).convert('RGB'))
        origin = 'upscale'
    else:
        # nothing better: the game's own picture made smooth (keeps the camera's mask path HD)
        src = game_picture(pak, lw, lh)
        origin = 'smooth'
    sharp = to_size(src, W, H)
    tw, th = pvq.pot(W), pvq.pot(H)
    data, _ = pvq.encode(place(sharp, tw, th), (W, H))
    bg_out = os.path.join(out, 'HD', tree, stage, rc + '.pvq')
    os.makedirs(os.path.dirname(bg_out), exist_ok=True)
    size = pvq.write(bg_out, data, lw, lh, tw, th, pvq.FMT_RGB565)
    res = {'bg': bg_out, 'origin': origin, 'size': size}

    if page_src is not None:
        try:
            res.update(build_page(page_src, page_key, pack_mask, rdt_path, cam, pak, lw, lh, sharp, out))
        except Exception as e:      # an odd page: the camera keeps its sharp picture, the page its own
            res['page_note'] = 'page skipped: %r' % e
    res['secs'] = round(time.time() - t0, 1)
    return res


def build_page(page_src, page_key, pack_mask, rdt_path, cam, pak, lw, lh, sharp, out):
    rdt = open(rdt_path, 'rb').read()
    if isinstance(page_src, tuple):                 # a TIM inside the room file
        raw = rdt
        page_rgb, clear = read_tim(raw, page_src[1])
    else:
        page_rgb, clear = read_tim(page_src)
    ph, pw = clear.shape
    if not (8 <= pw <= 256 and 8 <= ph <= 256):
        return {'page': None, 'page_note': 'not a page: %dx%d' % (pw, ph)}
    bg = game_picture(pak, lw, lh).astype(np.int32)
    P = np.zeros((ph * 2, pw * 2, 4), np.float32)

    # see-through: the pack's page (four times, 256 square: a 128 page is its top-left quarter)
    if pack_mask is not None:
        pm = np.asarray(Image.open(pack_mask).convert('RGBA'), np.float32)
        k = pm.shape[0] // 256 if pm.shape[0] >= 256 else 1
        pm = pm[:ph * k, :pw * k]
        pa = np.asarray(Image.fromarray(pm[..., 3].astype(np.uint8)).resize((pw * 2, ph * 2), Image.BOX), np.float32)
        pack_rgb = to_size(pm[..., :3].astype(np.uint8), pw * 2, ph * 2)
        alpha = pa >= 128
        # the pack must agree with the game's page about what is there, or it is not this page
        game_a = np.repeat(np.repeat(~clear, 2, 0), 2, 1)
        if (alpha != game_a).mean() > 0.02:
            pack_mask = None
    if pack_mask is None:
        g = np.asarray(Image.fromarray((~clear).astype(np.uint8) * 255).resize((pw * 2, ph * 2), Image.BILINEAR), np.float32)
        alpha = g >= 128
        pack_rgb = None

    copied = own = 0
    for u, v, x, y, w, h in mask_pieces(rdt, cam):
        if u + w > pw or v + h > ph or w == 0 or h == 0:
            continue
        o = ~clear[v:v + h, u:u + w]
        if not o.any():
            continue
        # the part of the piece on the picture (a piece may hang off its edge: that part is never seen)
        ax, ay = max(x, 0), max(y, 0)
        bx, by = min(x + w, lw), min(y + h, lh)
        is_copy = False
        if bx > ax and by > ay:
            pu, pv = u + ax - x, v + ay - y
            m = page_rgb[pv:pv + by - ay, pu:pu + bx - ax].astype(np.int32)
            oo = ~clear[pv:pv + by - ay, pu:pu + bx - ax]
            is_copy = not oo.any() or np.abs(m[oo] - bg[ay:by, ax:bx][oo]).mean() <= COPY_MAX_ERR
        if is_copy:
            P[2 * v:2 * (v + h), 2 * u:2 * (u + w), :3] = to_size(page_rgb[v:v + h, u:u + w], 2 * w, 2 * h)
            P[2 * pv:2 * (pv + by - ay), 2 * pu:2 * (pu + bx - ax), :3] = sharp[2 * ay:2 * by, 2 * ax:2 * bx]
            copied += 1
        else:
            if pack_rgb is not None:
                P[2 * v:2 * (v + h), 2 * u:2 * (u + w), :3] = pack_rgb[2 * v:2 * (v + h), 2 * u:2 * (u + w)]
            else:
                piece = page_rgb[v:v + h, u:u + w]
                P[2 * v:2 * (v + h), 2 * u:2 * (u + w), :3] = to_size(piece, 2 * w, 2 * h)
            own += 1
    P[..., 3] = alpha * 255.0
    P = bleed(P)
    tw, th = pvq.pot(pw * 2), pvq.pot(ph * 2)
    data, _ = pvq.encode(place(P, tw, th), (pw * 2, ph * 2), alpha=True)
    page_out = os.path.join(out, 'HD', page_key + '.pvq')
    os.makedirs(os.path.dirname(page_out), exist_ok=True)
    size = pvq.write(page_out, data, pw, ph, tw, th, pvq.FMT_ARGB1555)
    return {'page': page_out, 'page_size': size, 'copied': copied, 'own': own,
            'page_pack': pack_mask is not None}


# ---------------------------------------------------------------------------------------------
# the jobs


def jobs(assets, pack, ups, out):
    t = pack_table()
    found = []
    for tree, bgkind, mkind in (('USA', 'BACKGROUND', 'MASK'), ('DC', 'DCBACKGROUND', 'DCMASK')):
        for sdir in sorted(glob.glob(os.path.join(assets, tree, 'Stage*'))):
            stage = os.path.basename(sdir)
            for pak in sorted(glob.glob(os.path.join(sdir, '[Rr][Cc]*.[Pp][Aa][Kk]'))):
                rc = os.path.basename(pak)[:-4]
                h = t.get((bgkind, ('%s/%s' % (stage, rc)).upper()))
                pack_bg = os.path.join(pack, 'hires' if tree == 'USA' else 'bio1dc/hires', 'bgd', h + '.webp') if h else None
                gap = os.path.join(ups, '%s_%s_%s.png' % (tree, stage, rc))
                sdig, room, cam = rc[2], int(rc[3:5], 16), int(rc[5], 16)
                rdt = None
                for p in ('0', '1'):
                    c = os.path.join(sdir, 'ROOM%s%s.RDT' % (rc[2:5], p))
                    if os.path.exists(c):
                        rdt = c
                        break
                page_src = page_key = pack_mask = None
                if rdt is not None:
                    data = open(rdt, 'rb').read()
                    cams = rdt_cameras(data)
                    if cam < len(cams) and cams[cam][0] != 0 and struct.unpack_from('<I', data, cams[cam][0])[0]:
                        s = int(sdig, 16)
                        if tree == 'USA' and s <= 5:
                            osp = os.path.join(assets, 'USA', 'Objspr', 'OSP0%d%02d%d.pak' % (s - 1, room, cam))
                            if os.path.exists(osp):
                                page_src = osp
                                page_key = 'USA/Objspr/OSP0%d%02d%d' % (s - 1, room, cam)
                                mh = t.get(('MASK', page_key[4:].upper()))
                                pack_mask = os.path.join(pack, 'hires', 'mask', mh + '.webp') if mh else None
                        elif tree == 'DC' and cams[cam][1] != 0:
                            page_src = (rdt, cams[cam][1])
                            page_key = 'DC/%s/%s_M%d' % (stage, os.path.basename(rdt)[:-4].upper(), cam)
                            mh = t.get(('DCMASK', ('%s/%s_MASK%d' % (stage, os.path.basename(rdt)[:-4], cam)).upper()))
                            pack_mask = os.path.join(pack, 'bio1dc', 'hires', 'mask', mh + '.webp') if mh else None
                found.append((tree, stage, rc, pak, pack_bg, gap, rdt, cam, page_src, page_key, pack_mask, out))
    # Director's Cut stages D and E ship no backgrounds: their rooms show stage 8's and 9's (the
    # revisit fold, Room.cpp load_room_bg), but keep their own room files and the pages inside them.
    for sdir in sorted(glob.glob(os.path.join(assets, 'DC', 'Stage[DdEe]'))):
        stage = os.path.basename(sdir)
        twin = 'Stage%X' % (int(stage[-1], 16) - 5)
        for rdt in sorted(glob.glob(os.path.join(sdir, 'ROOM*0.RDT'))):
            data = open(rdt, 'rb').read()
            for cam, (mp, tp) in enumerate(rdt_cameras(data)):
                if mp == 0 or tp == 0 or struct.unpack_from('<I', data, mp)[0] == 0:
                    continue
                rc = 'RC%X%s%X' % (int(twin[-1], 16), os.path.basename(rdt)[5:7], cam)
                pak = os.path.join(assets, 'DC', twin, rc + '.pak')
                if not os.path.exists(pak):
                    continue
                h = t.get(('DCBACKGROUND', ('%s/%s' % (twin, rc)).upper()))
                pack_bg = os.path.join(pack, 'bio1dc', 'hires', 'bgd', h + '.webp') if h else None
                gap = os.path.join(ups, 'DC_%s_%s.png' % (twin, rc))
                name = os.path.basename(rdt)[:-4].upper()
                mh = t.get(('DCMASK', ('%s/%s_MASK%d' % (stage, name, cam)).upper()))
                pack_mask = os.path.join(pack, 'bio1dc', 'hires', 'mask', mh + '.webp') if mh else None
                found.append(('DC', twin, rc, pak, pack_bg, gap, rdt, cam, (rdt, tp),
                              'DC/%s/%s_M%d' % (stage, name, cam), pack_mask, out))
    # The Battle Game's arenas (tools/make_battle_arenas.py builds their room files from the
    # campaign rooms at disc build): each camera shows its campaign room's background, and the page
    # inside the arena's room file - laid out unlike the campaign's objspr page - is cut from it.
    arenas = os.path.join(out, '..', 'arena_rdt')
    os.makedirs(arenas, exist_ok=True)
    import subprocess
    subprocess.run([sys.executable, os.path.join(HERE, '..', 'make_battle_arenas.py'), assets, arenas],
                   check=True, capture_output=True)
    for i, (s, r) in enumerate(ARENA_ROOM, 1):
        rdt = os.path.join(arenas, 'ROOM80%X0.RDT' % i)
        if not os.path.exists(rdt):
            continue
        data = open(rdt, 'rb').read()
        stage = 'Stage%d' % (s + 1)
        for cam, (mp, tp) in enumerate(rdt_cameras(data)):
            if mp == 0 or tp == 0 or struct.unpack_from('<I', data, mp)[0] == 0:
                continue
            rc = 'RC%d%02X%X' % (s + 1, r, cam)
            pak = os.path.join(assets, 'USA', stage, rc + '.pak')
            if not os.path.exists(pak):
                continue
            h = t.get(('BACKGROUND', ('%s/%s' % (stage, rc)).upper()))
            pack_bg = os.path.join(pack, 'hires', 'bgd', h + '.webp') if h else None
            gap = os.path.join(ups, 'USA_%s_%s.png' % (stage, rc))
            found.append(('USA', stage, rc, pak, pack_bg, gap, rdt, cam, (rdt, tp),
                          'SATURN/Stage8/ROOM80%X0_M%d' % (i, cam), None, out))
    return found


# kArenaCampaignRoom (SaturnBattle.cpp): (0-based stage, room) per arena 1..15
ARENA_ROOM = [(0, 0x00), (0, 0x03), (2, 0x02), (0, 0x17), (1, 0x10), (0, 0x00), (3, 0x04), (3, 0x0C),
              (2, 0x09), (2, 0x0C), (2, 0x0E), (4, 0x09), (4, 0x0F), (4, 0x10), (4, 0x13)]


def twin_pages(assets, out):
    """A room file comes as ROOM...0 (Jill) and ROOM...1 (Chris), and the game names a page kept
    inside it after the one it loaded. The pages are made from ...0; ...1 gets a copy for each
    camera whose page is the same TIM, byte for byte. -> copies made"""
    made = 0
    for page in glob.glob(os.path.join(out, 'HD', 'DC', 'Stage*', 'ROOM*0_M*.pvq')):
        stage = os.path.basename(os.path.dirname(page))
        name, cam = os.path.basename(page)[:-4].split('_M')
        other = name[:-1] + '1'
        r0 = [f for f in glob.glob(os.path.join(assets, 'DC', stage, '*')) if os.path.basename(f).upper() == name + '.RDT']
        r1 = [f for f in glob.glob(os.path.join(assets, 'DC', stage, '*')) if os.path.basename(f).upper() == other + '.RDT']
        if not r0 or not r1:
            continue
        a, b = open(r0[0], 'rb').read(), open(r1[0], 'rb').read()
        ca, cb = rdt_cameras(a), rdt_cameras(b)
        c = int(cam)
        if c >= len(ca) or c >= len(cb) or ca[c][1] == 0 or cb[c][1] == 0:
            continue
        def tim(d, o):      # the TIM's own bytes: header, palette block, image block
            clen = struct.unpack_from('<I', d, o + 8)[0] if struct.unpack_from('<I', d, o + 4)[0] & 8 else 0
            return d[o:o + 8 + clen + struct.unpack_from('<I', d, o + 8 + clen)[0]]
        if tim(a, ca[c][1]) == tim(b, cb[c][1]):
            with open(os.path.join(os.path.dirname(page), '%s_M%s.pvq' % (other, cam)), 'wb') as f:
                f.write(open(page, 'rb').read())
            made += 1
    return made


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('assets')
    ap.add_argument('pack')
    ap.add_argument('upscales')
    ap.add_argument('out')
    ap.add_argument('-j', type=int, default=max(1, (os.cpu_count() or 2) - 1))
    ap.add_argument('--only', default='', help='a part of TREE/Stage/RC name, or @file with one TREE/Stage/RC a line')
    a = ap.parse_args()
    pick = set(open(a.only[1:]).read().split()) if a.only.startswith('@') else None
    js = [j for j in jobs(a.assets, a.pack, a.upscales, a.out)
          if ('%s/%s/%s' % j[:3] in pick if pick is not None else a.only in '%s/%s/%s' % j[:3])]
    print('%d cameras' % len(js), flush=True)
    origins = {}
    big = []
    with Pool(a.j) as pool:
        for i, r in enumerate(pool.imap_unordered(build_camera, js)):
            origins[r['origin']] = origins.get(r['origin'], 0) + 1
            big.append((r['size'] + r.get('page_size', 0), r['bg']))
            if i % 50 == 0 or i == len(js) - 1:
                print('%d/%d %s' % (i + 1, len(js), origins), flush=True)
            if r.get('page_note'):
                print('  PAGE', r['bg'], r['page_note'], flush=True)
            if r.get('error'):
                print('  FAILED', r['bg'], r['error'], flush=True)
            if r.get('own'):
                print('  own-art pieces:', r['page'], r['own'], flush=True)
    sizes = sorted(big)
    print('bytes per camera: median %d, max %d (%s)' % (sizes[len(sizes) // 2][0], sizes[-1][0], sizes[-1][1]))
    print('pages copied to the Chris room files: %d' % twin_pages(a.assets, a.out))


if __name__ == '__main__':
    main()
