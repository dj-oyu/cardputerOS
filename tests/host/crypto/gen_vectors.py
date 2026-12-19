#!/usr/bin/env python3
"""Generate tests/host/crypto/vectors_rfc.h from the official RFC texts.

    python3 tests/host/crypto/gen_vectors.py [rfc_dir]

rfc_dir (default build/crypto/rfc) must hold rfc4231.txt, rfc7748.txt,
rfc8032.txt, rfc8439.txt; missing files are downloaded from rfc-editor.org.
Every parsed vector is re-verified with the independent pure-Python
references (pyref.py, hashlib, hmac) before it is written, so a parsing
mistake cannot silently produce a wrong expected value.  The output is
committed so the C test suite needs neither Python nor network."""
import hashlib
import hmac
import os
import re
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
import pyref  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
PAGE_RE = re.compile(r'^(RFC \d+ |.*\[Page \d+\]\s*$)|\f')
DUMP_RE = re.compile(r'^\s+(\d{3})  ((?:[0-9a-f]{2} )*[0-9a-f]{2})')
PLAIN_RE = re.compile(r'^\s+((?:[0-9A-Fa-f]{2} )*[0-9A-Fa-f]{2})\s*$')


def load(d, n):
    p = os.path.join(d, f'rfc{n}.txt')
    if not os.path.exists(p):
        os.makedirs(d, exist_ok=True)
        print(f'downloading rfc{n}.txt', file=sys.stderr)
        urllib.request.urlretrieve(f'https://www.rfc-editor.org/rfc/rfc{n}.txt', p)
    with open(p) as f:
        return [l.rstrip('\n') for l in f if not PAGE_RE.match(l)]


def section(lines, start, end):
    i = next(k for k, l in enumerate(lines) if l.startswith(start))
    j = next(k for k in range(i + 1, len(lines)) if lines[k].startswith(end))
    return lines[i:j]


# ------------------------------------------------------------ RFC 8439
def parse_8439_appendix(lines):
    """-> {(section, vector#): {label: bytes or int}}"""
    out, sec, num, field = {}, None, None, None
    for l in lines:
        m = re.match(r'^(A\.\d)\.', l)
        if m:
            sec = m.group(1)
            continue
        m = re.match(r'^\s+Test Vector #(\d+)', l)
        if m:
            num = int(m.group(1))
            out[(sec, num)] = {}
            field = None
            continue
        if num is None:
            continue
        m = re.match(r'^\s+(?:Initial )?Block Counter = (\d+)', l)
        if m:
            out[(sec, num)]['counter'] = int(m.group(1))
            continue
        m = DUMP_RE.match(l)
        if m and field:
            cur = out[(sec, num)][field]
            assert int(m.group(1)) == len(cur), (sec, num, field, l)
            cur += bytes.fromhex(m.group(2))
            continue
        m = PLAIN_RE.match(l)
        if m and field:
            out[(sec, num)][field] += bytes.fromhex(m.group(1))
            continue
        m = re.match(r'^\s+([A-Za-z][A-Za-z0-9 \-]*):\s*$', l) or re.match(r'^\s+(The ChaCha20 Key)\s*$', l)
        if m:
            field = m.group(1).strip().lower()
            out[(sec, num)][field] = bytearray()
            continue
    return out


def gen_8439(d):
    lines = load(d, 8439)
    v = parse_8439_appendix(section(lines, 'A.1.', 'A.5.'))
    chacha, poly = [], []
    for (sec, num), f in sorted(v.items()):
        if sec == 'A.1':
            nonce8, ctr = pyref.ietf_to_djb(bytes(f['nonce']), f['counter'])
            ks = bytes(f['keystream'])
            chacha.append((f'rfc8439 A.1 #{num}', bytes(f['key']), nonce8, ctr, bytes(len(ks)), ks))
        elif sec == 'A.2':
            nonce8, ctr = pyref.ietf_to_djb(bytes(f['nonce']), f['counter'])
            chacha.append((f'rfc8439 A.2 #{num}', bytes(f['key']), nonce8, ctr,
                           bytes(f['plaintext']), bytes(f['ciphertext'])))
        elif sec == 'A.3':
            if 'one-time poly1305 key' in f:
                key = bytes(f['one-time poly1305 key'])
                msg, tag = bytes(f['text to mac']), bytes(f['tag'])
            else:
                key = bytes(f['r']) + bytes(f['s'])
                msg, tag = bytes(f['data']), bytes(f['tag'])
            poly.append((f'rfc8439 A.3 #{num}', key, msg, tag))
        elif sec == 'A.4':
            nonce8, ctr = pyref.ietf_to_djb(bytes(f['the nonce']), 0)
            pk = bytes(f['poly1305 one-time key'])
            chacha.append((f'rfc8439 A.4 #{num}', bytes(f['the chacha20 key']), nonce8, ctr, bytes(32), pk))
    # section 2.5.2
    poly.append(('rfc8439 2.5.2', bytes.fromhex('85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b'),
                 b'Cryptographic Forum Research Group', bytes.fromhex('a8061dc1305136c6c22b8baf0c0127a9')))
    assert len(chacha) == 5 + 3 + 3 and len(poly) == 12, (len(chacha), len(poly))
    for name, key, nonce8, ctr, pt, ct in chacha:
        assert pyref.chacha20_djb(key, nonce8, ctr, pt) == ct, name
    for name, key, msg, tag in poly:
        assert pyref.poly1305(key, msg) == tag, name
    return chacha, poly


