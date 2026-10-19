"""aica_reverb.py - room echo on the Dreamcast sound chip's own DSP.

The AICA has a 128-step DSP that every channel can send into (channel register
0x20: ISEL = which MIXS input, IMXL = send level) and whose outputs EFREG0..15 are
mixed into the speakers at their own level (0x2000 + 4n: EFSDL, EFPAN). Its delay
memory is a ring in sound RAM (0x2804: RBP in 2 KB units, RBL = 8K << n words).

This tool:
  * builds one reverb program (predelay -> 6 damped combs -> 2 allpasses per side)
    and a coefficient/address set per ROOM KIND (size, decay, damping, level);
  * runs it on a bit-exact copy of the DSP (Flycast's interpreter, numba) to check
    decay times and headroom, and renders WAVs of the game's own sounds through it;
  * writes the C tables for the port (src/platform/dreamcast/dc_reverb_prog.h).

    python aica_reverb.py header OUT.h
    python aica_reverb.py check                 # RT60 / peak per room kind
    python aica_reverb.py render IN.wav OUT_DIR # IN through every room kind

Semantics followed (Flycast core/hw/aica/dsp_interp.cpp == MAME aicadsp.cpp):
  - one MAC per step: ACC = X*Y>>12 + B; what a step stores (TWT, MWT, EWT) is
    SHIFTED = the PREVIOUS step's ACC (saturated to 24 bits);
  - memory reads/writes only on odd steps; a read (MRD at step n) reaches MEMS
    through IWT at step n+2;
  - TEMP and the delay ring are addressed relative to MDEC_CT, which goes down by
    one each sample: a TEMP slot written at TWA is read back next sample at TWA+1,
    a delay line written at W is read L samples later at W+L.
"""
import math
import sys
import wave

import numpy as np

FS = 44100
RING_WORDS = 32768          # RBL = 2
RBL_CODE = 2

# ---------------------------------------------------------------- the program

COMBS = (1116, 1277, 1356, 1491, 1557, 1617)        # Freeverb's, at 44.1 kHz
AP_L = (556, 341)
AP_R = (579, 364)                                    # +23: the right side decorrelated
AP_G = 0.5
SIGN_R = (1, -1, 1, -1, 1, -1)                       # right sum orthogonal to the left one

# ROOM KINDS: size scales the combs, rt60 in seconds, damp 0..1 (high = dull walls),
# pre = predelay ms, wet = EFSDL 0..15 (each step 3 dB). Index = the value the port sends.
KINDS = [
    # name        size  rt60  damp  pre  wet
    ("off",       1.00, 0.00, 0.50,  0,  0),
    ("closet",    0.55, 0.45, 0.55,  2, 12),
    ("room",      0.80, 0.90, 0.45,  6, 13),
    ("hall",      1.45, 2.60, 0.30, 24, 15),
    ("stone",     1.15, 2.00, 0.20, 12, 15),
    ("metal",     0.70, 1.20, 0.15,  4, 13),
    ("outdoor",   1.20, 0.55, 0.60, 30, 10),
]

GAIN_IN = 0.20               # input into the combs
GAIN_OUT = 0.50              # each comb into a side


def coef13(c):
    v = int(round(c * 4096))
    return max(-4096, min(4095, v))


class Prog:
    """Steps as field dicts; one MAC per step. Coefficients live in COEF[step]."""

    def __init__(self):
        self.steps = []

    def at(self, i):
        while len(self.steps) <= i:
            self.steps.append({})
        return self.steps[i]

    def put(self, i, **f):
        s = self.at(i)
        for k, v in f.items():
            if k in s and s[k] != v:
                raise ValueError("step %d: %s set twice (%r, %r)" % (i, k, s[k], v))
            s[k] = v
        if ("MRD" in s or "MWT" in s) and i % 2 == 0:
            raise ValueError("step %d: memory access on an even step" % i)


