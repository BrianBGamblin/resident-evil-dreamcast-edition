"""atmos_sfx.py - the living house's sounds, cut and treated from CC0 recordings.

    python atmos_sfx.py SRC_DIR OUT_DIR [--install]

SRC_DIR holds the Freesound downloads as <cat>_<id>.wav (mono 44.1 kHz) and their
manifest.json (id, user, title, licence - every one checked CC0 on its page).
Each pick below is (category, source id, start s, length s, treatment). Treatments
make a sound read as heard from inside the mansion: thunder through walls and glass
(low-passed, the crack softened), wind at the window (band-limited, swelled in and out),
creaks from elsewhere in the house (a little distance), moans through the walls.
OUT_DIR gets 11.025 kHz mono 16-bit WAVs, named as the port loads them, and SOURCES.txt.
"""
import json
import os
import sys
import wave

import numpy as np
from scipy.signal import butter, sosfilt

FS_OUT = 11025          # all of it is muffled (walls, glass, distance): 5.5 kHz is its whole range, at half the disc reads
# Each sound must fit one sound-chip channel whole (65534 frames: audio.cpp CHIP_FRAMES_MAX), so it is
# read once and played from the chip: streamed, thunder and wind held 130 KB of main RAM while they
# played and fought the music for the drive (sweep ultA, slow drive: 55 late disc windows). The
# thunder has nothing above 2 kHz (-49 dB and less: the walls and glass took it), the wind a little
# hiss above 3.7 kHz (-24 dB) - so thunder at 4.41 kHz, 14 s, and the gusts at 7.35 kHz, 8.8 s.
# 10/19, disc 13 on the TV: the gusts "like someone is moving a shelf on carpet". The chip draws a
# straight line between samples, so a 7.35 kHz noise comes back with images of itself 3.7-11 kHz,
# barely down (-11 dB): a scrape. At 14.7 kHz the images sit 2x higher and 8 dB further down. The
# chip's 65534 frames then hold 4.4 s: each gust is the loudest 4.4 s of its 8.8 s pick, and
# dc_storm.cpp overlaps them.
RATE = {"far": 4410, "near": 4410, "wind": 14700}
WIND_LEN = 4.4
# 10/19, Brian: "lets have the lightning sound make sense with the flashing light". The strikes' cuts
# began with a roll and reached their crack 2.3-4 s in: with dc_storm.cpp's 0.7-2.2 s for the sound to
# cross, the crack came 3-6 s after the flash. Each now begins CRACK_AT s before its first crack (the
# first moment within 6 dB of its loudest), and dc_storm.cpp times the flash to it.
CRACK_AT = 0.06


def first_crack(a, fs):
    """Where the first crack's rise begins: the first point within 6 dB of the loudest, back to
    where it was 18 dB under that."""
    k = int(0.02 * fs)
    e = np.sqrt(np.convolve(a ** 2, np.ones(k) / k, "same"))
    hit = int(np.argmax(e >= 0.5 * e.max()))
    pre = np.where(e[:hit] < e[hit] / 8)[0]
    return int(pre[-1]) if len(pre) else 0

# name, source, start, length, treatment, gain trim dB
PICKS = [
    # thunder: far rolls (no crack) and nearer strikes (a crack, then the roll)
    ("thun_far1",  "thunder_717890", 129.6, 13.0, "far",   0),
    ("thun_far2",  "thunder_717845",  44.6, 13.0, "far",   0),
    ("thun_far3",  "thunder_717890",   1.8, 13.0, "far",   0),
    ("thun_far4",  "thunder_151447",  30.5, 12.0, "far",   0),
    ("thun_near1", "thunder_616987", 123.5, 14.0, "near",  0),
    ("thun_near2", "thunder_616987",  66.7, 14.0, "near",  0),
    ("thun_near3", "thunder_616987", 283.0, 14.0, "near",  0),
    ("thun_near4", "thunder_242735",  20.0,  8.0, "near",  0),
    ("thun_near5", "thunder_347562",   0.4, 14.0, "near",  0),
    # wind at the windows: a gust swells and passes (whistles, howls, rattling gusts); the shipped
    # four start where their loudest 8.8 s does inside the 12 s first auditioned
    ("wind_wh1",   "wind_69512",        2.6,  8.8, "wind",  0),
    ("wind_wh2",   "wind_728737",      14.0,  8.8, "wind",  0),
    ("wind_how1",  "wind_546871",       3.2,  8.8, "wind",  0),
    ("wind_how2",  "wind_746519",     131.0,  8.8, "wind",  0),
    ("wind_how3",  "wind_815100",      52.0,  8.8, "wind",  0),
    ("wind_gst1",  "wind_567356",      39.4,  8.8, "wind",  0),
    ("wind_gst2",  "wind_627793",     113.0,  8.8, "wind",  0),
    ("wind_gst3",  "wind_452530",      36.0,  8.8, "wind",  0),
    # 10/19: the plain rushing gusts only (Brian heard wind_how1's whistle, a steady 904 Hz tone, as "some
    # strange musical sound in the bg" once they ran back to back); two more from the same recordings,
    # their least tonal stretches (spectral peak under 60x the median in every second)
    ("wind_gst4",  "wind_627793",      46.0,  8.8, "wind",  0),
    ("wind_gst5",  "wind_567356",       2.0,  8.8, "wind",  0),
    # the old house settling: single creaks from another room or upstairs
    ("crk1",       "creak_218163",     12.2,  4.0, "creak", 0),
    ("crk2",       "creak_218163",      7.7,  4.0, "creak", 0),
    ("crk3",       "creak_218163",      3.3,  4.0, "creak", 0),
    ("crk4",       "creak_698824",     61.5,  4.0, "creak", 0),
    ("crk5",       "creak_698824",     66.7,  2.0, "creak", 0),
    ("crk6",       "creak_395108",     93.9,  2.4, "creak", 0),
    ("crk7",       "creak_395108",     87.9,  2.6, "creak", 0),
    ("crk8",       "creak_502507",      1.8,  2.6, "creak", 0),
    ("crk9",       "creak_802595",      0.0,  4.0, "creak", 0),
    ("crk10",      "creak_675785",      0.0,  4.6, "creak", 0),
]

