# net/tailscale — Tailscale client (MicroLink port)

The Tailscale transport comes from `CamM2325/microlink` and its embedded
`wireguard-lwip`, vendored under `third_party/` and wired to CardputerOS by
this module. Public API: [include/cz/tailscale.h](../../include/cz/tailscale.h).
Settings keys are documented in `docs/USAGE.md` and `config/settings.ini`.

## What is compiled into the kernel

| Piece | Where | Why it builds cleanly here |
|---|---|---|
| WireGuard protocol core | `third_party/microlink/wireguard_lwip/src/wireguard.c` | no platform calls beyond the four-symbol contract below |
| lwIP netif wrapper | `.../src/wireguardif.c` | needs FreeRTOS + ESP-IDF core-lock stand-ins (`net/tailscale/shim/`) |
| Peer routing filter | `.../src/wireguard-filter.c` | pure longest-prefix logic |
| Reference crypto | `.../src/crypto/refc/{blake2s,chacha20,chacha20poly1305,poly1305-donna,x25519}.c` + `crypto.c` | plain C, little-endian limb code, fine on Cortex-A53 |
| Noise ts2021 handshake | `third_party/microlink/src/ml_noise.c` | only `esp_log`, `esp_random` and a trimmed internal header are shimmed |
| crypto_box for DISCO | `third_party/microlink/src/nacl_box.c` | portMUX → `cz_irq_save()/cz_irq_restore()` |
| JSON | `third_party/cjson/cJSON.c` | libc-only |
| TLS client (Mbed TLS) | `third_party/mbedtls/library/*` (34 files) | see the configuration section |

CardputerOS-side units in `net/tailscale/`:
`tailscale.c` (settings, lazy worker thread, shell command),
`ts_state.c` (state machine + credential redaction),
`ts_map.c` (MapResponse JSON → peer table and hostname resolution),
`ts_disco.c` (DISCO ping/pong/call-me-maybe), `ts_stun.c` (STUN binding
request/response), `wg_platform_cz.c` (the WireGuard platform contract),
`ml_log.c` (runtime log level for the ESP-style macros).

## Platform shims (`net/tailscale/shim/`)

* `sdkconfig.h` — `CONFIG_ML_MAX_PEERS 32`; Verbose logging stays compiled out.
* `esp_log.h` / `esp_err.h` — `ESP_LOG*` onto `cz_log()`, `esp_err_t` onto int.
* `freertos/FreeRTOS.h` + `freertos/semphr.h` — static mutexes onto recursive
  `cz_mutex_t`; `portMUX_TYPE` onto `cz_irq_save()/cz_irq_restore()` (short
  non-blocking critical sections, exactly what a single-core ESP-IDF build does).
* `arch/sys_arch.h` — this is a **NO_SYS=1** lwIP port: there is no tcpip thread,
  so `sys_thread_tcpip(LWIP_CORE_LOCK_QUERY_HOLDER)` truthfully answers "the
  caller holds the stack" outside IRQ context and `tcpip_try_callback()` runs the
  function there. That matches `LWIP_ASSERT_CORE_LOCKED()` in
  `net/core/port/lwipopts.h`. Keep WireGuard work on the net thread.
* `microlink_internal.h` — the upstream header describes a five-task ESP-IDF
  architecture (queues, event groups, esp_netif, NVS) which cannot transfer. The
  shim carries only what `ml_noise.c` reads, with identical field names and
  sizes. Anything needing more fails loudly instead of mis-binding.

## Two vendored defects were fixed (third_party/microlink/PATCHES.md)

Both were found by `tests/host/tailscale/run.sh`, not by reading:

1. **refc `blake2s_update(ctx, NULL, 0)` dereferenced NULL.** MicroLink reaches
   it on the normal Noise path when deriving transport keys
   (`noise_hkdf(ck, NULL, 0, tx, rx)`) — ASan caught the fault. A zero-length
   update now absorbs nothing. Non-empty digests are unchanged (OpenSSL-verified
   vectors stay green).
