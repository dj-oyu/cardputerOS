#!/usr/bin/env python3
"""A small ALAC encoder for the parts of the format the usual encoders do not
write: every predictor order (0..31), the extra delta pass, low bytes stored
apart, odd stereo weights, plain (escape) frames, short frames, DSE and FIL
elements, 20 bit samples, up to 8 channels.  Writes CAF files; gen.py uses it
for tests/host/music and lets ffmpeg decode the files too, so that a mistake
here and in lib/codecs/alac.c cannot cancel out unnoticed."""
import random
import struct


class Bits:
    def __init__(self):
        self.v, self.n = 0, 0
        self.out = bytearray()

    def put(self, val, n):
        self.v = (self.v << n) | (val & ((1 << n) - 1))
        self.n += n
        while self.n >= 8:
            self.n -= 8
            self.out.append((self.v >> self.n) & 0xFF)
        self.v &= (1 << self.n) - 1

    def align(self):
        if self.n:
            self.put(0, 8 - self.n)


def sext(v, n):
    v &= (1 << n) - 1
    return v - (1 << n) if v >> (n - 1) else v


def golomb(b, v, k, m, esc):
    q, r = divmod(v, m)
    if q >= 9:
        b.put(0x1FF, 9)
        b.put(v, esc)
        return
    b.put(((1 << q) - 1) << 1, q + 1)
    if k > 1:
        if r:
            b.put(r + 1, k)
        else:
            b.put(0, k - 1)


def residual(b, res, mb, pb, kb, width):
    i, run = 0, 0
    while i < len(res):
        k = min(((mb >> 9) + 3).bit_length() - 1, kb)
        e = res[i]
        s = 2 * e if e >= 0 else -2 * e - 1
        golomb(b, s - run, k, (1 << k) - 1, width)
        i += 1
        mb = pb * s + mb - ((pb * mb) >> 9)
        if s - run > 0xFFFF:
            mb = 0xFFFF
        run = 0
        if mb < 128 and i < len(res):
            k = (32 - mb.bit_length()) - 24 + ((mb + 16) >> 6)
            z = 0
            while i + z < len(res) and res[i + z] == 0 and z < 65535:
                z += 1
            golomb(b, z, k, ((1 << k) - 1) & ((1 << kb) - 1), 16)
            i += z
            run = 1 if z < 65535 else 0
            mb = 0


def predict(x, coef, order, width, shift):
    """Residual of x; coef (oldest sample first) is adapted like the decoder does."""
    if order == 0:
        return list(x)
    n = len(x)
    head = n if order == 31 else min(n, order + 1)
    out = [x[0]] + [sext(x[i] - x[i - 1], width) for i in range(1, head)]
    for i in range(head, n):
        base = x[i - order - 1]
        h = x[i - order:i]
        p = sext(sum(c * (s - base) for c, s in zip(coef, h)) + ((1 << shift) >> 1), 32) >> shift
        e = sext(x[i] - base - p, width)
        out.append(e)
        if e:
            d0 = 1 if e > 0 else -1
            left = e
            for j in range(order):
                d = base - h[j]
                s = d0 if d > 0 else -d0 if d < 0 else 0
                coef[j] = sext(coef[j] - s, 16)
                left -= (j + 1) * ((s * d) >> shift)
                if left * d0 <= 0:
                    break
    return out


