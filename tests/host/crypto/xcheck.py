#!/usr/bin/env python3
"""Verify `test_crypto --emit N` output against independent references:
hashlib/hmac/base64 (stdlib) and pyref.py (ChaCha20 DJB, Poly1305,
chacha20-poly1305@openssh.com, the RFC 8439 AEAD and its XChaCha form,
X25519, Ed25519, AES-CTR).
If the `cryptography` package happens to be installed, ChaCha20, X25519
and Ed25519 are checked against OpenSSL through it as well."""
import base64
import hashlib
import hmac
import os
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pyref  # noqa: E402

try:
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms
    from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
    from cryptography.hazmat.primitives.asymmetric import x25519 as cx, ed25519 as ced
    HAVE_OPENSSL = True
except Exception:  # pragma: no cover
    HAVE_OPENSSL = False


def h(s):
    return b'' if s == '-' else bytes.fromhex(s)


def main(path):
    counts, bad = {}, 0
    with open(path) as f:
        for ln, line in enumerate(f, 1):
            p = line.split()
            kind, ok = p[0], True
            if kind == 'sha256':
                ok = hashlib.sha256(h(p[1])).digest() == h(p[2])
            elif kind == 'sha512':
                ok = hashlib.sha512(h(p[1])).digest() == h(p[2])
            elif kind == 'hmac':
                ok = hmac.new(h(p[1]), h(p[2]), hashlib.sha256).digest() == h(p[3])
            elif kind == 'chacha':
                key, nonce, ctr, pt, ct = h(p[1]), h(p[2]), int(p[3]), h(p[4]), h(p[5])
                ok = pyref.chacha20_djb(key, nonce, ctr, pt) == ct
                if ok and HAVE_OPENSSL and ctr + (len(pt) + 63) // 64 < 2 ** 32:
                    # OpenSSL's 16-byte IV = 32-bit LE counter || 96-bit nonce;
                    # with ctr < 2^32 this equals the DJB layout.
                    iv = ctr.to_bytes(8, 'little') + nonce
                    enc = Cipher(algorithms.ChaCha20(key, iv), None).encryptor()
                    ok = enc.update(pt) == ct
            elif kind == 'poly':
                ok = pyref.poly1305(h(p[1]), h(p[2])) == h(p[3])
            elif kind == 'ssh':
                key, seq, pkt, enc = h(p[1]), int(p[2]), h(p[3]), h(p[4])
                ok = pyref.ssh_chachapoly_encrypt(key, seq, pkt) == enc and \
                    pyref.ssh_chachapoly_length(key, seq, enc[:4]) == len(pkt) - 4
            elif kind in ('aead', 'xaead'):
                key, nonce, ad, pt, ct = (h(x) for x in p[1:6])
                ok = getattr(pyref, kind + '_encrypt')(key, nonce, ad, pt) == ct
                if ok and HAVE_OPENSSL and kind == 'aead':
                    ok = ChaCha20Poly1305(key).encrypt(nonce, pt, ad) == ct
            elif kind == 'x25519':
                s, u, r = h(p[1]), h(p[2]), h(p[3])
                ok = pyref.x25519(s, u) == r
                if ok and HAVE_OPENSSL:
                    try:
                        ok = cx.X25519PrivateKey.from_private_bytes(s).exchange(
                            cx.X25519PublicKey.from_public_bytes(u)) == r
                    except ValueError:      # OpenSSL rejects all-zero output
                        ok = r == bytes(32)
            elif kind == 'ed25519':
                seed, pub, msg, sig = h(p[1]), h(p[2]), h(p[3]), h(p[4])
                ok = pyref.ed25519_public(seed) == pub and pyref.ed25519_sign(seed, msg) == sig \
                    and pyref.ed25519_verify(pub, msg, sig)
                if ok and HAVE_OPENSSL:
                    ok = ced.Ed25519PrivateKey.from_private_bytes(seed).sign(msg) == sig
            elif kind == 'aesctr':
                key, c0, pt, ct, c1 = h(p[1]), h(p[2]), h(p[3]), h(p[4]), h(p[5])
                rct, rc1 = pyref.aes_ctr(key, c0, pt)
                ok = rct == ct and rc1 == c1
            elif kind == 'b64':
                raw = h(p[1])
                txt = '' if p[2] == '-' else p[2]
                ok = base64.b64encode(raw).decode() == txt
            else:
                ok = False
            counts[kind] = counts.get(kind, 0) + 1
            if not ok:
                bad += 1
                print(f'MISMATCH line {ln}: {kind} {line[:160]}')
    summary = ', '.join(f'{k} {v}' for k, v in sorted(counts.items()))
    print(f"xcheck: {summary}{' (+OpenSSL via cryptography)' if HAVE_OPENSSL else ''}")
    print('XCHECK PASSED' if not bad else f'XCHECK FAILED ({bad} mismatches)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1]))