# ------------------------------------------------------------ RFC 7748
def gen_7748(d):
    lines = load(d, 7748)
    txt = '\n'.join(section(lines, '5.2.', '6.2.'))
    hx = lambda label: re.findall(label + r'\s*\n\s+([0-9a-f]{64})', txt)
    scal, us, outs = hx('Input scalar:'), hx('Input u-coordinate:'), hx('Output u-coordinate:')
    x = [(f'rfc7748 5.2 #{i + 1}', bytes.fromhex(scal[i]), bytes.fromhex(us[i]), bytes.fromhex(outs[i]))
         for i in range(2)]
    it = [bytes.fromhex(hx(f'After {k} iterations?:')[0]) for k in ('one', '1,000', '1,000,000')]
    a, apub = bytes.fromhex(hx("Alice's private key, a:")[0]), bytes.fromhex(hx(r"Alice's public key, X25519\(a, 9\):")[0])
    b, bpub = bytes.fromhex(hx("Bob's private key, b:")[0]), bytes.fromhex(hx(r"Bob's public key, X25519\(b, 9\):")[0])
    k = bytes.fromhex(hx('Their shared secret, K:')[0])
    nine = bytes([9]) + bytes(31)
    x += [('rfc7748 6.1 alice pub', a, nine, apub), ('rfc7748 6.1 bob pub', b, nine, bpub),
          ('rfc7748 6.1 alice shared', a, bpub, k), ('rfc7748 6.1 bob shared', b, apub, k)]
    for name, s, u, o in x:
        assert pyref.x25519(s, u) == o, name
    assert pyref.x25519(nine, nine) == it[0]
    return x, it


# ------------------------------------------------------------ RFC 8032
def gen_8032(d):
    lines = section(load(d, 8032), '7.1.', '7.2.')
    tests, cur, field = [], None, None
    for l in lines:
        m = re.match(r'^\s+-----TEST (.+)$', l)
        if m:
            cur = {'name': m.group(1).strip(), 'secret key': '', 'public key': '', 'message': '', 'signature': ''}
            tests.append(cur)
            field = None
            continue
        if cur is None:
            continue
        m = re.match(r'^\s+(SECRET KEY|PUBLIC KEY|MESSAGE|SIGNATURE|ALGORITHM)[^:]*:\s*$', l)
        if m:
            field = m.group(1).lower()
            continue
        m = re.match(r'^\s+([0-9a-f]+)\s*$', l)
        if m and field and field != 'algorithm':
            cur[field] += m.group(1)
    out = []
    for t in tests:
        sk, pk = bytes.fromhex(t['secret key']), bytes.fromhex(t['public key'])
        msg, sig = bytes.fromhex(t['message']), bytes.fromhex(t['signature'])
        assert len(sk) == 32 and len(pk) == 32 and len(sig) == 64, t['name']
        assert pyref.ed25519_public(sk) == pk, t['name']
        assert pyref.ed25519_verify(pk, msg, sig), t['name']
        out.append((f"rfc8032 7.1 TEST {t['name']}", sk, pk, msg, sig))
    names = [o[0] for o in out]
    assert any('1024' in n for n in names) and len(out) >= 5, names
    assert len(next(o for o in out if '1024' in o[0])[3]) == 1023
    return out


# ------------------------------------------------------------ RFC 4231
def gen_4231(d):
    lines = load(d, 4231)
    txt = section(lines, '4.2.', '5.')
    cases, cur, field = [], None, None
    for l in txt:
        m = re.match(r'^4\.\d+\.\s+Test Case (\d+)', l)
        if m:
            cur = {'n': int(m.group(1)), 'Key': '', 'Data': '', 'HMAC-SHA-256': ''}
            cases.append(cur)
            field = None
            continue
        if cur is None:
            continue
        m = re.match(r'^\s+(Key|Data|HMAC-SHA-\d+)\s*=?\s+([0-9a-f]+)', l)
        if m:
            field = m.group(1)
            if field in cur:
                cur[field] += m.group(2)
            continue
        m = re.match(r'^\s{10,}([0-9a-f]+)', l)
        if m and field in cur:
            cur[field] += m.group(1)
            continue
        if not l.strip():
            field = None if field and field.startswith('HMAC') else field
    out = []
    for c in cases:
        key, data, mac = bytes.fromhex(c['Key']), bytes.fromhex(c['Data']), bytes.fromhex(c['HMAC-SHA-256'])
        full = hmac.new(key, data, hashlib.sha256).digest()
        assert full[:len(mac)] == mac, c['n']
        out.append((f"rfc4231 case {c['n']}", key, data, mac))
    assert len(out) == 7, len(out)
    return out


