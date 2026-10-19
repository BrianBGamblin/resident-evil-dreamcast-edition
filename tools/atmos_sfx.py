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
    # wind at the windows: a gust swells and passes (whistles, howls, rattling gusts)
    ("wind_wh1",   "wind_69512",        0.0, 12.0, "wind",  0),
    ("wind_wh2",   "wind_728737",      14.0, 12.0, "wind",  0),
    ("wind_how1",  "wind_546871",       0.0, 12.0, "wind",  0),
    ("wind_how2",  "wind_746519",     131.0, 12.0, "wind",  0),
    ("wind_how3",  "wind_815100",      52.0, 12.0, "wind",  0),
    ("wind_gst1",  "wind_567356",      37.0, 12.0, "wind",  0),
    ("wind_gst2",  "wind_627793",     110.0, 12.0, "wind",  0),
    ("wind_gst3",  "wind_452530",      36.0, 12.0, "wind",  0),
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
    "wind_wh1": "wnd1", "wind_how1": "wnd2", "wind_gst1": "wnd3", "wind_gst2": "wnd4",
    "crk1": "crk1", "crk3": "crk2", "crk4": "crk3", "crk9": "crk4", "crk10": "crk5",
    "moan1": "mon1", "moan2": "mon2",
}


def install(out, dest):
    """Copy the shipping set from OUT_DIR to the disc's Sound/atmos (assets/USA/Sound/atmos)."""
    import shutil
    os.makedirs(dest, exist_ok=True)
    for src, name in SHIP.items():
        shutil.copyfile(os.path.join(out, src + ".wav"), os.path.join(dest, name + ".wav"))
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
        a = lp(a, fs, 5000, 4)
        a = fades(a, fs, 3.0, 4.5)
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
        seg = treat(seg, fs, how)
        seg = level(seg, fs, rms_db=LEVELS[how]) * 10 ** (trim / 20.0)
        seg = resample(seg, fs, FS_OUT)
        save(os.path.join(out, name + ".wav"), seg, FS_OUT)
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
