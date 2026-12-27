"""Tiny, slow, obviously-correct pure-Python reference implementations used to
cross-check lib/crypto (written from the specs, independent of the C code):
ChaCha20 (DJB 64/64 layout), Poly1305, chacha20-poly1305@openssh.com
(OpenSSH cipher-chachapoly.c semantics), X25519 (RFC 7748), Ed25519
(RFC 8032 section 6 reference code), AES (FIPS-197) + CTR (SP 800-38A).
SHA-2 / HMAC / base64 come from the Python standard library."""
import hashlib
import struct

M32 = 0xFFFFFFFF


# ---------------------------------------------------------------- ChaCha20
def _rotl(x, n):
    return ((x << n) | (x >> (32 - n))) & M32


def chacha_block(key, counter, nonce8):
    st = [0x61707865, 0x3320646e, 0x79622d32, 0x6b206574]
    st += list(struct.unpack('<8I', key))
    st += [counter & M32, (counter >> 32) & M32]
    st += list(struct.unpack('<2I', nonce8))
    x = st[:]

    def qr(a, b, c, d):
        x[a] = (x[a] + x[b]) & M32; x[d] = _rotl(x[d] ^ x[a], 16)
        x[c] = (x[c] + x[d]) & M32; x[b] = _rotl(x[b] ^ x[c], 12)
        x[a] = (x[a] + x[b]) & M32; x[d] = _rotl(x[d] ^ x[a], 8)
        x[c] = (x[c] + x[d]) & M32; x[b] = _rotl(x[b] ^ x[c], 7)
    for _ in range(10):
        qr(0, 4, 8, 12); qr(1, 5, 9, 13); qr(2, 6, 10, 14); qr(3, 7, 11, 15)
        qr(0, 5, 10, 15); qr(1, 6, 11, 12); qr(2, 7, 8, 13); qr(3, 4, 9, 14)
    return struct.pack('<16I', *[(x[i] + st[i]) & M32 for i in range(16)])