# The game's own zombie groans, heard through a wall (not downloads: the game's files).
GAME_PICKS = [
    ("moan1", "z_unarua.wav", "wall"),
    ("moan2", "z_unarub.wav", "wall"),
]


# What ships (picked 10/18 from the audition page; Brian: "i trust you to make the best choices"):
# audition name -> disc name (8.3, in Sound/atmos/; dc_storm.cpp plays them by these names).
SHIP = {
    "thun_far1": "thf1", "thun_far2": "thf2", "thun_far3": "thf3",
    "thun_near1": "thn1", "thun_near2": "thn2", "thun_near3": "thn3", "thun_near5": "thn4",
    # (the wind gusts wnd1-4 shipped until disc 15 - Brian: "take all wind sfx out that we added")
    # 10/19, disc 12 test: Brian did not like crk1 or crk3 (shipped as crk1, crk2) - "lets get rid of it"
    "crk4": "crk1", "crk9": "crk2", "crk10": "crk3",
    "moan1": "mon1", "moan2": "mon2",
}


def install(out, dest):
    """Copy the shipping set from OUT_DIR to the disc's Sound/atmos (assets/USA/Sound/atmos)."""
    import shutil
    os.makedirs(dest, exist_ok=True)
    for src, name in SHIP.items():
        shutil.copyfile(os.path.join(out, src + ".wav"), os.path.join(dest, name + ".wav"))
    for f in os.listdir(dest):          # one dropped from the set
        if f.lower().endswith(".wav") and f[:-4] not in SHIP.values():
            os.remove(os.path.join(dest, f))
            print("removed", f)
    print("installed %d sounds in %s" % (len(SHIP), dest))


def load(path):
    w = wave.open(path)
    a = np.frombuffer(w.readframes(w.getnframes()), np.int16).astype(np.float64) / 32768.0
    return a, w.getframerate()


def load_any(path):
    """The game's WAVs: 8- or 16-bit, mono or stereo."""
    w = wave.open(path)
    n, ch, sw = w.getnframes(), w.getnchannels(), w.getsampwidth()
    raw = w.readframes(n)
    a = (np.frombuffer(raw, np.uint8).astype(np.float64) - 128) / 128 if sw == 1 else         np.frombuffer(raw, np.int16).astype(np.float64) / 32768
    return a.reshape(-1, ch).mean(axis=1), w.getframerate()


def save(path, a, fs):
    a = np.clip(a * 32767, -32768, 32767).astype(np.int16)
    w = wave.open(path, "wb")
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(fs)
    w.writeframes(a.tobytes())
    w.close()


def lp(a, fs, f, order=4):
    return sosfilt(butter(order, f, btype="low", fs=fs, output="sos"), a)


def hp(a, fs, f, order=2):
    return sosfilt(butter(order, f, btype="high", fs=fs, output="sos"), a)


def tonal(a, fs):
    """A whistle's measure: the spectrum's peak over its median, the worst second (Brian heard a
    904 Hz whistle at ~100x as "some strange musical sound")."""
    worst = 0.0
    for i in range(0, len(a) - fs + 1, fs):
        s = np.abs(np.fft.rfft(a[i:i + fs]))[50:]
        worst = max(worst, s.max() / max(np.median(s), 1e-12))
    return worst


def fades(a, fs, fin, fout):
    n_in, n_out = int(fin * fs), int(fout * fs)
    if n_in:
        a[:n_in] *= np.sin(np.linspace(0, np.pi / 2, n_in)) ** 2
    if n_out:
        a[-n_out:] *= np.cos(np.linspace(0, np.pi / 2, n_out)) ** 2
    return a


