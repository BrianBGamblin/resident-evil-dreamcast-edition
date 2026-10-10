"""wav_levels.py <file.wav> [window seconds, default 2] - peak level of a recording per window,
to see when there was sound (for example a loopback recording made with rec_loopback.py)."""
import sys
import wave

import numpy as np

path = sys.argv[1]
win = float(sys.argv[2]) if len(sys.argv) > 2 else 2.0
w = wave.open(path, 'rb')
rate, ch = w.getframerate(), w.getnchannels()
data = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16).reshape(-1, ch)
step = int(rate * win)
for i in range(0, len(data), step):
    seg = data[i:i + step].astype(np.int32)
    print('%6.1f s  peak %5d  rms %5d' % (i / rate, np.abs(seg).max() if len(seg) else 0,
                                          int(np.sqrt((seg * seg).mean())) if len(seg) else 0))
