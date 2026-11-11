#!/usr/bin/env python3
"""gdv_mono.py <in.avi> <out.avi> - a converted movie (dc/make_movies.py's GDV1) with its sound in mono.

The four staff rolls carry the same ten megabytes of stereo music each. With SHARP PICTURES on the
disc there is no room for that, so on such a disc their sound is one channel: the mean of the two.
Pictures and timing are untouched.

GDV1 (little endian): 'GDV1', u32 fps*1000, u32 pictures, u32 audio rate, u32 channels; then per
picture: u32 video bytes, u32 audio bytes, the video, the sound (s16 interleaved).
"""
import struct
import sys

import numpy as np


def main(src, dst):
    d = open(src, 'rb').read()
    if d[:4] != b'GDV1':
        raise SystemExit('%s is not a converted movie (GDV1)' % src)
    fps, pictures, rate, channels = struct.unpack_from('<IIII', d, 4)
    if channels == 1:
        open(dst, 'wb').write(d)
        return
    out = [b'GDV1', struct.pack('<IIII', fps, pictures, rate, 1)]
    pos = 20
    for _ in range(pictures):
        vb, ab = struct.unpack_from('<II', d, pos)
        pos += 8
        video = d[pos:pos + vb]
        pos += vb
        pcm = np.frombuffer(d[pos:pos + ab], dtype='<i2').reshape(-1, channels).astype(np.int32)
        pos += ab
        mono = (pcm.sum(axis=1) // channels).astype('<i2').tobytes()
        out += [struct.pack('<II', vb, len(mono)), video, mono]
    open(dst, 'wb').write(b''.join(out))


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    main(sys.argv[1], sys.argv[2])