def build(kind):
    """The program for one room kind: (steps, coef[128], madrs[64], wet)."""
    name, size, rt60, damp, pre_ms, wet = kind
    combs = [max(64, int(round(n * size))) for n in COMBS]
    pre = max(1, int(round(pre_ms * FS / 1000.0)))

    # ---- delay lines in the ring: each owns [w, w+len]; written at w, read at w+len
    madrs = []
    lines = {}
    base = 0

    def line(key, length):
        nonlocal base
        lines[key] = (len(madrs), len(madrs) + 1)     # MASA of the write, of the read
        madrs.extend([base, base + length])
        base += length + 1

    line("pre", pre)
    for k, n in enumerate(combs):
        line("c%d" % k, n)
    for k, n in enumerate(AP_L):
        line("l%d" % k, n)
    for k, n in enumerate(AP_R):
        line("r%d" % k, n)
    assert base <= RING_WORDS, base

    # per-comb feedback for one decay time: g = 10^(-3 L / (fs RT60))
    fb = [10 ** (-3.0 * n / (FS * rt60)) if rt60 > 0 else 0.0 for n in combs]

    p = Prog()
    coef = [0] * 128

    def op(i, x=None, y=None, b=None, tra=None, **f):
        """x: ("mems", n) | ("temp", n) | ("mixs", 0); y: a coefficient; b: None | "acc" | "temp"."""
        if x is not None:
            kind_, n = x
            if kind_ == "mems":
                p.put(i, XSEL=1, IRA=n)
            elif kind_ == "mixs":
                p.put(i, XSEL=1, IRA=0x20)
            else:
                p.put(i, TRA=n)
        if tra is not None:
            p.put(i, TRA=tra)
        if y is not None:
            coef[i] = coef13(y)
            p.put(i, YSEL=1)
        if b == "acc":
            p.put(i, BSEL=1)
        elif b == "temp":
            p.put(i, BT=1)
        if f:
            p.put(i, **f)

    ONE = 4095 / 4096
    # MEMS: 0 predelay tap, 1..6 comb taps, 7..8 left allpass taps, 9..10 right ones.
    # TEMP: 0 the input; 2,4..12 comb lowpass state (kept: read back next sample one up,
    # hence two apart); 20/21 the side sums; 22 allpass w; 24/25 between the allpasses.
    T_IN, T_SL, T_SR, T_W, T_Y = 0, 20, 21, 22, 24
    T_LP = [2 + 2 * k for k in range(6)]

    # input: step 0 computes in*gin, step 1 stores it
    op(0, x=("mixs", 0), y=GAIN_IN)
    op(1, TWT=1, TWA=T_IN)

    # reads on odd steps 1..21, each in MEMS from two steps later (IWT)
    reads = [("pre", 0)] + [("c%d" % k, 1 + k) for k in range(6)] +             [("l0", 7), ("l1", 8), ("r0", 9), ("r1", 10)]
    s = 1
    for key, slot in reads:
        op(s, MRD=1, MASA=lines[key][1])
        op(s + 2, IWT=1, IWA=slot)
        s += 2
    # s = 23: the last IWT; MEMS complete from 24

    # predelay write at 23: SHIFTED = step 22's ACC = TEMP[in] (exact: X*0 + B)
    op(22, x=("temp", T_IN), y=0.0, b="temp")
    op(23, MWT=1, MASA=lines["pre"][0])

    # combs: c0 odd .. c4 odd, c4 = the next comb's c0
    s = 25
    for k in range(6):
        op(s, x=("temp", T_LP[k] + 1), y=damp)                     # D * lp(last sample)
        op(s + 1, x=("mems", 1 + k), y=1.0 - damp, b="acc")         # + (1-D) * y = lp
        op(s + 2, TWT=1, TWA=T_LP[k])                               # lp kept
        op(s + 2, x=("mems", 0), y=ONE)                             # ACC = predelay tap
        op(s + 3, x=("temp", T_LP[k]), y=fb[k], b="acc")            # + fb * lp
        op(s + 4, MWT=1, MASA=lines["c%d" % k][0])                  # into the comb
        s += 4
    # s = 49: odd, its MAC free

    for tsum, signs in ((T_SL, (1,) * 6), (T_SR, SIGN_R)):
        for k in range(6):
            op(s, x=("mems", 1 + k), y=GAIN_OUT * signs[k], b=("acc" if k else None))
            s += 1
        op(s, TWT=1, TWA=tsum)
    s += 1

    # allpasses: w = x - g d ; y = d + g w   (x in TEMP, d in MEMS)
    def allpass(s, tx, mems, key, t_out=None, ewa=None):
        if s % 2 == 1:
            s += 1                                                  # so that the write lands odd
        op(s, x=("mems", mems), y=-AP_G, b="temp", tra=tx)          # w
        op(s + 1, MWT=1, MASA=lines[key][0], TWT=1, TWA=T_W)
        op(s + 1, x=("mems", mems), y=ONE)                          # ACC = d
        op(s + 2, x=("temp", T_W), y=AP_G, b="acc")                 # y
        if ewa is None:
            op(s + 3, TWT=1, TWA=t_out)
        else:
            op(s + 3, EWT=1, EWA=ewa)
        return s + 4

    s = allpass(s, T_SL, 7, "l0", t_out=T_Y)
    s = allpass(s, T_Y, 8, "l1", ewa=0)
    s = allpass(s, T_SR, 9, "r0", t_out=T_Y + 1)
    s = allpass(s, T_Y + 1, 10, "r1", ewa=1)
    assert len(p.steps) <= 128, len(p.steps)
    while len(p.steps) < 128:
        p.steps.append({})
    return p.steps, coef, madrs + [0] * (64 - len(madrs)), wet


