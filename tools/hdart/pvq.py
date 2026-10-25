"""pvq.py - pictures in the Dreamcast's own compressed texture format (PVR VQ), as .pvq files.

The PowerVR reads a VQ texture as a 256-entry codebook of 2x2 texel blocks followed by one byte
per block, both in its twiddled order: 2 KB plus a quarter of a byte a texel, so a 1024x512
picture is 130 KB of video memory where 16-bit texels would be 1 MB. The chip expands it as it
draws; the console's CPU never touches the texels.

A .pvq file (src/platform/dreamcast/dc_sharp.cpp reads it):
    0  'PVQ1'
    4  u16 width, height     the picture the game uploads (320x240, 316x236, a 256x256 page ...)
    8  u16 texW, texH        the texture (powers of two), at twice that size
   12  u16 format            0 RGB565, 1 ARGB1555 (one bit of see-through)
   14  u16 scale             log2 of texture texels per game texel (1 = twice)
   16  u32 dataSize          codebook + indices, what the chip is given
   20  u32 packedSize        zlib stream that follows (0 = stored as it is)
   24  ...
"""
import struct
import zlib

import numpy as np

FMT_RGB565, FMT_ARGB1555 = 0, 1


def _twid_bits(n):
    v = np.arange(n, dtype=np.uint32)
    r = np.zeros(n, np.uint32)
    for b in range(11):
        r |= ((v >> b) & 1) << (2 * b)
    return r