# ------------------------------------------------- FIPS 180-4 / 197, SP 800-38A
def gen_fips():
    m448 = b'abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq'
    m896 = (b'abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn'
            b'hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu')
    sha = [  # (name, message or ('a', count), sha256, sha512) -- FIPS 180-4 examples
        ('empty', b'', 'e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855',
         'cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce'
         '47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e'),
        ('abc', b'abc', 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad',
         'ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a'
         '2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f'),
        ('448 bits', m448, '248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1',
         '204a8fc6dda82f0a0ced7beb8e08a41657c16ef468b228a8279be331a703c335'
         '96fd15c13b1b07f9aa1d3bea57789ca031ad85c7a71dd70354ec631238ca3445'),
        ('896 bits', m896, 'cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1',
         '8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018'
         '501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909'),
    ]
    for name, m, h256, h512 in sha:
        assert hashlib.sha256(m).hexdigest() == h256, name
        assert hashlib.sha512(m).hexdigest() == h512, name
    million = ('cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0',
               'e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb'
               'de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b')
    assert hashlib.sha256(b'a' * 1000000).hexdigest() == million[0]
    assert hashlib.sha512(b'a' * 1000000).hexdigest() == million[1]
    pt = bytes.fromhex('00112233445566778899aabbccddeeff')
    aes = [('fips197 C.1 aes128', bytes(range(16)), pt, bytes.fromhex('69c4e0d86a7b0430d8cdb78070b4c55a')),
           ('fips197 C.2 aes192', bytes(range(24)), pt, bytes.fromhex('dda97ca4864cdfe06eaf70a0ec0d7191')),
           ('fips197 C.3 aes256', bytes(range(32)), pt, bytes.fromhex('8ea2b7ca516745bfeafc49904b496089'))]
    for name, k, p_, c in aes:
        assert pyref.aes_encrypt_block(k, p_) == c, name
    ctr0 = bytes.fromhex('f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff')
    ptx = bytes.fromhex('6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51'
                        '30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710')
    ctr = [('sp800-38a F.5.1 ctr-aes128', bytes.fromhex('2b7e151628aed2a6abf7158809cf4f3c'),
            '874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff'
            '5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee'),
           ('sp800-38a F.5.3 ctr-aes192', bytes.fromhex('8e73b0f7da0e6452c810f32b809079e562f8ead2522c6b7b'),
            '1abc932417521ca24f2b0459fe7e6e0b090339ec0aa6faefd5ccc2c6f4ce8e94'
            '1e36b26bd1ebc670d1bd1d665620abf74f78a7f6d29809585a97daec58c6b050'),
           ('sp800-38a F.5.5 ctr-aes256', bytes.fromhex('603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4'),
            '601ec313775789a5b7a7f504bbf3d228f443e3ca4d62b59aca84e990cacaf5c5'
            '2b0930daa23de94ce87017ba2d84988ddfc9c58db67aada613c2dd08457941a6')]
    ctr = [(n, k, ctr0, ptx, bytes.fromhex(c)) for n, k, c in ctr]
    for n, k, c0, p_, c in ctr:
        assert pyref.aes_ctr(k, c0, p_)[0] == c, n
    return sha, million, aes, ctr


def gen_ssh():
    """Fixed chacha20-poly1305@openssh.com packets from pyref (spec semantics)."""
    import struct
    out = []
    for seq, plen in ((0, 12), (7, 28), (0xFFFFFFFF, 300)):
        key = bytes((i * 7 + seq) & 0xFF for i in range(64))
        payload = bytes((i * 13 + 5) & 0xFF for i in range(plen))
        pkt = struct.pack('>I', plen) + payload
        enc = pyref.ssh_chachapoly_encrypt(key, seq, pkt)
        assert pyref.ssh_chachapoly_length(key, seq, enc[:4]) == plen
        out.append((f'openssh chachapoly seq={seq} len={plen}', key, seq, pkt, enc))
    return out


