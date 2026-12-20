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

## 4. `src/ml_noise.c` — Noise IK `se` must use the initiator's ephemeral key

`ml_noise_read_msg2()` mixed "se" as
`DH(initiator_static_private, responder_ephemeral_public)`. No responder can
reproduce that: Noise IK defines se as
`DH(responder_static_private, initiator_ephemeral_public)`, so the initiator has
to derive the equal value with its own *ephemeral private* key and the
responder's *static public* key
(`DH(initiator_ephemeral_private, responder_static_public)`).

Measured before the patch in `tests/host/tailscale`: msg2 authentication returned
`ESP_ERR_INVALID_MAC`, and a spec-order responder's transport keys differed
completely (client tx `0000…` after the failed read versus a derived responder
key). After the patch both sides agree byte for byte, which is asserted by the
same suite (checks "Noise keys agree with a spec-order responder").

Without this fix no Tailscale control-plane session could ever be established,
so it is kept in the vendor copy and re-applied on any future re-vendoring.

## 5. CM0 (Cortex-A53 `+nocrypto`) Performance Profile & Upstream Candidates

Measured on real Cardputer Zero hardware (RP3A0 / BCM2710A1, Cortex-A53 @ 1 GHz,
no ARMv8 AES/SHA instructions) via `tailscale bench` (`build e6354f578a17c828`):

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
- **DERP TLS Relay**: Adds mbedTLS TLS 1.2 record framing/encryption, TCP
  framing, and relay round-trip latency; always measure Direct UDP and DERP
  separately (`tailscale status` reports `direct(...)` and `derp(...)` counters
  independently).

### Candidate Upstream / Future Patches (not applied yet; kept upstream-clean)
1. **64-bit X25519 (`__uint128_t` 5×51-bit limbs on AArch64)**: Cuts handshake
   CPU time from ~12 ms to <1 ms.
2. **`poly1305-donna-64.h` + NEON 4-block ChaCha20**: Cuts per-packet CPU time
   from 34 us to ~10 us, freeing Cortex-A53 cycles when streaming H.264 + UI
   concurrently over Tailscale.
3. **Zero-copy DERP/WireGuard buffer reuse**: Avoid per-packet heap allocations
   in `ml_derp.c` / `ml_wg_mgr.c` once the live control-plane loop is wired.
