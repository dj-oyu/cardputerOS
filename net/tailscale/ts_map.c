/* MapResponse / registration JSON parsing for the tailnet peer table
 * (net/tailscale, on vendored cJSON).
 *
 * Field names follow what upstream ml_coord.c reads; docs/modules/tailscale.md
 * records each one with its line reference:
 *   Peers[] / PeersChanged[]: ID, Name, Key, DiscoKey, Addresses[], Online,
 *   HomeDERP, DERP ("127.3.3.40:REGION"), Endpoints[] ("a.b.c.d:port")
 *   Node: Addresses[], HomeDERP, Key, Expired
 * Nothing here reads or stores a private key or an auth key - upstream does
 * not either; the WireGuard identity is generated locally.
 *
 * The peer table is pure data: the host suite drives it with fixtures and no
 * network at all. */
#include "ts_priv.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static u32 ip4_be(unsigned a, unsigned b, unsigned c, unsigned d)
{
    /* Network byte order (matches cz_net.h and lwIP ip4_addr_t: first octet
     * in the lowest byte on little-endian AArch64/x86_64). */
    return (u32)(a | (b << 8) | (c << 16) | (d << 24));
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int ts_parse_key32(const char *text, u8 out[32])
{
    if (!text)
        return -CZ_EINVAL;
    const char *p = text;
    /* Tailscale writes keys as "nodekey:hex" / "discokey:hex". */
    const char *colon = strchr(p, ':');
    if (colon && (size_t)(colon - p) <= 8)
        p = colon + 1;
    if (strlen(p) != 64)
        return -CZ_EINVAL;
    for (size_t i = 0; i < 32; i++) {
        int hi = hex_nibble(p[2 * i]), lo = hex_nibble(p[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return -CZ_EINVAL;
        out[i] = (u8)((hi << 4) | lo);
    }
    return 32;
}

/* Dotted quad, tolerating a CIDR suffix ("100.64.1.2/32"). BE or 0. */
static u32 parse_v4(const char *s)
{
    unsigned a, b, c, d;
    if (sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) != 4)
        return 0;
    if (a > 255 || b > 255 || c > 255 || d > 255)
        return 0;
    return ip4_be(a, b, c, d);
}

static bool text_has_colon(const char *s)
{
    return s && strchr(s, ':') != NULL;
}

/* "Name" loses its trailing dot exactly like upstream (ml_coord.c:1516). */
static void store_hostname(char out[TS_HOSTNAME_LEN], const char *name)
{
    size_t n = strlen(name);
    if (n >= TS_HOSTNAME_LEN)
        n = TS_HOSTNAME_LEN - 1;
    memcpy(out, name, n);
    if (n && out[n - 1] == '.')
        n--;
    out[n] = '\0';
}

void ts_peer_table_clear(ts_ctx_t *t)
{
    for (int i = 0; i < TS_MAX_PEERS; i++) {
        t->peers[i].active = false;
        t->peers[i].n_endpoints = 0;
    }
    t->n_peers = 0;
}

int ts_peer_count_online(const ts_ctx_t *t)
{
    int n = 0;
    for (int i = 0; i < TS_MAX_PEERS; i++)
        if (t->peers[i].active && t->peers[i].online)
            n++;
    return n;
}

static int peer_slot(ts_ctx_t *t, const u8 key[32])
{
    for (int i = 0; i < TS_MAX_PEERS; i++)
        if (t->peers[i].active && memcmp(t->peers[i].public_key, key, 32) == 0)
            return i;
    for (int i = 0; i < TS_MAX_PEERS; i++)
        if (!t->peers[i].active)
            return i;
    return -1;
}

int ts_peer_apply(ts_ctx_t *t, const ts_peer_t *p)
{
    if (!p->key_valid)
        return -CZ_EINVAL;
    int idx = peer_slot(t, p->public_key);
    if (idx < 0)
        return -CZ_ENOMEM;
    ts_peer_t *dst = &t->peers[idx];
    bool fresh = !dst->active;
    memcpy(dst->public_key, p->public_key, 32);
    dst->key_valid = true;
    if (p->disco_valid) {
        memcpy(dst->disco_key, p->disco_key, 32);
        dst->disco_valid = true;
    }
    store_hostname(dst->hostname, p->hostname);
    dst->vpn_ip = p->vpn_ip;
    dst->has_v6 = p->has_v6;
    memcpy(dst->vpn_ip6, p->vpn_ip6, 16);
    dst->online = p->online;
    dst->home_derp = p->home_derp;
    dst->n_endpoints = p->n_endpoints > TS_MAX_ENDPOINTS ? TS_MAX_ENDPOINTS
                                                         : p->n_endpoints;
    for (int i = 0; i < dst->n_endpoints; i++)
        dst->endpoints[i] = p->endpoints[i];
    dst->active = true;
    if (fresh)
        t->n_peers++;
    return idx;
}

int ts_peer_remove_by_hostname(ts_ctx_t *t, const char *name)
{
    for (int i = 0; i < TS_MAX_PEERS; i++) {
        if (!t->peers[i].active)
            continue;
        if (strcasecmp(t->peers[i].hostname, name) == 0) {
            t->peers[i].active = false;
            t->peers[i].n_endpoints = 0;
            t->n_peers--;
            return i;
        }
    }
    return -CZ_ENOENT;
}

/* Two rules, copied from upstream microlink_resolve() (microlink.c:1122-1149):
 * a full case-insensitive match first, then the short-name prefix rule where
 * the query is exactly the part before the first dot. */
static bool same_ci(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb)
            return false;
    }
    return true;
}