def encode(steps):
    """4 x 16-bit words per step (MPRO, 0x3400 + 16*step, one per 32-bit register)."""
    out = []
    for st in steps:
        if not st:
            out += [0, 0, 0, 0]
            continue
        g = lambda k, d=0: int(st.get(k, d))
        # B is zero unless the step asks for ACC (BSEL) or TEMP[TRA] ("BT")
        zero = 0 if (st.get("BSEL") or st.get("BT")) else 1
        w0 = (g("TRA") << 9) | (g("TWT") << 8) | (g("TWA") << 1)
        w1 = (g("XSEL") << 15) | (g("YSEL") << 13) | (g("IRA") << 7) | (g("IWT") << 6) | (g("IWA") << 1)
        w2 = (g("TABLE") << 15) | (g("MWT") << 14) | (g("MRD") << 13) | (g("EWT") << 12) | \
             (g("EWA") << 8) | (g("ADRL") << 7) | (g("FRCL") << 6) | (g("SHIFT") << 4) | \
             (g("YRL") << 3) | (g("NEGB") << 2) | (zero << 1) | g("BSEL")
        w3 = (g("NOFL") << 15) | (g("MASA") << 9) | (g("ADREB") << 8) | (g("NXADR") << 7)
        out += [w0, w1, w2, w3]
    return out


# ---------------------------------------------------------------- the DSP itself

def _pack(val):
    sign = (val >> 23) & 1
    temp = (val ^ (val << 1)) & 0xFFFFFF
    exponent = 0
    for _ in range(12):
        if temp & 0x800000:
            break
        temp <<= 1
        exponent += 1
    if exponent < 12:
        val <<= exponent
    else:
        val <<= 11
    val = (val >> 11) & 0x7FF
    val |= sign << 15
    val |= exponent << 11
    return val & 0xFFFF


def _unpack(val):
    sign = (val >> 15) & 1
    exponent = (val >> 11) & 0xF
    mantissa = val & 0x7FF
    uval = mantissa << 11
    uval |= sign << 22
    if exponent > 11:
        exponent = 11
    else:
        uval ^= 1 << 22
    uval |= sign << 23
    uval = (uval << 8) & 0xFFFFFFFF
    if uval & 0x80000000:
        uval -= 1 << 32
    uval >>= 8
    uval >>= exponent
    return uval


try:
    from numba import njit
except ImportError:          # slow but correct
    def njit(*a, **k):
        return (lambda f: f) if not (a and callable(a[0])) else a[0]

_pack_j = njit(cache=True)(_pack)
_unpack_j = njit(cache=True)(_unpack)