def treat(a, fs, how):
    if how == "far":            # through the walls: only the rumble gets in
        a = hp(a, fs, 28)
        a = lp(a, fs, 900, 4)
        a = fades(a, fs, 0.4, 3.0)
    elif how == "near":         # through the windows: the crack dulled, the roll full
        a = hp(a, fs, 28)
        a = lp(a, fs, 2600, 4)
        a = fades(a, fs, 0.05, 3.0)
    elif how == "wind":         # at the glass: rumble and hiss trimmed, the gust swells and dies
        a = hp(a, fs, 110)
        a = lp(a, fs, 6000, 4)
        a = fades(a, fs, 1.2, 1.8)
    elif how == "creak":        # another room / upstairs
        a = hp(a, fs, 140)
        a = lp(a, fs, 3200, 2)
        a = fades(a, fs, 0.02, 0.4)
    elif how == "wall":         # a groan in the next room: only the low voice comes through
        a = hp(a, fs, 90)
        a = lp(a, fs, 650, 4)
        a = fades(a, fs, 0.05, 0.6)
    return a


LEVELS = {"far": -20, "near": -18, "wind": -24, "creak": -24, "wall": -22}


def level(a, fs, peak_db=-3.0, rms_db=-20.0):
    """Loud part at rms_db, never over peak_db."""
    n = int(0.5 * fs)
    rms = max(np.sqrt(np.mean(a[i:i + n] ** 2)) for i in range(0, max(1, len(a) - n), n // 2))
    g = 10 ** (rms_db / 20.0) / max(rms, 1e-9)
    g = min(g, 10 ** (peak_db / 20.0) / max(np.abs(a).max(), 1e-9))
    return a * g


def resample(a, fs, to):
    if fs == to:
        return a
    a = lp(a, fs, to * 0.45, 8)
    t = np.arange(int(len(a) * to / fs)) * fs / to
    return np.interp(t, np.arange(len(a)), a)


def main(src, out):
    os.makedirs(out, exist_ok=True)
    man = {m["id"]: m for m in json.load(open(os.path.join(src, "manifest.json")))}
    lines = ["Atmosphere sounds for the RE1 Dreamcast Edition: every source is CC0 (public domain),",
             "from freesound.org; cut and treated by tools/atmos_sfx.py.", ""]
    for name, srcname, start, length, how, trim in PICKS:
        a, fs = load(os.path.join(src, srcname + ".wav"))
        seg = a[int(start * fs):int((start + length) * fs)].copy()
        if how == "wind":           # WIND_LEN s of it: of the louder half (0.25 s steps), the least whistle
            n, hop = int(WIND_LEN * fs), int(0.25 * fs)
            starts = list(range(0, len(seg) - n + 1, hop))
            power = [np.mean(seg[i:i + n] ** 2) for i in starts]
            loud = [i for i, p in zip(starts, power) if p >= 0.5 * max(power)]
            best = min(loud, key=lambda i: tonal(lp(hp(seg[i:i + n], fs, 110), fs, 6000, 4), fs))
            seg, start, length = seg[best:best + n].copy(), start + best / fs, WIND_LEN
        if how == "near":           # the crack CRACK_AT s in, the same length after it
            c = first_crack(treat(seg.copy(), fs, how), fs)
            start = max(0.0, start + c / fs - CRACK_AT)
            seg = a[int(start * fs):int((start + length) * fs)].copy()
        seg = treat(seg, fs, how)
        seg = level(seg, fs, rms_db=LEVELS[how]) * 10 ** (trim / 20.0)
        rate = RATE.get(how, FS_OUT)
        seg = resample(seg, fs, rate)
        assert len(seg) <= 65534, (name, len(seg))
        save(os.path.join(out, name + ".wav"), seg, rate)
        sid = srcname.split("_")[-1]
        m = man.get(sid, {})
        lines.append("%-12s <- freesound %s \"%s\" by %s (%s), %.1f-%.1f s, %s" % (
            name, sid, m.get("title", "?"), m.get("user", "?"), m.get("lic", "?"), start, start + length, how))
        print(lines[-1])
    game_sound = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "cd_root", "USA", "Sound")
    for name, fn, how in GAME_PICKS:
        a, fs = load_any(os.path.join(game_sound, fn))
        a = np.concatenate([np.zeros(int(0.05 * fs)), a, np.zeros(int(0.6 * fs))])
        a = level(treat(a, fs, how), fs, rms_db=LEVELS[how])
        save(os.path.join(out, name + ".wav"), resample(a, fs, FS_OUT), FS_OUT)
        lines.append("%-12s <- the game's own %s, %s" % (name, fn, how))
        print(lines[-1])
    open(os.path.join(out, "SOURCES.txt"), "w", newline="\n").write("\n".join(lines) + "\n")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
    if "--install" in sys.argv:
        install(sys.argv[2], os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "assets", "USA", "Sound", "atmos"))