def twiddle_index(w, h):
    """Position of block (x, y) of a w x h grid in the chip's order: a run of min x min squares,
    each twiddled with y in the even bits and x in the odd ones (MarniDX_PVR.cpp, TwidIndex)."""
    m = min(w, h)
    t = _twid_bits(m)
    x = np.arange(w)
    y = np.arange(h)
    col = (t[x & (m - 1)] << 1) + (x // m).astype(np.uint32) * m * m
    row = t[y & (m - 1)] + (y // m).astype(np.uint32) * m * m
    return row[:, None] + col[None, :]


def kmeans(x, k=256, iters=40, seed=1, weight=None):
    """k-means with k-means++ seeding. x: n x d float32. -> (centres k x d, labels n)."""
    rng = np.random.default_rng(seed)
    n = len(x)
    samp = x[rng.choice(n, min(n, 16000), replace=False)]
    c = np.empty((k, x.shape[1]), np.float32)
    c[0] = samp[rng.integers(len(samp))]
    d2 = ((samp - c[0]) ** 2).sum(1)
    for i in range(1, k):
        tot = d2.sum()
        j = rng.choice(len(samp), p=d2 / tot) if tot > 0 else rng.integers(len(samp))
        c[i] = samp[j]
        d2 = np.minimum(d2, ((samp - c[i]) ** 2).sum(1))
    xx = (x * x).sum(1)[:, None]
    w = np.ones(n, np.float32) if weight is None else weight.astype(np.float32)
    for _ in range(iters):
        a = (xx - 2 * x @ c.T + (c * c).sum(1)[None, :]).argmin(1)
        cnt = np.bincount(a, weights=w, minlength=k)
        s = np.zeros_like(c)
        np.add.at(s, a, x * w[:, None])
        live = cnt > 0
        c[live] = s[live] / cnt[live, None]
        if not live.all():
            d = (xx[:, 0] - 2 * (x * c[a]).sum(1) + (c[a] * c[a]).sum(1))
            far = np.argsort(d)[::-1][:int((~live).sum())]
            c[~live] = x[far]
    a = (xx - 2 * x @ c.T + (c * c).sum(1)[None, :]).argmin(1)
    return c, a


def _blocks(img):
    """H x W x C -> (H/2 * W/2) x (4*C), texels in the codebook's order (0,0) (0,1) (1,0) (1,1)
    as (x, y): x in the odd bit, y in the even one."""
    h, w, ch = img.shape
    b = img.reshape(h // 2, 2, w // 2, 2, ch)          # by, ty, bx, tx, c
    b = b.transpose(0, 2, 3, 1, 4)                      # by, bx, tx, ty, c  -> texel index tx*2+ty
    return b.reshape(-1, 4 * ch)


def _unblocks(blocks, h, w, ch):
    b = blocks.reshape(h // 2, w // 2, 2, 2, ch).transpose(0, 3, 1, 2, 4)
    return b.reshape(h, w, ch)


def _pack565(rgb):
    r, g, b = (np.round(rgb[..., i]).clip(0, 255).astype(np.uint16) for i in range(3))
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def _pack1555(rgba):
    r, g, b = (np.round(rgba[..., i]).clip(0, 255).astype(np.uint16) for i in range(3))
    a = (rgba[..., 3] >= 128).astype(np.uint16)
    return (a << 15) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3)


def _q565(rgb):
    return np.stack([np.round(rgb[..., 0] * 31 / 255) * 255 / 31,
                     np.round(rgb[..., 1] * 63 / 255) * 255 / 63,
                     np.round(rgb[..., 2] * 31 / 255) * 255 / 31], -1)


def _q555(rgb):
    return np.round(rgb * 31 / 255) * 255 / 31


# A decorrelated colour space for the clustering: chroma counts a little more than RGB distance
# gives it, so a small saturated detail (stained glass) keeps a codeword of its own.
_YCC = np.array([[0.299, 0.587, 0.114], [-0.169, -0.331, 0.5], [0.5, -0.419, -0.081]], np.float32)
_CHROMA = 1.4


def _to_space(rgb):
    y = rgb @ _YCC.T
    y[..., 1:] *= _CHROMA
    return y


def _from_space(y):
    y = y.copy()
    y[..., 1:] /= _CHROMA
    return y @ np.linalg.inv(_YCC).T


def encode(img, content=None, alpha=False, iters=40, learn=None):
    """img: texH x texW x 3 (or 4 with alpha 0/255) float, powers of two. content: (w, h) of the
    part that is ever sampled - the clustering learns from it alone. learn: (x0, x1) narrows that
    to the columns a texture draws from (one palette of a two-palette model draws only its half,
    and the codebook is then spent on it). -> (data bytes, decoded img)"""
    th, tw, ch = img.shape
    if content is None:
        content = (tw, th)
    cw, chh = min(tw, content[0] + 2), min(th, content[1] + 2)   # + the edge smoothing reads
    cw += cw & 1
    chh += chh & 1
    lx0, lx1 = (0, cw) if learn is None else (max(0, learn[0] - 2) & ~1, min(cw, learn[1] + 2))
    rgb = img[..., :3].astype(np.float32)
    sp = _to_space(rgb)
    if alpha:
        a = (img[..., 3:4] >= 128).astype(np.float32) * 255.0
        # see-through texels: their colour is only seen blended at an edge, so it matters less
        sp = np.concatenate([sp * (0.35 + 0.65 * a / 255.0), a * 3.0], -1)
    full = _blocks(sp)
    learn = _blocks(np.ascontiguousarray(sp[:chh, lx0:lx1]))
    c, _ = kmeans(learn, 256, iters)
    nch = sp.shape[-1]
    cb = c.reshape(256, 4, nch)
    if alpha:
        av = (cb[..., 3] >= 1.5 * 255).astype(np.float32)          # alpha was scaled by 3
        col = _from_space(cb[..., :3] / (0.35 + 0.65 * av[..., None]))
        col = _q555(col.clip(0, 255))
        words = _pack1555(np.concatenate([col, av[..., None] * 255], -1))
        back = np.concatenate([_to_space(col) * (0.35 + 0.65 * av[..., None]), av[..., None] * 765], -1)
    else:
        col = _q565(_from_space(cb).clip(0, 255))
        words = _pack565(col)
        back = _to_space(col)
    back = back.reshape(256, -1).astype(np.float32)
    xx = (full * full).sum(1)[:, None]
    idx = np.empty(len(full), np.int64)
    for s in range(0, len(full), 65536):
        f = full[s:s + 65536]
        idx[s:s + 65536] = (xx[s:s + 65536] - 2 * f @ back.T + (back * back).sum(1)[None, :]).argmin(1)
    grid = idx.reshape(th // 2, tw // 2)
    order = twiddle_index(tw // 2, th // 2)
    out = np.empty(grid.size, np.uint8)
    out[order.reshape(-1)] = grid.reshape(-1)
    data = words.astype('<u2').tobytes() + out.tobytes()
    if alpha:
        dec = np.concatenate([col, av[..., None] * 255], -1).reshape(256, -1)[idx]
        dec = _unblocks(dec, th, tw, 4)
    else:
        dec = _unblocks(col.reshape(256, -1)[idx], th, tw, 3)
    return data, dec


def write(path, data, width, height, tex_w, tex_h, fmt, scale=1):
    packed = zlib.compress(data, 9)
    with open(path, 'wb') as f:
        f.write(b'PVQ1')
        f.write(struct.pack('<6H2I', width, height, tex_w, tex_h, fmt, scale, len(data), len(packed)))
        f.write(packed)
    return 24 + len(packed)


def pot(n):
    p = 8
    while p < n:
        p *= 2
    return p