def chacha20_djb(key, nonce8, counter, data):
    out = bytearray()
    for i in range(0, len(data), 64):
        ks = chacha_block(key, (counter + i // 64) & 0xFFFFFFFFFFFFFFFF, nonce8)
        chunk = data[i:i + 64]
        out += bytes(a ^ b for a, b in zip(chunk, ks))
    return bytes(out)


def ietf_to_djb(nonce12, counter32):
    """RFC 8439 (32-bit counter, 96-bit nonce) -> DJB (64-bit counter, 64-bit
    nonce): state word 13 (nonce12[0:4]) becomes the counter's high half."""
    hi = struct.unpack('<I', nonce12[:4])[0]
    return nonce12[4:], counter32 | (hi << 32)


# ---------------------------------------------------------------- Poly1305
def poly1305(key, msg):
    r = int.from_bytes(key[:16], 'little') & 0x0ffffffc0ffffffc0ffffffc0fffffff
    s = int.from_bytes(key[16:32], 'little')
    p = (1 << 130) - 5
    acc = 0
    for i in range(0, len(msg), 16):
        n = int.from_bytes(msg[i:i + 16] + b'\x01', 'little')
        acc = (acc + n) * r % p
    return ((acc + s) & ((1 << 128) - 1)).to_bytes(16, 'little')


# ------------------------------------------- chacha20-poly1305@openssh.com
def ssh_chachapoly_encrypt(key64, seqnr, packet):
    """packet = uint32 length || payload; returns ciphertext || 16-byte tag."""
    k_main, k_hdr = key64[:32], key64[32:64]
    nonce = struct.pack('>Q', seqnr)
    poly_key = chacha_block(k_main, 0, nonce)[:32]
    enc = chacha20_djb(k_hdr, nonce, 0, packet[:4]) + chacha20_djb(k_main, nonce, 1, packet[4:])
    return enc + poly1305(poly_key, enc)


def ssh_chachapoly_length(key64, seqnr, enc_len4):
    nonce = struct.pack('>Q', seqnr)
    return struct.unpack('>I', chacha20_djb(key64[32:64], nonce, 0, enc_len4))[0]


# ------------------------- ChaCha20-Poly1305 (RFC 8439 2.8), XChaCha20-Poly1305
def aead_encrypt(key, nonce12, ad, data):
    n8, c0 = ietf_to_djb(nonce12, 0)
    ct = chacha20_djb(key, n8, c0 + 1, data)
    pad = lambda b: b + bytes(-len(b) % 16)
    msg = pad(ad) + pad(ct) + struct.pack('<QQ', len(ad), len(ct))
    return ct + poly1305(chacha_block(key, c0, n8)[:32], msg)


def hchacha20(key, nonce16):
    """The rounds alone: words 0-3 and 12-15 before the state is added."""
    s = [0x61707865, 0x3320646e, 0x79622d32, 0x6b206574] + \
        list(struct.unpack('<8I', key)) + list(struct.unpack('<4I', nonce16))

    def qr(a, b, c, d):
        for x, y, z, r in ((a, b, d, 16), (c, d, b, 12), (a, b, d, 8), (c, d, b, 7)):
            s[x] = (s[x] + s[y]) & 0xFFFFFFFF
            s[z] = _rotl(s[z] ^ s[x], r)
    for _ in range(10):
        for q in ((0, 4, 8, 12), (1, 5, 9, 13), (2, 6, 10, 14), (3, 7, 11, 15),
                  (0, 5, 10, 15), (1, 6, 11, 12), (2, 7, 8, 13), (3, 4, 9, 14)):
            qr(*q)
    return struct.pack('<8I', *s[:4], *s[12:])


def xaead_encrypt(key, nonce24, ad, data):
    return aead_encrypt(hchacha20(key, nonce24[:16]), bytes(4) + nonce24[16:], ad, data)


# ---------------------------------------------------------------- X25519
P25519 = 2 ** 255 - 19


def x25519(k, u):
    k = bytearray(k)
    k[0] &= 248; k[31] &= 127; k[31] |= 64
    k = int.from_bytes(k, 'little')
    u = int.from_bytes(u, 'little') & ((1 << 255) - 1)
    p, a24 = P25519, 121665
    x1, x2, z2, x3, z3, swap = u, 1, 0, u, 1, 0
    for t in reversed(range(255)):
        kt = (k >> t) & 1
        swap ^= kt
        if swap:
            x2, x3, z2, z3 = x3, x2, z3, z2
        swap = kt
        A = (x2 + z2) % p; AA = A * A % p
        B = (x2 - z2) % p; BB = B * B % p
        E = (AA - BB) % p
        C = (x3 + z3) % p; D = (x3 - z3) % p
        DA = D * A % p; CB = C * B % p
        x3 = (DA + CB) ** 2 % p
        z3 = x1 * (DA - CB) ** 2 % p
        x2 = AA * BB % p
        z2 = E * (AA + a24 * E) % p
    if swap:
        x2, x3, z2, z3 = x3, x2, z3, z2
    return (x2 * pow(z2, p - 2, p) % p).to_bytes(32, 'little')


# ---------------------------------------------------------------- Ed25519
# RFC 8032 section 6 (reference code, lightly condensed).
_q = P25519
_L = 2 ** 252 + 27742317777372353535851937790883648493
_d = -121665 * pow(121666, _q - 2, _q) % _q
_I = pow(2, (_q - 1) // 4, _q)


def _sha512(s):
    return hashlib.sha512(s).digest()


def _padd(P, Q):
    A, B = (P[1] - P[0]) * (Q[1] - Q[0]) % _q, (P[1] + P[0]) * (Q[1] + Q[0]) % _q
    C, D = 2 * P[3] * Q[3] * _d % _q, 2 * P[2] * Q[2] % _q
    E, F, G, H = B - A, D - C, D + C, B + A
    return (E * F % _q, G * H % _q, F * G % _q, E * H % _q)


def _pmul(s, P):
    Q = (0, 1, 1, 0)
    while s > 0:
        if s & 1:
            Q = _padd(Q, P)
        P = _padd(P, P)
        s >>= 1
    return Q


def _peq(P, Q):
    return (P[0] * Q[2] - Q[0] * P[2]) % _q == 0 and (P[1] * Q[2] - Q[1] * P[2]) % _q == 0


def _recover_x(y, sign):
    if y >= _q:
        return None
    x2 = (y * y - 1) * pow(_d * y * y + 1, _q - 2, _q)
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (_q + 3) // 8, _q)
    if (x * x - x2) % _q != 0:
        x = x * _I % _q
    if (x * x - x2) % _q != 0:
        return None
    if (x & 1) != sign:
        x = _q - x
    return x


_gy = 4 * pow(5, _q - 2, _q) % _q
_gx = _recover_x(_gy, 0)
_G = (_gx, _gy, 1, _gx * _gy % _q)


def _pcompress(P):
    zinv = pow(P[2], _q - 2, _q)
    x, y = P[0] * zinv % _q, P[1] * zinv % _q
    return int.to_bytes(y | ((x & 1) << 255), 32, 'little')


def _pdecompress(s):
    if len(s) != 32:
        return None
    y = int.from_bytes(s, 'little')
    sign = y >> 255
    y &= (1 << 255) - 1
    x = _recover_x(y, sign)
    return None if x is None else (x, y, 1, x * y % _q)


def _expand(secret):
    h = _sha512(secret)
    a = int.from_bytes(h[:32], 'little')
    a &= (1 << 254) - 8
    a |= (1 << 254)
    return a, h[32:]


def ed25519_public(secret):
    a, _ = _expand(secret)
    return _pcompress(_pmul(a, _G))


def ed25519_sign(secret, msg):
    a, prefix = _expand(secret)
    A = _pcompress(_pmul(a, _G))
    r = int.from_bytes(_sha512(prefix + msg), 'little') % _L
    Rs = _pcompress(_pmul(r, _G))
    h = int.from_bytes(_sha512(Rs + A + msg), 'little') % _L
    s = (r + h * a) % _L
    return Rs + int.to_bytes(s, 32, 'little')


def ed25519_verify(public, msg, sig):
    if len(public) != 32 or len(sig) != 64:
        return False
    A = _pdecompress(public)
    if not A:
        return False
    R = _pdecompress(sig[:32])
    if not R:
        return False
    s = int.from_bytes(sig[32:], 'little')
    if s >= _L:
        return False
    h = int.from_bytes(_sha512(sig[:32] + public + msg), 'little') % _L
    return _peq(_pmul(s, _G), _padd(R, _pmul(h, A)))


# ---------------------------------------------------------------- AES
def _xt(a):
    a <<= 1
    return (a ^ 0x11B) if a & 0x100 else a


def _gmul(a, b):
    r = 0
    while b:
        if b & 1:
            r ^= a
        a = _xt(a)
        b >>= 1
    return r


def _make_sbox():
    sbox = [0] * 256
    for x in range(256):
        inv = 0 if x == 0 else next(y for y in range(1, 256) if _gmul(x, y) == 1)
        s = inv
        for i in range(1, 5):
            s ^= ((inv << i) | (inv >> (8 - i))) & 0xFF
        sbox[x] = s ^ 0x63
    return sbox


_SBOX = _make_sbox()


def aes_expand(key):
    nk = len(key) // 4
    nr = nk + 6
    w = [list(key[4 * i:4 * i + 4]) for i in range(nk)]
    rcon = 1
    for i in range(nk, 4 * (nr + 1)):
        t = w[i - 1][:]
        if i % nk == 0:
            t = [_SBOX[b] for b in t[1:] + t[:1]]
            t[0] ^= rcon
            rcon = _xt(rcon)
        elif nk > 6 and i % nk == 4:
            t = [_SBOX[b] for b in t]
        w.append([a ^ b for a, b in zip(w[i - nk], t)])
    return w, nr


def aes_encrypt_block(key, block):
    w, nr = aes_expand(key)
    s = [block[i] ^ w[i // 4][i % 4] for i in range(16)]
    for rnd in range(1, nr + 1):
        s = [_SBOX[b] for b in s]
        s = [s[(i + 4 * (i % 4)) % 16] for i in range(16)]          # ShiftRows
        if rnd != nr:
            t = []
            for c in range(4):
                a = s[4 * c:4 * c + 4]
                t += [_gmul(a[0], 2) ^ _gmul(a[1], 3) ^ a[2] ^ a[3],
                      a[0] ^ _gmul(a[1], 2) ^ _gmul(a[2], 3) ^ a[3],
                      a[0] ^ a[1] ^ _gmul(a[2], 2) ^ _gmul(a[3], 3),
                      _gmul(a[0], 3) ^ a[1] ^ a[2] ^ _gmul(a[3], 2)]
            s = t
        s = [s[i] ^ w[4 * rnd + i // 4][i % 4] for i in range(16)]
    return bytes(s)


def aes_ctr(key, ctr16, data):
    out = bytearray()
    c = int.from_bytes(ctr16, 'big')
    for i in range(0, len(data), 16):
        ks = aes_encrypt_block(key, (c % (1 << 128)).to_bytes(16, 'big'))
        out += bytes(a ^ b for a, b in zip(data[i:i + 16], ks))
        c += 1
    return bytes(out), (c % (1 << 128)).to_bytes(16, 'big')
