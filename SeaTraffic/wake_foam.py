#!/usr/bin/env python3
#
# (c) Tony Wroblewski 2026
#
# Generates wake_foam.dds from wake.dds, which is (c) Jonathan Harris. Requires numpy.
#
# X-Plane 12 draws translucent objects before it draws water, so blending the wake with the water surface leaves black
# fringes. Alpha-tested objects are OK, so this turns the translucent wake into patches of opaque foam covering the
# same proportion of the surface.
#

import struct
from os.path import dirname, join
import numpy as np

SIZE = 1024         # output size
COVERAGE = 0.62     # proportion covered by foam at the densest part of the wake
SHARPNESS = 2.5     # slope of alpha at edge of foam
WHITE = 0xe71c      # RGB565


def read_alpha(filename):
    """Decode alpha from top mip of a DXT5 file"""
    data = open(filename, 'rb').read()
    (h, w) = struct.unpack('<2I', data[12:20])
    assert data[84:88] == b'DXT5'
    blocks = np.frombuffer(data, np.uint8, w*h, 128).reshape(-1, 16)
    a0, a1 = blocks[:, 0].astype(int), blocks[:, 1].astype(int)
    pal = np.empty((len(blocks), 8), int)
    pal[:, 0], pal[:, 1] = a0, a1
    for i in range(1, 7):
        pal[:, i+1] = np.where(a0 > a1, ((7-i)*a0 + i*a1) // 7, ((5-i)*a0 + i*a1) // 5 if i < 5 else (0 if i == 5 else 255))
    bits = sum(blocks[:, 2+i].astype(np.uint64) << np.uint64(8*i) for i in range(6))
    idx = np.stack([(bits >> np.uint64(3*i)) & np.uint64(7) for i in range(16)], 1).astype(int)
    texels = np.take_along_axis(pal, idx, 1).reshape(h//4, w//4, 4, 4)
    return texels.transpose(0, 2, 1, 3).reshape(h, w) / 255.0


def noise(size):
    """Foamy noise that tiles in both directions"""
    rng = np.random.default_rng(1)
    f = np.hypot(np.fft.fftfreq(size)[:, None], np.fft.fftfreq(size)[None, :]) * size
    def octave(freq):
        n = np.fft.ifft2(np.fft.fft2(rng.standard_normal((size, size))) * np.exp(-((f-freq) / (freq*0.5))**2)).real
        return n / n.std()
    # ridges look like strands of foam, plus some speckle
    return -np.abs(octave(56)) - 0.7*np.abs(octave(110)) + 0.35*octave(220)


def halve(a):
    return (a[::2, ::2] + a[1::2, ::2] + a[::2, 1::2] + a[1::2, 1::2]) / 4


def dxt5(alpha):
    """Encode with constant colour"""
    a = np.rint(np.clip(alpha, 0, 1) * 255).astype(int)
    n = a.shape[0]
    if n < 4:
        a = np.tile(a, (4//n, 4//n))
        n = 4
    t = a.reshape(n//4, 4, n//4, 4).transpose(0, 2, 1, 3).reshape(-1, 16)
    hi, lo = t.max(1), t.min(1)
    hi = np.where(hi == lo, np.minimum(lo+1, 255), hi)      # need a0 > a1 for 8 level mode
    lo = np.where(hi == lo, hi-1, lo)
    step = np.rint((hi[:, None] - t) * 7 / (hi-lo)[:, None]).astype(int).clip(0, 7)     # 0=hi .. 7=lo
    idx = np.where(step == 0, 0, np.where(step == 7, 1, step+1)).astype(np.uint64)
    bits = sum(idx[:, i] << np.uint64(3*i) for i in range(16))
    out = np.zeros((len(t), 16), np.uint8)
    out[:, 0], out[:, 1] = hi, lo
    for i in range(6):
        out[:, 2+i] = (bits >> np.uint64(8*i)) & np.uint64(255)
    out[:, 8:12] = np.frombuffer(struct.pack('<2H', WHITE, WHITE), np.uint8)
    return out.tobytes()


if __name__ == '__main__':
    here = dirname(__file__)
    a = read_alpha(join(here, 'wake.dds'))
    cover = np.kron(a, np.ones((SIZE//a.shape[0],)*2)) * COVERAGE / np.percentile(a, 97)
    k = np.hanning(9)[1:-1]; k /= k.sum()       # smooth out compression blocks
    for axis in (0, 1):
        cover = sum(w * np.roll(cover, i-3, axis) for i, w in enumerate(k))
    cover = np.minimum(cover, COVERAGE*1.15)
    grain = noise(SIZE)

    mips = []
    while True:
        # Re-rank noise at each level so that coverage is preserved instead of averaging away with distance
        rank = grain.ravel().argsort().argsort().reshape(grain.shape) / float(grain.size)
        mips.append(dxt5(0.5 + (cover - 0.03 - rank) * SHARPNESS))
        if len(cover) == 1:
            break
        cover, grain = halve(cover), halve(grain)

    with open(join(here, 'wake_foam.dds'), 'wb') as h:
        h.write(struct.pack('<4s7I44x', b'DDS ', 124, 0xa1007, SIZE, SIZE, SIZE*SIZE, 0, len(mips)))
        h.write(struct.pack('<2I4s5I', 32, 4, b'DXT5', 0, 0, 0, 0, 0))
        h.write(struct.pack('<5I', 0x401008, 0, 0, 0, 0))
        h.write(b''.join(mips))