def element(b, chans, frame_len, bits, p):
    """One SCE or CPE; chans: one or two lists of samples."""
    n = len(chans[0])
    b.put(0, 4 + 12)
    b.put(n != frame_len, 1)
    low = 0 if p.get('escape') else p.get('low', 0)
    b.put(low // 8, 2)
    b.put(bool(p.get('escape')), 1)
    if n != frame_len:
        b.put(n, 32)
    if p.get('escape'):
        for i in range(n):
            for c in chans:
                b.put(c[i], bits)
        return
    width = bits - low + (len(chans) == 2)
    lows = [[s & ((1 << low) - 1) for s in c] for c in chans]
    hi = [[s >> low for s in c] for c in chans]
    ms, mw = p.get('mix', (0, 0)) if len(chans) == 2 else (0, 0)
    if mw:
        l, r = hi
        v = [a - c for a, c in zip(l, r)]
        hi = [[a - d + ((mw * d) >> ms) for a, d in zip(l, v)], v]
    b.put(ms, 8)
    b.put(mw, 8)
    order, shift, mode, pbf = p.get('order', 8), p.get('shift', 9), p.get('mode', 0), p.get('pbf', 4)
    coefs = []
    for _ in chans:
        # a damped start: the newest sample counts most
        c = [0] * order
        if order and order < 31:
            c[-1] = (1 << shift) * 3 // 4
        coefs.append(c)
        b.put(mode, 4)
        b.put(shift, 4)
        b.put(pbf, 3)
        b.put(order, 5)
        for v in reversed(c):
            b.put(v, 16)
    if low:
        for i in range(n):
            for c in lows:
                b.put(c[i], low)
    for x, c in zip(hi, coefs):
        res = predict(x, c, order, width, shift)
        if mode:
            res = [res[0]] + [sext(res[i] - res[i - 1], width) for i in range(1, n)]
        residual(b, res, 10, 40 * pbf // 4, 14, width)


ELEMENTS = {1: [1], 2: [2], 3: [1, 2], 4: [1, 2, 1], 5: [1, 2, 2], 6: [1, 2, 2, 1], 7: [1, 2, 2, 1, 1], 8: [1, 2, 2, 2, 1]}


def encode(path, chans, rate, bits, frame_len, params):
    """chans: sample lists in ALAC's order; params: one dict per frame, repeated."""
    total = len(chans[0])
    packets = []
    for f, at in enumerate(range(0, total, frame_len)):
        p = params[f % len(params)]
        b = Bits()
        if p.get('dse'):
            b.put(4, 3), b.put(0, 4), b.put(1, 1), b.put(255, 8), b.put(3, 8), b.align()
            for _ in range(258):
                b.put(0xA5, 8)
        c = 0
        for nch in ELEMENTS[len(chans)]:
            b.put(1 if nch == 2 else 3 if len(chans) >= 6 and c == len(chans) - 1 else 0, 3)
            element(b, [x[at:at + frame_len] for x in chans[c:c + nch]], frame_len, bits, p)
            c += nch
        if p.get('fil'):
            b.put(6, 3), b.put(15, 4), b.put(4, 8)
            for _ in range(18):
                b.put(0x5A, 8)
        b.put(7, 3)
        b.align()
        packets.append(bytes(b.out))
    cookie = struct.pack('>IBBBBBBHIII', frame_len, 0, bits, 40, 10, 14, len(chans), 255,
                         max(map(len, packets)), 0, rate)

    def varint(v):
        o = [v & 0x7F]
        while v > 0x7F:
            v >>= 7
            o.append((v & 0x7F) | 0x80)
        return bytes(reversed(o))

    def chunk(t, d):
        return t + struct.pack('>q', len(d)) + d

    flag = {16: 1, 20: 2, 24: 3, 32: 4}[bits]
    pad = len(packets) * frame_len - total
    with open(path, 'wb') as f:
        f.write(b'caff' + struct.pack('>HH', 1, 0))
        f.write(chunk(b'desc', struct.pack('>d4sIIIII', rate, b'alac', flag, 0, frame_len, len(chans), 0)))
        f.write(chunk(b'kuki', cookie))
        f.write(chunk(b'info', struct.pack('>I', 2) + b'title\0Caf Title\0artist\0Caf Artist\0'))
        f.write(chunk(b'pakt', struct.pack('>qqii', len(packets), total, 0, pad) + b''.join(varint(len(p)) for p in packets)))
        f.write(chunk(b'data', struct.pack('>I', 0) + b''.join(packets)))


def noise_music(n, bits, chans, seed):
    """Tones, noise, full-scale steps and silence, so that runs, escapes and wraps happen."""
    import math
    r = random.Random(seed)
    top = (1 << (bits - 1)) - 1
    out = []
    for c in range(chans):
        x = []
        for i in range(n):
            part = (i * 8) // n
            t = math.sin(i * 0.05 * (c + 1)) * 0.4 + math.sin(i * 0.31) * 0.2
            v = {0: t, 1: t + r.uniform(-.1, .1), 2: 0.0, 3: r.uniform(-1, 1), 4: 1.0 if (i // 50) & 1 else -1.0,
                 5: 0.0 if r.random() < .97 else r.uniform(-.001, .001), 6: t * 0.01, 7: t}[part]
            x.append(max(-top - 1, min(top, int(v * top))))
        out.append(x)
    return out