u32 ts_peer_resolve(const ts_ctx_t *t, const char *name)
{
    if (!name || !*name)
        return 0;
    size_t q_len = strlen(name);
    for (int i = 0; i < TS_MAX_PEERS; i++) {
        const ts_peer_t *p = &t->peers[i];
        if (!p->active || !p->hostname[0])
            continue;
        if (strlen(p->hostname) == q_len && same_ci(p->hostname, name, q_len))
            return p->vpn_ip;
    }
    for (int i = 0; i < TS_MAX_PEERS; i++) {
        const ts_peer_t *p = &t->peers[i];
        if (!p->active || !p->hostname[0])
            continue;
        const char *dot = strchr(p->hostname, '.');
        if (!dot)
            continue;
        size_t short_len = (size_t)(dot - p->hostname);
        /* "npc" matches "npc.example.ts.net"; "npcx" must not match it. */
        if (short_len == q_len && same_ci(p->hostname, name, q_len) &&
            p->hostname[q_len] == '.')
            return p->vpn_ip;
    }
    return 0;
}

/* ---- JSON ------------------------------------------------------------------ */

static int json_str_array_first_v4(const cJSON *arr, u32 *out, u8 v6[16],
                                   bool *has_v6)
{
    if (!cJSON_IsArray(arr))
        return -CZ_EINVAL;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        const char *s = cJSON_GetStringValue(it);
        if (!s)
            continue;
        if (text_has_colon(s)) {
            /* IPv6 is not tunnelled in this build (LWIP_IPV6=0), but remember
             * that the peer has one so status can say so. */
            if (has_v6)
                *has_v6 = true;
            if (v6)
                memset(v6, 0, 16);
            if (*out == 0)
                continue;
            return 0;
        }
        u32 ip = parse_v4(s);
        if (ip && *out == 0) {
            *out = ip;
            return 0;
        }
    }
    return -CZ_ENOENT;
}

static int apply_peer_json(ts_ctx_t *t, const cJSON *j)
{
    ts_peer_t p;
    memset(&p, 0, sizeof(p));
    /* Addresses[] entries may carry IPv6 as well; recorded but untunneled. */
    const cJSON *nm = cJSON_GetObjectItemCaseSensitive(j, "Name");
    if (cJSON_IsString(nm))
        store_hostname(p.hostname, nm->valuestring);
    const cJSON *key = cJSON_GetObjectItemCaseSensitive(j, "Key");
    if (cJSON_IsString(key))
        p.key_valid = ts_parse_key32(key->valuestring, p.public_key) == 32;
    const cJSON *dk = cJSON_GetObjectItemCaseSensitive(j, "DiscoKey");
    if (cJSON_IsString(dk))
        p.disco_valid = ts_parse_key32(dk->valuestring, p.disco_key) == 32;
    bool has_v6 = false;
    json_str_array_first_v4(cJSON_GetObjectItemCaseSensitive(j, "Addresses"),
                            &p.vpn_ip, p.vpn_ip6, &has_v6);
    p.has_v6 = has_v6;
    const cJSON *on = cJSON_GetObjectItemCaseSensitive(j, "Online");
    p.online = cJSON_IsTrue(on);
    const cJSON *hd = cJSON_GetObjectItemCaseSensitive(j, "HomeDERP");
    const char *old = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "DERP"));
    if (cJSON_IsNumber(hd))
        p.home_derp = hd->valueint;
    else if (old && !strncmp(old, "127.3.3.40:", 11))   /* the older form */
        p.home_derp = atoi(old + 11);
    const cJSON *eps = cJSON_GetObjectItemCaseSensitive(j, "Endpoints");
    if (cJSON_IsArray(eps)) {
        const cJSON *e = NULL;
        cJSON_ArrayForEach(e, eps) {
            const char *s = cJSON_GetStringValue(e);
            if (!s || p.n_endpoints >= TS_MAX_ENDPOINTS)
                continue;
            unsigned a, b, c, d, port;
            /* upstream ml_coord.c:1586 sscanf's five numbers */
            if (sscanf(s, "%u.%u.%u.%u:%u", &a, &b, &c, &d, &port) != 5)
                continue;
            if (a > 255 || b > 255 || c > 255 || d > 255 || port > 65535)
                continue;
            p.endpoints[p.n_endpoints].ip = ip4_be(a, b, c, d);
            p.endpoints[p.n_endpoints].port = (u16)port;
            p.endpoints[p.n_endpoints].valid = true;
            p.n_endpoints++;
        }
    }
    if (!p.key_valid)
        return -CZ_EINVAL;
    return ts_peer_apply(t, &p) >= 0 ? 1 : 0;
}

