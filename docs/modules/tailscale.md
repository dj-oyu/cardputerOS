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
| BLAKE2s | `.../src/crypto/refc/blake2s.c` | plain C |
| X25519, ChaCha20-Poly1305, XChaCha20-Poly1305 | `lib/crypto`, behind `net/tailscale/shim/{x25519,chacha20poly1305}.h` | the system's own ([crypto.md](crypto.md)) |
| Noise ts2021 handshake | `third_party/microlink/src/ml_noise.c` | only `esp_log`, `esp_random` and a trimmed internal header are shimmed |
| crypto_box for DISCO | `third_party/microlink/src/nacl_box.c` | its Salsa20 with `lib/crypto`'s X25519 and Poly1305; portMUX → `cz_irq_save()/cz_irq_restore()` |
| JSON | `third_party/cjson/cJSON.c` | libc-only |
| TLS client (BearSSL) | `third_party/bearssl`, through `cz_tls_connect()` of `net/tls` | the system's TLS |

CardputerOS-side units in `net/tailscale/`:
`tailscale.c` (settings, lazy worker thread, shell command),
`ts_state.c` (state machine + credential redaction),
`ts_map.c` (MapResponse JSON → peer table and hostname resolution),
`ts_disco.c` (DISCO ping/pong/call-me-maybe), `ts_stun.c` (STUN binding
request/response), `ts_ctrl.c` (registration and map requests), `ts_wg.c` (wg0 and direct UDP),
`ts_derp.c` (the relays), `wg_platform_cz.c` (the WireGuard platform contract),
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
* `x25519.h`, `chacha20poly1305.h` — the names that WireGuard and Noise call, on `lib/crypto`
  (PATCHES.md, section 6).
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

## TLS

The control connection, the map stream and DERP use `cz_tls_*` ([tls.md](tls.md)): BearSSL for TLS 1.2 and `net/tls`'s own
TLS 1.3, the certificates on the card, the hardware's entropy. Until 2026-12 this module carried a copy of Mbed TLS.

## Power behaviour (the important part)

With `tailscale.enabled=0` — the shipped default — nothing is allocated, no
thread is created, no socket is opened and no timer is registered, so the idle
path is untouched: **0 added wakeups/s**. `tailscale up` opts in for one boot;
`tailscale down` removes the worker (it parks on a wait queue, never polls).
Connected, the worker calls `wireguardif_periodic()` every 400 ms (its keepalive and rekey clock) and otherwise
sleeps until a packet comes.

## Status of each stage (honest ledger)

* Proven offline, host suite (`sh tests/host/tailscale/run.sh`, ASan + UBSan):
  BLAKE2s answer tests, X25519 (RFC 7748), and the AEADs and crypto_box against
  the answers of the code that MicroLink brought, Noise ts2021 framing + key agreement against a spec-order responder,
  transport round-trip and tamper rejection, DISCO ping/pong/call-me-maybe build
  and parse (wrong sender key and tampered MAC refused), STUN request/response
  including FINGERPRINT recomputed independently and transaction-id
  anti-spoofing, MapResponse JSON → peer table with both resolve rules and their
  negatives, Expired → `-CZ_EAUTH`, malformed JSON refusal, state machine rules,
  and credential redaction of `AuthKey`, `authkey=`, `--auth-key`, `"Private key"`
  in every assignment on a line.
* Proven in QEMU: boot with the module linked, `tailscale status` printing
  `state=disabled ... authkey=<empty>` without a panic (integration check).
* Proven on the device against a real tailnet (HW_BRINGUP run 76): registration with a stored auth key, the
  peer table, direct WireGuard sessions with DISCO on the LAN, pings to five peers and incoming TCP (SSH).
* Proven on the device through DERP alone (run 77, `tailscale relay on`): the same pings and SSH, with our home in the
  peers' region and in another one.
* Not yet verified: direct connections through NAT (we announce our LAN address only, not the one STUN sees, and ignore
  call-me-maybe), an expired auth key.
* Connected, the idle system takes about 20 timer interrupts a second instead of about 6.

## Handshake timestamps

A peer accepts a handshake only when its TAI64N stamp is greater, byte by byte, than the last one it saw from us
(`ts_stamp_us`, `ts_stamp_bytes`). Until run 77 the stamp was little endian: to the peers our clock went back every 256 s, so a
new connection was refused for up to four minutes, most often after a reboot. **After updating from such a build** peers still
remember an old stamp, whose first byte is usually greater than the right one, and refuse us until they forget it: a PC did 5 minutes
after the device disconnected.

## Relays (`ts_derp.c`)

* The regions, their servers' names and ports come from the control server (`DERPMap`). Names like `derp20.tailscale.com` made
  from the number do not exist for every region.
* **Our home** is the region that answers a STUN request first (all are asked at once, at most 0.7 s at each `up`), or
  `tailscale.derp_region`. When nobody answers it is the first of the list. It is reported in a second map request, because
  peers send to us there.
* **A peer's home** is `HomeDERP`, in older answers `DERP` = `127.3.3.40:<region>`. A packet goes to the peer's home; when that is
  not ours, over a second connection (up to three, closed after 60 s without traffic).
* **When**: a peer without an endpoint at once, one without a session 5 s after it was wanted. A DISCO ping that arrives directly
  brings the direct path back.
* **Threads**: a TLS connection belongs to the worker; WireGuard sends from any thread, so `ts_derp_send()` queues up to 32
  packets. The worker sleeps on one semaphore that UDP, the relays' sockets and this queue post, at most 400 ms (the period of
  `wireguardif`).
* The home connection is made again when it breaks or is silent for 150 s, 5 s to 5 min apart. Connecting blocks the worker.

## Tests

* Host: `sh tests/host/tailscale/run.sh` — 119 assertions, both sanitizer passes.
* Integration: `python3 tests/integration/run_all.py -B build/<task> --artifacts build/<task>/artifacts -k net`
  plus the QEMU script check used by the verifier (`mkimage` + `tailscale status`).
* Real hardware: see `docs/HW_BRINGUP.md` for the measured run.