@njit(cache=True)
def _run(mpro, coef, madrs, mixs0, rbl):
    n = mixs0.shape[0]
    out = np.zeros((n + 1, 2), np.int32)       # the last row: the largest value stored (headroom)
    peak = 0
    temp = np.zeros(128, np.int64)
    mems = np.zeros(32, np.int64)
    ring = np.full(rbl + 1, 0x6000, np.int64)    # packed words: 0x6000 is zero (0x0000 is +0.5)
    efreg = np.zeros(16, np.int64)
    ct = 1
    for t in range(n):
        acc = 0
        frc = 0
        yreg = 0
        adrs = 0
        memval = np.zeros(4, np.int64)
        for step in range(128):
            w0 = mpro[step * 4]
            w1 = mpro[step * 4 + 1]
            w2 = mpro[step * 4 + 2]
            w3 = mpro[step * 4 + 3]
            if w0 == 0 and w1 == 0 and w2 == 0 and w3 == 0:
                x = temp[ct & 0x7F]
                acc = ((x * frc) >> 12) + x
                continue
            tra = (w0 >> 9) & 0x7F
            twt = (w0 >> 8) & 1
            xsel = (w1 >> 15) & 1
            ysel = (w1 >> 13) & 3
            ira = (w1 >> 7) & 0x3F
            iwt = (w1 >> 6) & 1
            ewt = (w2 >> 12) & 1
            adrl = (w2 >> 7) & 1
            frcl = (w2 >> 6) & 1
            shift = (w2 >> 4) & 3
            yrl = (w2 >> 3) & 1
            negb = (w2 >> 2) & 1
            zero = (w2 >> 1) & 1
            bsel = w2 & 1
            if ira <= 0x1F:
                inputs = mems[ira]
            elif ira <= 0x2F:
                inputs = (mixs0[t] << 4) if ira == 0x20 else 0
            else:
                inputs = 0
            if iwt:
                mems[(w1 >> 1) & 0x1F] = memval[step & 3]
            if not zero:
                b = acc if bsel else temp[(tra + ct) & 0x7F]
                if negb:
                    b = -b
            else:
                b = 0
            x = inputs if xsel else temp[(tra + ct) & 0x7F]
            if ysel == 0:
                y = frc
            elif ysel == 1:
                c = coef[step]
                if c >= 0x8000:
                    c -= 0x10000
                y = c >> 3
            elif ysel == 2:
                y = yreg >> 11
            else:
                y = (yreg >> 4) & 0x0FFF
            if yrl:
                yreg = inputs
            if shift == 0 or shift == 3:
                shifted = acc
            else:
                shifted = acc << 1
            if (twt or ((w2 >> 14) & 1)) and abs(shifted) > peak:
                peak = abs(shifted)
            if shift < 2:
                if shifted > 0x7FFFFF:
                    shifted = 0x7FFFFF
                elif shifted < -0x800000:
                    shifted = -0x800000
            acc = ((x * y) >> 12) + b
            if twt:
                temp[(((w0 >> 1) & 0x7F) + ct) & 0x7F] = shifted
            if frcl:
                frc = (shifted & 0x0FFF) if shift == 3 else (shifted >> 11)
            if step & 1:
                mwt = (w2 >> 14) & 1
                mrd = (w2 >> 13) & 1
                if mrd or mwt:
                    table = (w2 >> 15) & 1
                    masa = (w3 >> 9) & 0x3F
                    addr = madrs[masa]
                    if (w3 >> 8) & 1:
                        addr += adrs & 0x0FFF
                    if (w3 >> 7) & 1:
                        addr += 1
                    if not table:
                        addr = (addr + ct) & rbl
                    else:
                        addr &= 0xFFFF
                    if mrd:
                        memval[(step + 2) & 3] = _unpack_j(ring[addr % (rbl + 1)])
                    if mwt:
                        ring[addr % (rbl + 1)] = _pack_j(shifted)
            if adrl:
                adrs = (shifted >> 12) if shift == 3 else (inputs >> 16)
            if ewt:
                v = shifted >> 8
                efreg[(w2 >> 8) & 0xF] = v
        out[t, 0] = efreg[0]
        out[t, 1] = efreg[1]
        ct -= 1
        if ct == 0:
            ct = rbl + 1
    out[n, 0] = peak
    return out


SEND_DB = -3.0               # IMXL 13: every channel's send into the DSP (dc_reverb.cpp)