2. **Noise IK `se` used an unreproducible pairing.** Upstream mixed msg2's `se`
   as `DH(initiator_static_private, responder_ephemeral)`. Noise defines se as
   `DH(responder_static_private, initiator_ephemeral_public)`, so an initiator
   must derive the equal value with its own ephemeral private key and the
   responder's static public key. Measured before the patch: msg2 returned
   `ESP_ERR_INVALID_MAC` and a spec-order responder derived unrelated keys;
   after it: `client tx == responder out1` and `client rx == responder out2`
   byte for byte (the suite prints both hexes).

## Configuration of the vendored Mbed TLS

Without CZ_NODE, `third_party/mbedtls/cz/mbedtls_config_cz.h` is a PSA-free **TLS 1.2 client**:
ECDHE (X25519 and P-256/P-384), ChaCha20-Poly1305, AES-GCM/CBC+HMAC, SHA-256/384/512,
X.509 with PEM CA bundles, SNI, no server code, no entropy module — randomness
arrives through `mbedtls_ssl_conf_rng()`/`mbedtls_ctr_drbg_seed()` bound to
`cz_random_bytes()`.

CZ_NODE builds extend the shared configuration with TLS 1.2 server
support, RSA signatures, X.509 date checks using the wall clock and CRLs.
The JS runtime owns its own credentials, callbacks and connections.

TLS 1.3 was measured as unavailable without the PSA core: `ssl_tls13_keys.c` calls
`psa_key_derivation_*`/`psa_import_key()` unconditionally, which would drag in
`psa_crypto.c` (+14 files) and an `MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG` hook. The
vendor copy therefore ships the TLS 1.2 closure only. Tailscale's control plane
negotiates TLS 1.2 today; docs state this plainly rather than pretending 1.3 support.

Mbed TLS is dual-licensed Apache-2.0 OR GPL-2.0-or-later; this project takes the
Apache-2.0 side (AGENTS.md permits permissive licences only).

## Power behaviour (the important part)

With `tailscale.enabled=0` — the shipped default — nothing is allocated, no
thread is created, no socket is opened and no timer is registered, so the idle
path is untouched: **0 added wakeups/s**. `tailscale up` opts in for one boot;
`tailscale down` removes the worker (it parks on a wait queue, never polls).
The vendored `wireguardif` 400 ms `sys_timeout` is not armed because this module
does not attach a tunnel netif yet; when it does, drive keepalive/rekey through
`wireguardif_periodic()` instead of the timer, and check `power` before/after.

## Status of each stage (honest ledger)

* Proven offline, host suite (`sh tests/host/tailscale/run.sh`, ASan + UBSan):
  BLAKE2s answer tests, X25519 cross-checked against lib/crypto's monocypher
  path, ChaCha20-Poly1305 cross-checked against an independent lib/crypto AEAD
  build, Noise ts2021 framing + key agreement against a spec-order responder,
  transport round-trip and tamper rejection, DISCO ping/pong/call-me-maybe build
  and parse (wrong sender key and tampered MAC refused), STUN request/response
  including FINGERPRINT recomputed independently and transaction-id
  anti-spoofing, MapResponse JSON → peer table with both resolve rules and their
  negatives, Expired → `-CZ_EAUTH`, malformed JSON refusal, state machine rules,
  and credential redaction of `AuthKey`, `authkey=`, `--auth-key`, `"Private key"`
  in every assignment on a line.
* Proven in QEMU: boot with the module linked, `tailscale status` printing
  `state=disabled ... authkey=<empty>` without a panic (integration check).
* Not yet verified: registration against a real tailnet. The control-plane
  request builder, HTTP/2 framing (`ml_h2.c`) and DERP (`ml_derp.c`) are vendored
  but not compiled here; `cz_tailscale_up()` therefore reports
  `connecting`/`disconnected` honestly and says the bring-up is pending instead
  of claiming a session. `wg0` (wireguardif) is compiled but no tunnel netif is
  attached yet, which also keeps the 400 ms timer out of the idle path.

## Tests

* Host: `sh tests/host/tailscale/run.sh` — 85 assertions, both sanitizer passes.
* Integration: `python3 tests/integration/run_all.py -B build/<task> --artifacts build/<task>/artifacts -k net`
  plus the QEMU script check used by the verifier (`mkimage` + `tailscale status`).
* Real hardware: see `docs/HW_BRINGUP.md` for the measured run.
