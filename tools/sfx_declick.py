"""sfx_declick.py - clean the ticks out of the game's footstep sounds.

    python sfx_declick.py [--check] [glob ...]       default: the player's footsteps, ft_*.wav

Brian, disc 12: "in the room where we first see a zombie, that hallway area and the piano room the
feet have a little click sound happening after each footstep ... it should be cleaner feet, like
they need a de-crackle pass". The clicks are in the game's own recordings: ft_wdA/ft_wdB (the wood
floors of the tea room, the west corridor, the bar and a dozen more) carry two small ticks each,
-36 dBFS, a quarter second after the step has died away (and the tape's hiss before it lands).
Many of the other floors have the same.

Each sound keeps its step and its natural decay. Before the step lands and after its decay has
fallen 32 dB under its loudest and stayed there for 40 ms, the sound fades to silence (5 ms in,
30 ms out), so a tick or crackle in the quiet either side is gone. A sound with a second loud
event later on (a splash, two steps in one file) is left as it is. Length and timing are
unchanged.

The originals are kept in backups/re1-goda/sound_orig (taken once, never overwritten) and every
run starts from them, so it can be run again after a change. Writes assets/USA/Sound and drops
cd_root's .usa.stamp (make_disc.sh copies the tree only when its size changes; these do not).
--check only reports what it would do.
"""
import glob
import os
import shutil
import sys
import wave

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))                 # RE1-GODA
SOUND = os.path.join(ROOT, "assets", "USA", "Sound")
ORIG = os.environ.get("RE1_SOUND_ORIG") or os.path.join(os.path.expanduser("~"), "backups", "re1-goda", "sound_orig")   # the builder keeps them in its own folder
STAMP = os.path.join(ROOT, "cd_root", ".usa.stamp")
SKIP = ("ft_swima", "ft_swimb", "ft_spa", "ft_spb")    # water: one long sound, not a step

BLOCK_MS, FLOOR_DB, HOLD_MS, SECOND_DB = 5, 32, 40, 24
FADE_IN_MS, FADE_OUT_MS = 5, 30


def clean(a, sr):
    """a: int16 mono. Returns (cleaned, note)."""
    blk = sr * BLOCK_MS // 1000
    n = len(a) // blk
    x = a.astype(np.float64)
    env = np.array([20 * np.log10(np.sqrt(np.mean(x[i * blk:(i + 1) * blk] ** 2)) + 1e-9) for i in range(n)])
    top = int(np.argmax(env))
    peak = env[top]
    thr = peak - FLOOR_DB
    onset = int(np.argmax(env >= peak - 30))
    hold = HOLD_MS // BLOCK_MS
    end = None
    for b in range(top, n - 1):
        if (env[b:b + hold] < thr).all():
            end = b
            break
    if end is None:
        return a, "no quiet tail"
    if end + 1 < n and env[end:].max() > peak - SECOND_DB:
        return a, "a second event at %.2fs: left alone" % ((end + int(np.argmax(env[end:]))) * BLOCK_MS / 1000)
    g = np.ones(len(a))
    i0 = max(0, onset * blk - sr * FADE_IN_MS // 1000)
    g[:i0] = 0
    g[i0:onset * blk] = np.linspace(0, 1, onset * blk - i0, endpoint=False)
    e0, e1 = end * blk, min(len(a), end * blk + sr * FADE_OUT_MS // 1000)
    g[e0:e1] = np.linspace(1, 0, e1 - e0)
    g[e1:] = 0
    out = np.round(x * g).astype(np.int16)
    return out, "quiet before %.3fs and after %.3fs" % (i0 / sr, e1 / sr)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    check = "--check" in sys.argv
    pats = args or ["ft_*.wav"]
    names = sorted({os.path.basename(f) for p in pats for f in glob.glob(os.path.join(SOUND, p))})
    os.makedirs(ORIG, exist_ok=True)
    done = 0
    for name in names:
        if os.path.splitext(name)[0].lower() in SKIP:
            print("%-14s skipped (water)" % name)
            continue
        src = os.path.join(ORIG, name)
        if not os.path.exists(src):
            shutil.copy2(os.path.join(SOUND, name), src)
        w = wave.open(src)
        p = w.getparams()
        if p.nchannels != 1 or p.sampwidth != 2:
            print("%-14s skipped (%d ch, %d-bit)" % (name, p.nchannels, p.sampwidth * 8))
            continue
        a = np.frombuffer(w.readframes(p.nframes), "<i2")
        w.close()
        out, note = clean(a, p.framerate)
        print("%-14s %s" % (name, note))
        if check or out is a:
            continue
        with wave.open(os.path.join(SOUND, name), "wb") as o:
            o.setparams(p)
            o.writeframes(out.astype("<i2").tobytes())
        done += 1
    if done and not check and os.path.exists(STAMP):
        os.remove(STAMP)
    print("%d cleaned%s" % (done, " (check only)" if check else ""))


if __name__ == "__main__":
    main()