def run(kind, mono16, send_db=SEND_DB):
    """mono16: int16 samples at 44.1 kHz as a channel plays them. Returns the DSP's
    stereo output (float, 1.0 = full scale) after EFSDL."""
    steps, coef, madrs, wet = build(kind)
    mpro = np.array(encode(steps), np.int64)
    c16 = np.array([(c << 3) & 0xFFFF for c in coef], np.int64)
    send = 10 ** (send_db / 20.0)
    mixs = (mono16.astype(np.float64) * send * 16).astype(np.int64)     # 20-bit MIXS
    out = _run(mpro, c16, np.array(madrs, np.int64), mixs, RING_WORDS - 1).astype(np.float64)
    global last_headroom
    last_headroom = out[-1, 0] / 0x7FFFFF              # 1.0 = a stored value hit 24-bit full scale
    efsdl = 0.0 if wet == 0 else 2 ** (-(15 - wet) / 2.0)
    return out[:-1] * efsdl / 32768.0


# ---------------------------------------------------------------- C tables

def header(path):
    progs = [build(k) for k in KINDS]
    mpro = encode(progs[0][0])
    for st, _, _, _ in progs[1:]:
        assert encode(st) == mpro, "the program must be the same for every kind"
    L = []
    L.append("// dc_reverb_prog.h - written by tools/aica_reverb.py; do not edit.")
    L.append("// One AICA DSP program (predelay, 6 damped combs, 2 allpasses a side) and the")
    L.append("// coefficients + delay addresses of each room kind. See dc_reverb.cpp.")
    L.append("#pragma once")
    L.append("#include <stdint.h>")
    L.append("#define DC_REVERB_RBL_CODE %d    // ring = 8K << n words" % RBL_CODE)
    L.append("#define DC_REVERB_RING_BYTES %d" % (RING_WORDS * 2))
    L.append("enum { %s, DC_REVERB_KINDS };" % ", ".join("DC_REVERB_%s" % k[0].upper() for k in KINDS))
    L.append("static const uint16_t kReverbMpro[128 * 4] = {")
    for i in range(0, len(mpro), 8):
        L.append("    " + ", ".join("0x%04X" % w for w in mpro[i:i + 8]) + ",")
    L.append("};")
    L.append("struct ReverbKind { const char* name; uint8_t wet; uint16_t coef[128]; uint16_t madrs[64]; };")
    L.append("static const ReverbKind kReverbKinds[DC_REVERB_KINDS] = {")
    for k, (st, coef, madrs, wet) in zip(KINDS, progs):
        L.append("    { \"%s\", %d," % (k[0], wet))
        L.append("      { " + ", ".join("0x%04X" % ((c << 3) & 0xFFFF) for c in coef) + " },")
        L.append("      { " + ", ".join("%d" % m for m in madrs) + " } },")
    L.append("};")
    open(path, "w", newline="\n").write("\n".join(L) + "\n")
    print("wrote", path, "(%d steps used)" % sum(1 for s in progs[0][0] if s))


# ---------------------------------------------------------------- checks / renders

def reference(kind, x):
    """The same graph in floating point, x in 24-bit full-scale units (the emulator is
    checked against it). A line of length L: read, then write, at t % L."""
    name, size, rt60, damp, pre_ms, wet = kind
    combs = [max(64, int(round(n * size))) for n in COMBS]
    pre = max(1, int(round(pre_ms * FS / 1000.0)))
    fb = [10 ** (-3.0 * n / (FS * rt60)) if rt60 > 0 else 0.0 for n in combs]
    n = len(x)
    pbuf = np.zeros(pre)
    cb = [np.zeros(c) for c in combs]
    lp = [0.0] * 6
    apl = [np.zeros(a) for a in AP_L]
    apr = [np.zeros(a) for a in AP_R]
    out = np.zeros((n, 2))
    for t in range(n):
        ptap = pbuf[t % pre]
        ys = [cb[k][t % combs[k]] for k in range(6)]
        pbuf[t % pre] = x[t] * GAIN_IN
        for k in range(6):
            lp[k] = damp * lp[k] + (1 - damp) * ys[k]
            cb[k][t % combs[k]] = ptap + fb[k] * lp[k]
        sl = sum(GAIN_OUT * y for y in ys)
        sr = sum(GAIN_OUT * s * y for s, y in zip(SIGN_R, ys))
        for side, (v, aps, lens) in enumerate(((sl, apl, AP_L), (sr, apr, AP_R))):
            for a in range(2):
                d = aps[a][t % lens[a]]
                w = v - AP_G * d
                aps[a][t % lens[a]] = w
                v = d + AP_G * w
            out[t, side] = v
    return out


