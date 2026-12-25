/* Internal contract for net/tailscale (not public - include/cz/tailscale.h
 * is the only exported surface).
 *
 * The context lives on the heap and exists only while the client is meant to
 * run; with tailscale.enabled=0 nothing is allocated and no thread exists. */
#pragma once

#include "cz/tailscale.h"
#include "cz/kernel.h"
#include "cz/net.h"
#include <ctype.h>
#include <stddef.h>
#include <stdint.h>

#define TS_MAX_PEERS       32
#define TS_MAX_ENDPOINTS   8
#define TS_HOSTNAME_LEN    64
#define TS_MAX_REGIONS     48
#define TS_MAX_NODES       3

typedef struct {
    u32 ip;                  /* network byte order; IPv4 only on v4 builds */
    u16 port;
    bool valid;
} ts_endpoint_t;

typedef struct {
    char host[64];
    u32  ip;                 /* network byte order, 0 = ask the DNS */
    u16  port, stun_port;    /* stun_port 0 = none */
} ts_derp_node_t;

typedef struct {
    int  id;
    char code[8];            /* "tok" */
    bool avoid;              /* not as our home */
    int  n_nodes;
    ts_derp_node_t node[TS_MAX_NODES];
} ts_derp_region_t;

typedef struct {
    bool active;
    u8   public_key[32];     /* WireGuard node key */
    bool key_valid;
    u8   disco_key[32];      /* DISCO (Curve25519) identity */
    bool disco_valid;
    char hostname[64];       /* as reported by the tailnet, dot stripped */
    u32  vpn_ip;             /* first address, network byte order */
    bool has_v6;
    u8   vpn_ip6[16];
    bool online;
    int  home_derp;          /* HomeDERP region id, 0 = unknown */
    ts_endpoint_t endpoints[TS_MAX_ENDPOINTS];
    int  n_endpoints;
} ts_peer_t;

typedef struct {
    cz_ts_state_t state;
    bool     enabled;            /* tailscale.enabled */
    bool     user_up;            /* `tailscale up` this boot */
    bool     authkey_set;        /* tailscale.authkey non-empty (value unseen) */
    char     hostname[64];       /* tailscale.hostname */
    int      derp_region;        /* tailscale.derp_region, 0 = the nearest */
    int      derp_home;          /* the region where peers reach us, 0 = not known yet */
    ts_derp_region_t regions[TS_MAX_REGIONS];   /* DERPMap of the control server */
    int      n_regions;
    u32      region_us[TS_MAX_REGIONS];         /* measured, 0 = no answer */
    u32      vpn_ip;             /* our own address once registered (BE) */
    char     last_error[48];
    cz_tailscale_perf_t perf;    /* Direct UDP vs DERP relay metrics */
    u8       machine_priv[32];
    u8       machine_pub[32];
    u8       wg_priv[32];
    u8       wg_pub[32];
    u8       disco_priv[32];
    u8       disco_pub[32];
    bool     keys_ready;
    ts_peer_t peers[TS_MAX_PEERS];
    int      n_peers;
} ts_ctx_t;

/* ---- peer table (ts_map.c) ------------------------------------------------- */
void ts_peer_table_clear(ts_ctx_t *t);
int  ts_peer_count_online(const ts_ctx_t *t);
/* Apply one peer record parsed out of a MapResponse. ip stays BE. */
int  ts_peer_apply(ts_ctx_t *t, const ts_peer_t *p);
int  ts_peer_remove_by_hostname(ts_ctx_t *t, const char *name);
/* Upstream resolve rules: full match then short-name prefix rule. Returns the
 * address in network byte order or 0. */
u32  ts_peer_resolve(const ts_ctx_t *t, const char *name);

/* ---- control-plane JSON (ts_map.c) ----------------------------------------
 * "hex:xx.."/"nodekey:" prefixes are tolerated. Returns bytes written. */
int  ts_parse_key32(const char *text, u8 out[32]);
/* Parse a MapResponse / registration Node into ctx; returns peer records
 * applied, or -CZ_EINVAL on malformed JSON. */
int  ts_map_apply_json(ts_ctx_t *t, const char *json, size_t len);
const ts_derp_region_t *ts_derp_find(const ts_ctx_t *t, int id);
/* The region with the shortest time (0 = no answer), else the first allowed one; 0 without a list. */
int  ts_derp_nearest(const ts_ctx_t *t, const u32 rtt_us[]);