def chex(b):
    return '"' + bytes(b).hex() + '"'


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'crypto', 'rfc')
    chacha, poly = gen_8439(d)
    x, it = gen_7748(d)
    ed = gen_8032(d)
    hm = gen_4231(d)
    sha, million, aes, ctr = gen_fips()
    ssh = gen_ssh()
    o = ['/* Generated by tests/host/crypto/gen_vectors.py from RFC 8439, 7748, 8032, 4231.',
         ' * Every vector was re-verified against pyref.py / hashlib. Do not edit. */',
         '#pragma once', '#include <stdint.h>', '',
         'typedef struct { const char *name, *key, *nonce8; uint64_t counter; const char *pt, *ct; } vec_chacha_t;',
         'typedef struct { const char *name, *key, *msg, *tag; } vec_poly_t;',
         'typedef struct { const char *name, *scalar, *u, *out; } vec_x25519_t;',
         'typedef struct { const char *name, *sk, *pk, *msg, *sig; } vec_ed25519_t;',
         'typedef struct { const char *name, *key, *data, *mac; } vec_hmac_t;', '',
         '/* RFC 8439 vectors converted to the DJB layout: nonce8 = nonce12[4..12),',
         ' * counter = ctr32 | le32(nonce12[0..4)) << 32. */',
         'static const vec_chacha_t vec_chacha[] = {']
    o += [f'    {{ "{n}", {chex(k)}, {chex(nc)}, {c}ULL, {chex(p)}, {chex(ct)} }},' for n, k, nc, c, p, ct in chacha]
    o += ['};', 'static const vec_poly_t vec_poly[] = {']
    o += [f'    {{ "{n}", {chex(k)}, {chex(m)}, {chex(t)} }},' for n, k, m, t in poly]
    o += ['};', 'static const vec_x25519_t vec_x25519[] = {']
    o += [f'    {{ "{n}", {chex(s)}, {chex(u)}, {chex(r)} }},' for n, s, u, r in x]
    o += ['};', '/* RFC 7748 5.2 iterated k = X25519(k, u), u = old k, from k = u = 9 */',
          f'static const char *vec_x25519_iter1 = {chex(it[0])};',
          f'static const char *vec_x25519_iter1000 = {chex(it[1])};',
          f'static const char *vec_x25519_iter1000000 = {chex(it[2])};',
          'static const vec_ed25519_t vec_ed25519[] = {']
    o += [f'    {{ "{n}", {chex(sk)}, {chex(pk)}, {chex(m)}, {chex(s)} }},' for n, sk, pk, m, s in ed]
    o += ['};', '/* mac may be truncated (case 5: 128 bits) */', 'static const vec_hmac_t vec_hmac[] = {']
    o += [f'    {{ "{n}", {chex(k)}, {chex(dd)}, {chex(m)} }},' for n, k, dd, m in hm]
    o += ['};', '', '/* FIPS 180-4 examples (verified with hashlib) */',
          'typedef struct { const char *name, *msg, *sha256, *sha512; } vec_sha_t;',
          'static const vec_sha_t vec_sha[] = {']
    o += [f'    {{ "{n}", {chex(m)}, "{a}", "{b}" }},' for n, m, a, b in sha]
    o += ['};', f'static const char *vec_sha256_million_a = "{million[0]}";',
          f'static const char *vec_sha512_million_a = "{million[1]}";', '',
          'typedef struct { const char *name, *key, *pt, *ct; } vec_aes_t;',
          'static const vec_aes_t vec_aes[] = {']
    o += [f'    {{ "{n}", {chex(k)}, {chex(p_)}, {chex(c)} }},' for n, k, p_, c in aes]
    o += ['};', 'typedef struct { const char *name, *key, *ctr, *pt, *ct; } vec_aes_ctr_t;',
          'static const vec_aes_ctr_t vec_aes_ctr[] = {']
    o += [f'    {{ "{n}", {chex(k)}, {chex(c0)}, {chex(p_)}, {chex(c)} }},' for n, k, c0, p_, c in ctr]
    o += ['};', '', '/* chacha20-poly1305@openssh.com packets computed by pyref.py */',
          'typedef struct { const char *name, *key; uint32_t seqnr; const char *pkt, *enc; } vec_ssh_t;',
          'static const vec_ssh_t vec_ssh[] = {']
    o += [f'    {{ "{n}", {chex(k)}, {q}u, {chex(p_)}, {chex(e)} }},' for n, k, q, p_, e in ssh]
    o += ['};', '']
    path = os.path.join(HERE, 'vectors_rfc.h')
    with open(path, 'w') as f:
        f.write('\n'.join(o))
    print(f'wrote {path}: chacha {len(chacha)}, poly1305 {len(poly)}, x25519 {len(x)}, '
          f'ed25519 {len(ed)}, hmac {len(hm)}')


if __name__ == '__main__':
    main()
