/* Tailscale client (owner: net/tailscale).
 *
 * A port of CamM2325/microlink's transport stack onto CardputerOS: the
 * WireGuard data plane comes from the vendored wireguard-lwip tree
 * (third_party/microlink/wireguard_lwip), the Noise ts2021 control handshake
 * from the vendored ml_noise.c, DISCO endpoint discovery from the same packet
 * format as upstream ml_wg_mgr.c, and TLS for the control plane from the
 * TLS client of net/tls.
 *
 * Settings (documented in docs/USAGE.md and config/settings.ini):
 *   tailscale.enabled      0 by default. Disabled means: no thread, no timer,
 *                          no socket, zero idle wakeups per second.
 *   tailscale.authkey      "" by default. NEVER printed or logged anywhere by
 *                          this module - status shows only <set>/<empty>.
 *   tailscale.hostname     "cardputer-zero"
 *   tailscale.derp_region  0: the nearest DERP region; else its id (7 = Tokyo).
 *
 * What is verified end-to-end and what is not is stated in
 * docs/modules/tailscale.md; nothing here claims a connected tailnet unless
 * cz_tailscale_status() really reports CZ_TAILSCALE_CONNECTED.            */
#pragma once

#include <cz/types.h>

/* ---- states ---------------------------------------------------------------
 * The names are stable strings, used by `tailscale status`:
 *   disabled / disconnected / connecting / connected                      */
typedef enum {
    CZ_TS_DISABLED = 0,
    CZ_TS_DISCONNECTED,
    CZ_TS_CONNECTING,
    CZ_TS_CONNECTED,
} cz_ts_state_t;

const char *cz_ts_state_name(cz_ts_state_t s);

typedef enum {
    CZ_TS_PATH_NONE = 0,
    CZ_TS_PATH_DIRECT_UDP,       /* peer-to-peer WireGuard UDP (no relay) */
    CZ_TS_PATH_DERP_RELAY,       /* DERP TLS relay (measure separately!)  */
} cz_ts_path_t;

typedef struct {
    cz_ts_path_t path;           /* active transport path                 */
    u64      direct_tx_pkts;     /* WireGuard UDP packets sent direct     */
    u64      direct_rx_pkts;     /* WireGuard UDP packets recv direct     */
    u32      direct_rtt_us;      /* last direct DISCO/ping RTT (0 = n/a)  */
    u64      derp_tx_pkts;       /* DERP-relayed frames sent              */
    u64      derp_rx_pkts;       /* DERP-relayed frames received          */
    u32      derp_rtt_us;        /* last DERP-relayed RTT (0 = n/a)       */
} cz_tailscale_perf_t;

typedef struct {
    cz_ts_state_t state;
    bool     authkey_set;        /* only: a key exists; never its value */
    bool     enabled;            /* settings tailscale.enabled */
    char     hostname[64];       /* tailscale.hostname */
    int      derp_region;        /* the DERP region where peers reach us, 0 = none yet */
    char     derp_code[8];       /* "tok" */
    bool     derp_up;            /* connected to it */
    u32      vpn_ip;             /* own 100.x.y.z, network byte order; 0 = none */
    int      peer_count;         /* online peers known from the last map */
    char     last_error[48];     /* human summary, no secrets; empty if none */
    cz_tailscale_perf_t perf;    /* Direct UDP vs DERP relay metrics */
} cz_tailscale_status_t;

/* Start or restart the client. Returns 0 when the attempt was launched,
 * -CZ_EINVAL when tailscale.authkey is not configured, -CZ_ENODEV when the
 * network has no interface yet (the caller can retry after WiFi comes up). */
int cz_tailscale_up(void);

/* Stop everything: closes sockets, removes the wg0 tunnel if one existed and
 * leaves the state CZ_TS_DISCONNECTED (or CZ_TAILSCALE_DISABLED by setting).
 * Safe to call when already stopped; returns 0. */
int cz_tailscale_down(void);

/* Fills *out with the current status. Never touches SD or the network. */
int cz_tailscale_status(cz_tailscale_status_t *out);

/* Resolve a tailnet hostname to an IP address (network byte order).
 * Rules, as in upstream microlink_resolve(): case-insensitive full hostname
 * match first, then the short-name rule - "npc" matches
 * "npc.example.ts.net" but "npcx" and "example.ts.net" do not.
 * Returns 0 and *ip_out, or -CZ_ENOENT when no peer answers to the name. */
int cz_tailscale_resolve(const char *name, u32 *ip_out);

/* Redact anything that looks like a credential out of a log line, so a
 * captured console can never carry the auth key: keys named authkey /
 * AuthKey / NodeKeyChallengeResponse / "Private key", plus bearer URLs, have
 * their values replaced by "<redacted>". Returns the number of replacements. */
int cz_ts_redact(char *line, size_t len);
