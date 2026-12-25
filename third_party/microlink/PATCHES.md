# Patches to the vendored MicroLink / wireguard-lwip tree

Each deviation is recorded here; upstream sources under `tools/cache/ref/microlink`
stay pristine, and a re-vendoring must re-apply these notes.

## 1. `wireguard_lwip/src/crypto/refc/blake2s.c` — zero-length update must not read

Upstream `blake2s_update(ctx, in, inlen)` enters its loop condition only, but the
body reads `in[i]` — a call with `in == NULL` and `inlen == 0` therefore
dereferences address 0. MicroLink hits this on the normal Noise path:
`ml_noise_read_msg2()` derives the transport keys with
`noise_hkdf(state->ck, NULL, 0, tx_key, rx_key)`, so finishing a handshake faults
on the device (found by ASan in `tests/host/tailscale/run.sh`).

CardputerOS adds an early return for `inlen == 0 || in == NULL`. A zero-length
update absorbs nothing, which is what RFC 7693 streaming hashing means; digests
of any non-empty stream are unchanged, verified by the BLAKE2s answer tests in
that suite (OpenSSL-calibrated vectors).

## 2. `wireguard_lwip/src/wireguard-platform-esp32.c` — removed, not replaced here

The ESP-IDF platform file (NVS-backed tai64n floor, `esp_timer`, `esp_fill_random`)
is excluded from the vendor copy. CardputerOS implements the four-symbol contract
in `net/tailscale/wg_platform_cz.c`; the settings key `tailscale.wg_floor` plays
the role of the NVS monotonic floor.

## 3. Files excluded at vendoring time (ESP-IDF only, no Tailscale transport logic)

`ml_cellular.c`, `ml_at_socket.c`, `ml_at_validate.c`, `ml_ota.c`,
`ml_peer_nvs.c`, `ml_config_httpd.c`, `ml_config_html.h`, `ml_net_switch.c`,
and the ESP-only headers under `include/` that go with them. Everything kept is
either protocol code or the wireguard-lwip data plane.

## 4. `src/ml_noise.c` — kept pristine (upstream `se` is spec-compliant)

Noise IK's `se` token is `DH(initiator_static, responder_ephemeral)` (Noise
spec Section 7.2/7.5). Verified live against `controlplane.tailscale.com:80`
on real Cardputer Zero hardware (`tests/host/tailscale` matches the same spec).

## 5. CM0 (Cortex-A53 `+nocrypto`) Performance Profile & Upstream Candidates

Measured on real Cardputer Zero hardware (RP3A0 / BCM2710A1, Cortex-A53 @ 1 GHz,
no ARMv8 AES/SHA instructions) via `tailscale bench` (`build e6354f578a17c828`):

These are the numbers of the code that the port brought, before section 6 replaced it:

| Primitive | Measured on CM0 | Notes |
|---|---:|---|
| `x25519` (32-bit `refc/x25519.c`) | 2,987 us/op | 3–4 ops/handshake (~10–12 ms total) |
| `blake2s` (128 B) | 4 us/op | Negligible |
| `chacha20poly1305` encrypt (1420 B WG MTU) | 34 us/pkt (**41.76 MB/s**) | ~25 us ChaCha20 + ~9 us Poly1305-donna-32 |
| `chacha20poly1305` decrypt (1420 B WG MTU) | 34 us/pkt (**41.76 MB/s**) | Verified bit-exact round-trip (`verify=OK`) |

### Direct UDP vs DERP Relay Interpretation
- **Direct WireGuard UDP**: Data-plane AEAD (`41.8 MB/s`) is ~10× faster than
  CM0's 2.4 GHz Wi-Fi link, so crypto is not the throughput ceiling on direct
  peer-to-peer paths.
- **DERP TLS Relay**: Adds TLS record framing/encryption, TCP
  framing, and relay round-trip latency; always measure Direct UDP and DERP
  separately (`tailscale status` reports `direct(...)` and `derp(...)` counters
  independently).

### Candidate Upstream / Future Patches (not applied yet; kept upstream-clean)
1. **Zero-copy DERP/WireGuard buffer reuse**: Avoid per-packet heap allocations
   in `ml_derp.c` / `ml_wg_mgr.c` once the live control-plane loop is wired.

## 6. X25519, ChaCha20-Poly1305 and Poly1305 come from `lib/crypto`

Upstream carries its own `crypto/refc/{x25519,chacha20,chacha20poly1305,poly1305-donna}`, a second
Poly1305 and a tag comparison inside `src/nacl_box.c`, and `crypto_zero` / `crypto_equal` in
`wireguard_lwip/src/crypto.c`. The system already has each of them, so a defect in one had to be looked
for in several places. They are not vendored any more:

* `wireguard_lwip/src/crypto.h` includes `x25519.h` and `chacha20poly1305.h` from `net/tailscale/shim/`,
  thin wrappers that keep upstream's names, argument order and nonce form on `cz_x25519`,
  `cz_chacha20poly1305_*` and `cz_xchacha20poly1305_*`; `crypto_zero` and `crypto_equal` are macros on
  `cz_secure_zero` and `cz_ct_memeq`.
* `src/nacl_box.c` calls `cz_poly1305` and `cz_ct_memeq`. Its Salsa20 / HSalsa20 and
  `crypto/refc/blake2s.c` stay: nothing else in the system has them.

Before the removal both versions were run side by side on random input (20,000 messages for each AEAD,
3,000 X25519 products, 2,000 boxes): identical, except that upstream's X25519 did not ignore the top bit of a
public key as RFC 7748 section 5 asks. `tests/host/tailscale` keeps answers of the removed code.

`tailscale bench` under QEMU's instruction count (`-icount shift=0`, 1 us = 1000 instructions; not yet on the
device): X25519 2,915 -> 707 us, a 1420-byte packet 47 -> 20 us each way.

When re-vendoring, leave these files out and keep the two include lines.
