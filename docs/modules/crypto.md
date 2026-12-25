# crypto (lib/crypto)

Cryptographic primitives for SSH, key files and Tailscale, plus the system CSPRNG. Contract:
`include/cz/crypto.h`. Everything except `random.c` / `cmd.c` is portable C (no kernel
headers) and is built for both the target and the host test suite.

## Files
| File | What |
|---|---|
| `sha256.c`, `sha512.c`, `hmac.c` | SHA-256/512 (streaming + one-shot), HMAC-SHA256 (contexts are copyable) |
| `chacha20.c` | ChaCha20, DJB variant (64-bit nonce + 64-bit counter). 4-way SIMD path (GCC/clang generic vectors -> NEON) for >= 256 bytes, scalar for the rest |
| `poly1305.c` | Poly1305, 44-bit limbs with `unsigned __int128` (mul/umulh) |
| `chachapoly.c` | `chacha20-poly1305@openssh.com` exactly as OpenSSH `cipher-chachapoly.c` |
| `aead.c` | ChaCha20-Poly1305 of RFC 8439 and XChaCha20-Poly1305 (WireGuard, Noise and the cookie reply of `net/tailscale`) |
| `aes.c` | AES-128/192/256 encrypt + CTR, constant-time bitsliced (BearSSL `aes_ct64` core, MIT) |
| `legacy.c` | SHA-1, SHA-384, AES decryption + CBC + GCM, RSA (PKCS#1 v1.5 and PSS signatures, OAEP, key generation; 512–4096 bits), ECDSA / ECDH / key generation on P-256, P-384, P-521 (raw or DER signatures, RFC 6979 nonces): thin wrappers around BearSSL's constant-time code (`third_party/bearssl`, MIT; the 64-bit "i62"/"m64" implementations where `__int128` exists). Context sizes are checked against BearSSL at build time |
| `curve25519.c` | X25519 / Ed25519 wrappers over Monocypher 4.0.2 (`third_party/monocypher`, own module) |
| `util.c` | `cz_ct_memeq`, `cz_secure_zero`, constant-time base64 |
| `drbg.c/.h` | Fast-key-erasure ChaCha20 DRBG core (portable) |
| `random.c` | Target CSPRNG: seeding, reseeding, `cz_random_*` (target only) |
| `kat.c` | `cz_crypto_selftest()`: known-answer tests for every primitive (portable) |
| `cmd.c` | `crypto [test\|bench\|rand n]` shell command (the benchmark includes AES-CBC decryption, AES-GCM, SHA-1 and ECDSA P-256); boot self test with `-D CZ_SELFTEST_CRYPTO` |

## Notes for users (ssh agent)
* chachapoly key layout: `key[0..31]` = K_2 (main: payload + Poly1305 key), `key[32..63]` = K_1
  (header: length only). This is the first 64 bytes of the SSH-derived key, exactly like
  OpenSSH's `chachapoly_new()`. `len` counts the 4 length bytes. `out == in` is allowed everywhere.
  Decrypt writes nothing unless the MAC verifies.
* `cz_ed25519_sign` re-derives the public key from the seed and ignores the `pub` argument
  (signing with a mismatched pair would leak the key). Verify rejects non-canonical S.
* `cz_x25519` returns -1 for an all-zero shared secret (low-order peer point).
* `cz_aes_ctr`: 128-bit big-endian counter, advanced by one per block, so keep split calls at
  multiples of 16. `cz_aes_init` with an invalid key length sets `rounds = 0`.
* `*_final` wipes the context. Copy an HMAC context after init to reuse the key.
* Additions to the header (additive only): `cz_random_add_entropy`, `cz_crypto_selftest`,
  `CZ_BASE64_ENCODED_LEN/DECODED_MAX`, `in == NULL` keystream mode for ChaCha20/AES-CTR, docs.

## CSPRNG (target)
Fast-key-erasure ChaCha20 DRBG: refills 256 bytes of keystream, uses the first 32 bytes as the
next key and wipes served bytes, so earlier output can't be recomputed. Seed = SHA-512 of
`cz_hwrng_read` (weak, 48 bytes), arch-timer jitter of memory walks (64 samples, or 512 without
the hardware RNG), boot time, wall clock, board serial/MAC, and the `cz_random_add_entropy` pool.
Seeded lazily on first use and again at `CZ_INIT_NET`. It reseeds after 1 MiB of output or 60 s,
and within about 1 s when new entropy was added or the hardware RNG is still missing. No timers
and no wake-ups (battery). It never waits for entropy; a reseed may yield briefly while
`cz_hwrng_read` waits for its FIFO. State updates are IRQ-safe. A missing or failing hardware
RNG gives one warning, `random: hardware RNG unavailable ...`, then jitter-only seeding.
Verified in QEMU both before the soc driver existed (warning, jitter) and after (`hwrng ok`).

Boot entropy from the firmware: the release card carries `cardputer.dtb` (a minimal device tree
written by `tools/mkimage.py`, loaded through `device_tree=` in config.txt). The firmware fills its
`/chosen` `rng-seed` / `kaslr-seed` with fresh random bytes; `kernel/core/dtb.c` copies them out
before the heap can reuse that memory and hands them to `cz_random_add_entropy` before the init
calls run, so the first seed already has them. Without the file the firmware passes no DTB and
seeding is as above. The boot log says whether the seed was found (`kernel: firmware DTB: N bytes,
M bytes of boot entropy in /chosen`, see `dmesg`). On the device: 72 bytes in a 1883-byte DTB, on a normal
boot and on a trial boot (run 38 in docs/HW_BRINGUP.md). A card from before this has no `cardputer.dtb`
and no `device_tree=` line: copy both from a new release card.

RSA key generation and other long operations call `cz__crypto_yield()` (`random.c`), which yields
every 4 ms; the host build defines it as a no-op.

## Testing
* Host: `tests/host/crypto/run.sh`. It builds with `-Werror` twice (SIMD and
  `-DCZ_CRYPTO_NO_VECTOR` scalar) and runs 5481 checks:
  * official vectors: FIPS 180-4 (including one million 'a'), RFC 4231 (all 7), RFC 8439 A.1-A.4
    plus 2.5.2 (converted to the DJB layout: `nonce8 = nonce12[4..12]`, `counter |= le32(nonce12[0..4]) << 32`),
    RFC 7748 (5.2, 6.1, 1 and 1000 iterations; `CZ_CRYPTO_SLOW=1` adds 1,000,000), RFC 8032 7.1
    (including TEST 1024 with the 1023-byte message), FIPS-197 C.1-C.3, SP 800-38A F.5.1/3/5;
  * differential tests against Monocypher (ChaCha20 across 32-bit and 64-bit counter wrap, Poly1305, SHA-512);
  * the RFC 8439 2.8.2 and XChaCha (draft A.3.1) messages, in-place use, every flipped bit refused with nothing written;
  * edge cases: tamper bit-flips, in-place operation, low-order X25519 points, S+L signatures, base64 errors, DRBG construction.
  * `xcheck.py` checks 1280 random cases against independent pure-Python references (`pyref.py`:
    ChaCha20, Poly1305, OpenSSH chachapoly, both AEADs, X25519, Ed25519 from RFC 8032 section 6, AES) plus
    hashlib/hmac/base64. It also uses OpenSSL when the `cryptography` package is installed
    (tried in a venv: passes).
  * `run.sh --openssh` fetches OpenSSH V_9_9_P1 `cipher-chachapoly.c`/`chacha.c`/`poly1305.c`
    into `build/crypto/openssh` and compares 3000 packets up to 35 KB, seqnr up to 2^32-1:
    encrypt, get_length and cross-decrypt are byte-identical.
  * `tests/host/crypto/vectors_rfc.h` is generated by `gen_vectors.py` from the RFC texts, and
    every vector is re-verified with pyref/hashlib before it is written.
  * Mutation check: 14 injected bugs (key order, rotations, carries, padding, ...) are all detected.
* Target: `python3 tools/build.py -B build/crypto -j4 -D CZ_SELFTEST_CRYPTO`, then
  `python3 tools/emu/czrun.py -k build/crypto/kernel8.img --expect "CRYPTO SELFTEST PASSED" --timeout 120`.
  Shell: `crypto test`, `crypto bench`, `crypto rand 32`.

## Performance
QEMU TCG wall-clock times are meaningless for the A53. The numbers below come from
`--qemu-arg=-icount --qemu-arg=shift=0`, where 1 guest µs = 1000 executed instructions. The A53
estimate assumes 0.8-1.0 instructions/cycle at 600 MHz. It is an estimate: measure on hardware
with `crypto bench`.

| Operation | Instructions | Est. A53 @600 MHz | Goal |
|---|---|---|---|
| X25519 | 525 k | ~0.9-1.1 ms | < 5 ms |
| Ed25519 verify | 820 k | ~1.4-1.7 ms | < 10 ms |
| Ed25519 sign (includes pub re-derivation, 393 k) | 808 k | ~1.4-1.7 ms | |
| ChaCha20 (4-way NEON) | 5.4 instr/byte (175 MB/s at 1 instr/ns) | ~65-100 MB/s | > 50 MB/s |
| chacha20-poly1305@openssh, 16 KB packets | 102 MB/s at 1 instr/ns | ~50-60 MB/s | |
| Poly1305 | 3.4 instr/byte | | |
| SHA-256 / SHA-512 | 43 / 28 instr/byte | ~11-14 / 16-20 MB/s | |
| AES-128-CTR (constant time) | 68 instr/byte | ~7-8 MB/s | |
| `cz_crypto_selftest()` | 3.8 M | ~5-8 ms | |

Plain QEMU wall clock on the Apple-silicon dev host: X25519 0.13 ms, ChaCha20 141 MB/s.
Host native: ChaCha20 1.7x Monocypher's.

## Limitations / TODO
* No hardware measurements yet. ChaCha20 >= 50 MB/s depends on A53 NEON throughput; if it falls
  short, interleave a scalar block with the 3 NEON blocks the way OpenSSL does.
* AES is constant time but slow (bitsliced, no ARMv8 crypto extensions); prefer chacha20-poly1305.
* Boot entropy: `kernel/core/dtb.c` copies `/chosen/rng-seed` and `kaslr-seed` from the firmware's DTB
  before the heap exists and feeds them to the CSPRNG before the init calls (72 bytes on the device,
  run 38 in docs/HW_BRINGUP.md). `docs/requests/crypto.md` lists optional further feeds.
* No AES decryption (CTR and SSH don't need it), no SHA-1/RSA/ECDSA (not required by our SSH
  algorithm set).