/* ---- relay regions ----------------------------------------------------------- */
const ts_derp_region_t *ts_derp_find(const ts_ctx_t *t, int id)
{
    for (int i = 0; i < t->n_regions; i++)
        if (t->regions[i].id == id)
            return &t->regions[i];
    return NULL;
}

int ts_derp_nearest(const ts_ctx_t *t, const u32 rtt_us[])
{
    int best = -1;
    for (int i = 0; i < t->n_regions; i++) {
        if (t->regions[i].avoid)
            continue;
        if (best < 0 || (rtt_us[i] && (!rtt_us[best] || rtt_us[i] < rtt_us[best])))
            best = i;
    }
    return best < 0 ? 0 : t->regions[best].id;
}

static int json_int(const cJSON *o, const char *name, int def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);
    return cJSON_IsNumber(v) ? v->valueint : def;
}

static void apply_derp_map(ts_ctx_t *t, const cJSON *map)
{
    const cJSON *regions = cJSON_GetObjectItemCaseSensitive(map, "Regions"), *r;
    if (!cJSON_IsObject(regions))
        return;                                 /* no change */
    t->n_regions = 0;
    cJSON_ArrayForEach(r, regions) {
        if (t->n_regions == TS_MAX_REGIONS)
            break;
        ts_derp_region_t *d = &t->regions[t->n_regions];
        memset(d, 0, sizeof(*d));
        d->id = json_int(r, "RegionID", 0);
        const char *code = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "RegionCode"));
        snprintf(d->code, sizeof(d->code), "%.7s", code ? code : "");
        d->avoid = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "Avoid")) ||
                   cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "NoMeasureNoHome"));
        const cJSON *n;
        cJSON_ArrayForEach(n, cJSON_GetObjectItemCaseSensitive(r, "Nodes")) {
            const char *host = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(n, "HostName"));
            const char *ip = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(n, "IPv4"));
            const int port = json_int(n, "DERPPort", 0), stun = json_int(n, "STUNPort", 0);
            if (d->n_nodes == TS_MAX_NODES || !host || !*host || strlen(host) >= sizeof(d->node[0].host) ||
                port < 0 || port > 65535 || stun > 65535 ||
                cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(n, "STUNOnly")))
                continue;
            ts_derp_node_t *o = &d->node[d->n_nodes++];
            snprintf(o->host, sizeof(o->host), "%s", host);
            o->ip = ip ? parse_v4(ip) : 0;
            o->port = port ? (u16)port : 443u;
            o->stun_port = stun < 0 ? 0 : stun ? (u16)stun : 3478u;
        }
        if (d->id > 0 && d->n_nodes)
            t->n_regions++;
    }
}

int ts_map_apply_json(ts_ctx_t *t, const char *json, size_t len)
{
    if (!json || len == 0 || len > (256u * 1024u))
        return -CZ_EINVAL;

    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root)
        return -CZ_EINVAL;

    /* Our own node: Addresses[0] becomes the local 100.x.y.z. */
    const cJSON *node = cJSON_GetObjectItemCaseSensitive(root, "Node");
    if (cJSON_IsObject(node)) {
        u32 ip = 0;
        json_str_array_first_v4(cJSON_GetObjectItemCaseSensitive(node, "Addresses"),
                                &ip, NULL, NULL);
        t->vpn_ip = ip;
    }

    apply_derp_map(t, cJSON_GetObjectItemCaseSensitive(root, "DERPMap"));

    int applied = 0;
    const char *lists[] = { "Peers", "PeersChanged", "peers" };
    for (unsigned li = 0; li < 3; li++) {
        const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, lists[li]);
        if (!cJSON_IsArray(arr))
            continue;
        const cJSON *p = NULL;
        cJSON_ArrayForEach(p, arr) {
            int r = apply_peer_json(t, p);
            if (r > 0)
                applied++;
        }
    }

    /* PeersRemoved: NodeID numbers are not tracked here; "nodekey:" strings
     * and hostnames are (upstream ml_coord.c:1646-1684 falls back the same). */
    const cJSON *gone = cJSON_GetObjectItemCaseSensitive(root, "PeersRemoved");
    if (cJSON_IsArray(gone)) {
        const cJSON *g = NULL;
        cJSON_ArrayForEach(g, gone) {
            const char *s = cJSON_GetStringValue(g);
            if (s && !text_has_colon(s) && s[0] != 'n')
                ts_peer_remove_by_hostname(t, s);
            else if (s && strncmp(s, "nodekey:", 8) == 0) {
                u8 k[32];
                if (ts_parse_key32(s + 8, k) == 32) {
                    for (int i = 0; i < TS_MAX_PEERS; i++)
                        if (t->peers[i].active &&
                            memcmp(t->peers[i].public_key, k, 32) == 0) {
                            t->peers[i].active = false;
                            t->n_peers--;
                        }
                }
            }
        }
    }

    bool expired = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(
                                     node ? node : root, "Expired"));
    cJSON_Delete(root);
    if (expired)
        return -CZ_EAUTH;               /* key expired: nothing to connect with */
    return applied;
}
