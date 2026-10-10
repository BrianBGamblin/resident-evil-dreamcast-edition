# make_title.py - the Dreamcast Edition title picture.
#   python dc/make_title.py            (from port\; writes ..\title_out\title.pix and a preview .png)
# Takes the plain "RESIDENT EVIL" title of the PC game (assets/USA/Data/TITLE.PIX, 320x240, 15-bit)
# and sets "DREAMCAST EDITION" above the logo in the brushed grey capitals the Director's Cut title
# has its own line in. make_disc.sh puts the result on the disc in place of the game's title.pix.
# Game art is never committed: this script is, its output is not.
import os, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..'))
SRC = os.path.join(ROOT, 'assets', 'USA', 'Data', 'TITLE.PIX')
OUT = os.path.join(ROOT, 'title_out')
TEXT = 'DREAMCAST EDITION'
W, H, S = 320, 240, 8            # S = oversampling
LEFT, RIGHT = 44, 278            # the line's extent, as "DIRECTOR'S CUT" sits over the logo
TOP, CAP = 40, 17                # top of the capitals and their height


def load(path):
    a = np.fromfile(path, dtype='<u2').reshape(H, W)
    return a, np.dstack([(a & 31) << 3, ((a >> 5) & 31) << 3, ((a >> 10) & 31) << 3]).astype(np.float32)


def text_mask():
    font = ImageFont.truetype('ariblk.ttf', 200)
    box = font.getbbox(TEXT)
    im = Image.new('L', (box[2] - box[0] + 40, box[3] - box[1] + 40), 0)
    ImageDraw.Draw(im).text((20 - box[0], 20 - box[1]), TEXT, font=font, fill=255)
    im = im.crop(im.getbbox())
    return im.resize(((RIGHT - LEFT) * S, CAP * S), Image.LANCZOS)


def main():
    raw, rgb = load(SRC)
    big = Image.new('L', (W * S, H * S), 0)
    big.paste(text_mask(), (LEFT * S, TOP * S))
    face = np.asarray(big.resize((W, H), Image.BOX), dtype=np.float32) / 255.0
    # the dark edge under and to the right of each letter
    shadow = np.asarray(big.filter(ImageFilter.GaussianBlur(S * 0.9)).resize((W, H), Image.BOX), dtype=np.float32) / 255.0
    shadow = np.roll(np.roll(shadow, 1, axis=0), 1, axis=1)

    # brushed metal: lighter at the top of the capitals, with fine horizontal streaks
    rng = np.random.RandomState(1996)
    y = np.clip((np.arange(H) - TOP) / float(CAP), 0, 1)
    tone = 132 - 62 * y + rng.uniform(-14, 14, H)
    streak = rng.uniform(-7, 7, (H, W))
    streak = (streak + np.roll(streak, 1, 1) + np.roll(streak, 2, 1) + np.roll(streak, 3, 1)) / 4
    metal = np.clip(tone[:, None] + streak, 30, 170)
    metal = np.dstack([metal * 0.97, metal * 0.97, metal * 1.06])

    out = rgb * (1 - 0.75 * np.clip(shadow, 0, 1))[:, :, None]
    alpha = (face * 0.88)[:, :, None]            # the picture shows through a little, as in the original
    out = out * (1 - alpha) + metal * alpha
    out = np.clip(out, 0, 255)

    q = (out / 8).astype(np.uint16)
    pix = q[:, :, 0] | (q[:, :, 1] << 5) | (q[:, :, 2] << 10)
    touched = (face > 0) | (shadow > 0.01)
    res = np.where(touched, pix | (raw & 0x8000), raw).astype('<u2')   # untouched pixels stay bit for bit

    os.makedirs(OUT, exist_ok=True)
    res.tofile(os.path.join(OUT, 'title.pix'))
    prev = np.dstack([(res & 31) << 3, ((res >> 5) & 31) << 3, ((res >> 10) & 31) << 3]).astype(np.uint8)
    Image.fromarray(prev).resize((W * 3, H * 3), Image.NEAREST).save(os.path.join(OUT, 'title_preview.png'))
    print('wrote', os.path.join(OUT, 'title.pix'))


if __name__ == '__main__':
    sys.exit(main())