def rt60_of(ir, lo=-5, hi=-25):
    """Schroeder decay, T20 scaled to 60 dB (the 16-bit output floor spoils -35)."""
    e = (ir ** 2).sum(axis=1)[::-1].cumsum()[::-1]
    e = 10 * np.log10(e / e[0] + 1e-30)
    i5 = np.argmax(e < lo)
    i35 = np.argmax(e < hi)
    if i35 <= i5:
        return float("nan")
    return (i35 - i5) / FS * 60.0 / (lo - hi)


def check():
    """Each kind's decay (a loud 50 ms noise burst, measured after it) and its level: the
    wet peak for the game's gunshot at the send the port uses."""
    import os
    rng = np.random.default_rng(1)
    burst = np.zeros(FS * 5)
    burst[:FS // 20] = rng.uniform(-20000, 20000, FS // 20)
    shot = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "cd_root", "USA", "Sound", "shot01.wav")
    gun = read_wav(shot) if os.path.exists(shot) else None
    loud = rng.uniform(-32000, 32000, FS * 2)          # the worst: two seconds of full-scale noise
    for k in KINDS[1:]:
        run(k, loud.astype(np.int16), send_db=SEND_DB)
        worst = last_headroom
        o = run(k, burst.astype(np.int16), send_db=0.0)[FS // 20:]
        line = "%-8s rt60 %.2f s (asked %.2f) headroom used %3.0f%%" % (k[0], rt60_of(o), k[2], worst * 100)
        if gun is not None:
            g = np.concatenate([gun, np.zeros(FS * 2)])
            w = run(k, g.astype(np.int16), send_db=SEND_DB)
            ed = ((g / 32768.0) ** 2).sum() * 2
            line += "   gunshot: echo %.1f dB under the shot (energy), peak %.3f" % (
                10 * math.log10(ed / ((w ** 2).sum() + 1e-30)), np.abs(w).max())
        print(line)


def read_wav(path):
    w = wave.open(path)
    n, ch, sw, fr = w.getnframes(), w.getnchannels(), w.getsampwidth(), w.getframerate()
    a = np.frombuffer(w.readframes(n), np.int16 if sw == 2 else np.uint8).astype(np.float64)
    if sw == 1:
        a = (a - 128) * 256
    a = a.reshape(-1, ch).mean(axis=1)
    if fr != FS:
        t = np.arange(int(len(a) * FS / fr)) * fr / FS
        a = np.interp(t, np.arange(len(a)), a)
    return a


def write_wav(path, st):
    st = np.clip(st * 32767, -32768, 32767).astype(np.int16)
    w = wave.open(path, "wb")
    w.setnchannels(2)
    w.setsampwidth(2)
    w.setframerate(FS)
    w.writeframes(st.tobytes())
    w.close()


def render(src, outdir, tail=2.5):
    import os
    dry = read_wav(src)
    dry = np.concatenate([dry, np.zeros(int(tail * FS))])
    base = os.path.splitext(os.path.basename(src))[0]
    for k in KINDS:
        wet = run(k, dry.astype(np.int16)) if k[5] else np.zeros((len(dry), 2))
        mix = np.stack([dry, dry], axis=1) / 32768.0 + wet
        write_wav(os.path.join(outdir, "%s_%s.wav" % (base, k[0])), mix)
        print(k[0], "peak %.2f" % np.abs(mix).max())


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else "check"
    if cmd == "header":
        header(sys.argv[2])
    elif cmd == "check":
        check()
    elif cmd == "render":
        render(sys.argv[2], sys.argv[3])
    elif cmd == "compare":
        imp = np.zeros(FS // 2)
        imp[100] = 20000
        k = KINDS[int(sys.argv[2]) if len(sys.argv) > 2 else 3]
        a = run(k, imp.astype(np.int16), send_db=0.0)
        efsdl = 2 ** (-(15 - k[5]) / 2.0)
        b = reference(k, imp * 256 / 2 ** 23) * efsdl * 2 ** 15 / 32768.0
        err = np.abs(a - b).max() / max(1e-9, np.abs(b).max())
        print("emulated vs reference: peak %.4f / %.4f, worst difference %.2f%% of peak" %
              (np.abs(a).max(), np.abs(b).max(), err * 100))
