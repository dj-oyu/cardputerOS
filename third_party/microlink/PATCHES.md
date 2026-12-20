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