/* ---- relays (ts_derp.c): the worker thread only, except ts_derp_send ------- */
int  ts_derp_choose(ts_ctx_t *t, volatile bool *stop);
void ts_derp_start(ts_ctx_t *t);
void ts_derp_stop(void);
void ts_derp_tick(ts_ctx_t *t);
bool ts_derp_up(void);
cz_sem_t *ts_work(void);             /* posted when there is something for the worker: packets, bytes, stop */
int  ts_derp_send(const u8 key[32], const u8 *data, size_t len);

/* ---- DISCO + STUN (ts_disco.c) -------------------------------------------- */
/* Build a DISCO ping/pong/call-me-maybe packet exactly as upstream formats
 * require (see docs/modules/tailscale.md). Returns packet length or <0. */
size_t ts_disco_build_ping(u8 *out, size_t cap, const u8 our_disco_pub[32],
                           const u8 peer_disco_pub[32], const u8 our_disco_priv[32],
                           const u8 wg_node_pub[32], const u8 txid[12],
                           const u8 nonce[24]);
size_t ts_disco_build_pong(u8 *out, size_t cap, const u8 our_disco_pub[32],
                            const u8 peer_disco_pub[32], const u8 our_disco_priv[32],
                            const u8 nonce[24], const u8 txid[12],
                            u32 src_ip, u16 src_port);
size_t ts_disco_build_call_me_maybe(u8 *out, size_t cap, const u8 our_disco_pub[32],
                                    const u8 peer_disco_pub[32],
                                    const u8 our_disco_priv[32], const u8 nonce[24],
                                    const u8 txid[12],
                                    const ts_endpoint_t *eps, int n_eps);
typedef enum { TS_DISCO_NONE = 0, TS_DISCO_PING, TS_DISCO_PONG, TS_DISCO_CALL_ME_MAYBE }
    ts_disco_type_t;
/* Decrypt and classify one inbound DISCO packet; expect_txid (may be NULL)
 * must match the id inside the encrypted part. *sender_key points at the
 * sender disco public key inside the packet when the MAC verifies. */
ts_disco_type_t ts_disco_parse(const u8 *pkt, size_t len, const u8 peer_disco_pub[32],
                                const u8 our_disco_priv[32], const u8 expect_txid[12],
                                const u8 **sender_key, u8 *plain_out, size_t plain_cap,
                                size_t *plain_len);
/* A pong reports the source it saw as ::ffff:a.b.c.d plus BE port. */
bool ts_disco_pong_source(const u8 *plain, size_t plain_len, u32 *ip_be, u16 *port);

/* ---- state machine (ts_state.c) ------------------------------------------- */
bool ts_transition_ok(cz_ts_state_t from, cz_ts_state_t to);
int  ts_apply_transition(ts_ctx_t *t, cz_ts_state_t to, const char *why);

u64  ts_stamp_us(i64 wall_us, u64 boot_us, u64 *last);     /* for WireGuard handshakes, wg_platform_cz.c */
void ts_stamp_bytes(u64 us, u8 out[12]);

/* STUN (RFC 8489 + Tailscale's SOFTWARE/FINGERPRINT attributes). */
size_t ts_stun_build_request(u8 *out, size_t cap, u8 txid[12]);
int    ts_stun_parse_response(const u8 *pkt, size_t len, const u8 txid[12],
                              u32 *ip_be, u16 *port);

/* ---- live control plane (ts_ctrl.c) & WireGuard/DERP data plane (ts_wg.c) */
void ts_keys_ensure(ts_ctx_t *t);
int  ts_ctrl_sync(ts_ctx_t *t, volatile bool *stop);
int  ts_wg_start(ts_ctx_t *t);
void ts_wg_stop(ts_ctx_t *t);
void ts_wg_tick(ts_ctx_t *t);
void ts_wg_from_derp(ts_ctx_t *t, const u8 key[32], const u8 *pkt, size_t len);
void ts_wg_force_relay(bool on);     /* everything through DERP, to test it */
bool ts_wg_relay_forced(void);
void ts_wg_wake_peer(const ts_ctx_t *t, u32 vpn_ip);
