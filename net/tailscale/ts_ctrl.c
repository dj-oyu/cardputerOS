/* Live Tailscale ts2021 control-plane client (Noise IK over TCP:80 + HTTP/2).
 *
 * Reuses vendored ml_noise.c (patched Noise IK), ml_h2.c (HTTP/2 framing),
 * cJSON, base64 (lib/crypto), and ts_map.c (MapResponse -> peer table).
 * Auth keys and private keys are never printed or logged. */
#include "ts_priv.h"
#include "microlink_internal.h"
#include "crypto.h"
#include "cJSON.h"

#include <cz/kernel.h>
#include <cz/crypto.h>
#include <cz/mem.h>
#include <cz/net.h>
#include <cz/services.h>
#include <stdio.h>
#include <string.h>

#define TS_CTRL_TAG     "ts_ctrl"
#define TS_MAX_NOISE_PT 16384u
#define TS_MAX_H2_BODY  (128u * 1024u)

static const u8 k_x25519_base[32] = { 9 };

static void to_hex(const u8 *in, size_t n, char *out)
{
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = hx[in[i] >> 4];
        out[i * 2 + 1] = hx[in[i] & 0xF];
    }
    out[n * 2] = '\0';
}

static void key_load_or_gen(const char *setting, u8 priv[32], u8 pub[32])
{
    const char *saved = cz_setting_get(setting, "");
    if (saved && ts_parse_key32(saved, priv) == 32) {
        wireguard_x25519(pub, priv, k_x25519_base);
        return;
    }
    cz_random_bytes(priv, 32);
    priv[0] &= 248u;
    priv[31] = (u8)((priv[31] & 127u) | 64u);
    wireguard_x25519(pub, priv, k_x25519_base);
    char hex[65];
    to_hex(priv, 32, hex);
    (void)cz_setting_set(setting, hex);
}

void ts_keys_ensure(ts_ctx_t *t)
{
    if (t->keys_ready)
        return;
    key_load_or_gen("tailscale.machine_key", t->machine_priv, t->machine_pub);
    key_load_or_gen("tailscale.node_key", t->wg_priv, t->wg_pub);
    key_load_or_gen("tailscale.disco_key", t->disco_priv, t->disco_pub);
    t->keys_ready = true;
}

/* ---- TCP + Noise transport framing --------------------------------------- */

typedef struct {
    cz_sock_t *sk;
    ml_noise_state_t noise;
    u8 *extra;
    size_t extra_len;
    size_t extra_off;
    bool has_challenge;
    u8 challenge[32];
} ctrl_conn_t;

static int sock_read_exact(ctrl_conn_t *c, u8 *dst, size_t n, int timeout_ms)
{
    size_t got = 0;
    if (c->extra && c->extra_off < c->extra_len) {
        size_t avail = c->extra_len - c->extra_off;
        size_t take = avail < n ? avail : n;
        memcpy(dst, c->extra + c->extra_off, take);
        c->extra_off += take;
        got += take;
    }
    u64 deadline = cz_time_ms() + (u64)timeout_ms;
    while (got < n) {
        long left = (long)(deadline - cz_time_ms());
        if (left <= 0)
            return -CZ_ETIMEDOUT;
        ssize_t r = cz_sock_read(c->sk, dst + got, n - got, (int)left);
        if (r < 0)
            return (int)r;
        if (r == 0)
            return -CZ_ETIMEDOUT;
        got += (size_t)r;
    }
    return 0;
}

static int noise_send(ctrl_conn_t *c, const u8 *pt, size_t len)
{
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > TS_MAX_NOISE_PT)
            chunk = TS_MAX_NOISE_PT;
        size_t ct_len = chunk + 16u;
        u8 *frame = cz_malloc(3u + ct_len);
        if (!frame)
            return -CZ_ENOMEM;
        frame[0] = 0x04;
        frame[1] = (u8)((ct_len >> 8) & 0xFFu);
        frame[2] = (u8)(ct_len & 0xFFu);
        esp_err_t er = ml_noise_encrypt(c->noise.tx_key, c->noise.tx_nonce++,
                                        NULL, 0, pt + off, chunk, frame + 3);
        int r = (er == ESP_OK && cz_sock_write(c->sk, frame, 3u + ct_len) == (ssize_t)(3u + ct_len))
                    ? 0 : -CZ_EIO;
        cz_free(frame);
        if (r < 0)
            return r;
        off += chunk;
    }
    return 0;
}

static int noise_recv(ctrl_conn_t *c, u8 **pt_out, size_t *len_out, int timeout_ms)
{
    u8 hdr[3];
    int r = sock_read_exact(c, hdr, 3, timeout_ms);
    if (r < 0)
        return r;
    u16 flen = (u16)(((u16)hdr[1] << 8) | hdr[2]);
    if (hdr[0] != 0x04 || flen < 16u)
        return -CZ_EPROTO;
    u8 *ct = cz_malloc(flen);
    u8 *pt = cz_malloc(flen - 16u + 1u);
    if (!ct || !pt) {
        cz_free(ct);
        cz_free(pt);
        return -CZ_ENOMEM;
    }
    r = sock_read_exact(c, ct, flen, timeout_ms);
    if (r == 0 && ml_noise_decrypt(c->noise.rx_key, c->noise.rx_nonce++,
                                   NULL, 0, ct, flen, pt) != ESP_OK)
        r = -CZ_EPROTO;
    cz_free(ct);
    if (r < 0) {
        cz_free(pt);
        return r;
    }
    pt[flen - 16u] = '\0';
    *pt_out = pt;
    *len_out = flen - 16u;
    return 0;
}

/* Parse EarlyNoise proactive frames (\xff\xff\xffTS + 4B len + JSON) to extract
 * nodeKeyChallenge and keep rx_nonce aligned before H2 starts. */
static void drain_early_noise(ctrl_conn_t *c)
{
    u8 *acc = cz_malloc(2048);
    if (!acc)
        return;
    size_t acc_len = 0;
    for (int i = 0; i < 6; i++) {
        u8 *pt = NULL;
        size_t plen = 0;
        if (noise_recv(c, &pt, &plen, i == 0 ? 1500 : 120) < 0)
            break;
        if (acc_len + plen < 2048) {
            memcpy(acc + acc_len, pt, plen);
            acc_len += plen;
        }
        cz_free(pt);
        if (acc_len >= 9 && memcmp(acc, "\xff\xff\xffTS", 5) == 0) {
            u32 jlen = ((u32)acc[5] << 24) | ((u32)acc[6] << 16) |
                       ((u32)acc[7] << 8) | (u32)acc[8];
            if (acc_len >= 9u + jlen) {
                acc[9u + jlen] = '\0';
                cJSON *j = cJSON_Parse((const char *)(acc + 9));
                const cJSON *ch = j ? cJSON_GetObjectItemCaseSensitive(j, "nodeKeyChallenge") : NULL;
                if (cJSON_IsString(ch) && ts_parse_key32(ch->valuestring, c->challenge) == 32)
                    c->has_challenge = true;
                cJSON_Delete(j);
                break;
            }
        }
    }
    cz_free(acc);
}

static int ts_noise_upgrade(ctrl_conn_t *c, const ts_ctx_t *t)
{
    ml_noise_init(&c->noise, t->machine_priv, t->machine_pub, NULL);
    u8 msg1[128];
    size_t msg1_len = 0;
    if (ml_noise_write_msg1(&c->noise, msg1, &msg1_len) != ESP_OK)
        return -CZ_EIO;
    char b64[256];
    if (!cz_base64_encode(b64, sizeof(b64), msg1, msg1_len))
        return -CZ_EIO;

    char req[512];
    int rl = snprintf(req, sizeof(req),
        "POST /ts2021 HTTP/1.1\r\n"
        "Host: %s\r\n"
        "Upgrade: tailscale-control-protocol\r\n"
        "Connection: Upgrade\r\n"
        "User-Agent: Tailscale\r\n"
        "X-Tailscale-Handshake: %s\r\n"
        "Content-Length: 0\r\n\r\n",
        ML_CTRL_HOST, b64);
    if (rl <= 0 || cz_sock_write(c->sk, req, (size_t)rl) != rl)
        return -CZ_EIO;

    u8 *resp = cz_malloc(2048);
    if (!resp)
        return -CZ_ENOMEM;
    ssize_t got = cz_sock_read(c->sk, resp, 2047, 10000);
    if (got <= 0) {
        CZ_LOGW(TS_CTRL_TAG, "upgrade read failed: %d", (int)got);
        cz_free(resp);
        return -CZ_EIO;
    }
    resp[got] = '\0';
    if (strncmp((char *)resp, "HTTP/1.1 101", 12) != 0) {
        CZ_LOGW(TS_CTRL_TAG, "upgrade rejected (len=%d): %.48s", (int)got, (char *)resp);
        cz_free(resp);
        return -CZ_EPROTO;
    }
    char *sep = strstr((char *)resp, "\r\n\r\n");
    if (!sep) {
        CZ_LOGW(TS_CTRL_TAG, "upgrade missing CRLFCRLF (len=%d)", (int)got);
        cz_free(resp);
        return -CZ_EPROTO;
    }
    size_t off = (size_t)((u8 *)sep - resp) + 4u;
    size_t rem = (size_t)got - off;
    if (rem > 0) {
        c->extra = cz_malloc(rem);
        if (c->extra) {
            memcpy(c->extra, resp + off, rem);
            c->extra_len = rem;
            c->extra_off = 0;
        }
    }
    cz_free(resp);

    u8 m2[51];
    int mr = sock_read_exact(c, m2, 51, 10000);
    if (mr < 0) {
        CZ_LOGW(TS_CTRL_TAG, "msg2 read failed: %d", mr);
        return mr;
    }
    u16 m2_len = (u16)(((u16)m2[1] << 8) | m2[2]);
    if (m2[0] != 0x02 || m2_len != 48u) {
        CZ_LOGW(TS_CTRL_TAG, "msg2 bad hdr: type=0x%02x len=%u", m2[0], m2_len);
        return -CZ_EPROTO;
    }
    if (ml_noise_read_msg2(&c->noise, m2 + 3, 48) != ESP_OK) {
        CZ_LOGW(TS_CTRL_TAG, "ml_noise_read_msg2 failed");
        return -CZ_EPROTO;
    }
    CZ_LOGI(TS_CTRL_TAG, "noise handshake OK");
    drain_early_noise(c);
    return 0;
}

/* ---- HTTP/2 over Noise --------------------------------------------------- */

static int h2_post_json(ctrl_conn_t *c, u32 stream_id, const char *path,
                        const char *json, u8 **resp_out, size_t *resp_len)
{
    size_t jlen = strlen(json);
    u8 *tx = cz_malloc(jlen + 512u);
    if (!tx)
        return -CZ_ENOMEM;
    int p = ml_h2_build_headers_frame(tx, jlen + 512u, "POST", path,
                                      ML_CTRL_HOST, "application/json", stream_id, false);
    int d = p > 0 ? ml_h2_build_data_frame(tx + p, jlen + 512u - (size_t)p,
                                           (const u8 *)json, jlen, stream_id, true) : -1;
    int r = (p > 0 && d > 0) ? noise_send(c, tx, (size_t)(p + d)) : -CZ_EINVAL;
    cz_free(tx);
    if (r < 0)
        return r;

    u8 *body = cz_malloc(TS_MAX_H2_BODY);
    u8 *rxbuf = cz_malloc(65536);
    if (!body || !rxbuf) {
        cz_free(body);
        cz_free(rxbuf);
        return -CZ_ENOMEM;
    }
    size_t blen = 0, rlen = 0;
    bool done = false;
    u64 deadline = cz_time_ms() + 15000u;
    while (!done && cz_time_ms() < deadline) {
        u8 *pt = NULL;
        size_t plen = 0;
        r = noise_recv(c, &pt, &plen, 5000);
        if (r < 0)
            break;
        if (rlen + plen <= 65536u) {
            memcpy(rxbuf + rlen, pt, plen);
            rlen += plen;
        }
        cz_free(pt);
        size_t pos = 0;
        while (pos + 9u <= rlen) {
            u32 fl = ((u32)rxbuf[pos] << 16) | ((u32)rxbuf[pos + 1] << 8) | rxbuf[pos + 2];
            u8 ft = rxbuf[pos + 3], ff = rxbuf[pos + 4];
            u32 sid = (((u32)rxbuf[pos + 5] & 0x7Fu) << 24) | ((u32)rxbuf[pos + 6] << 16) |
                      ((u32)rxbuf[pos + 7] << 8) | rxbuf[pos + 8];
            if (pos + 9u + fl > rlen)
                break;
            const u8 *fp = rxbuf + pos + 9u;
            if (ft == 0x04 && !(ff & 0x01)) {
                u8 ack[16];
                int al = ml_h2_build_settings_ack(ack, sizeof(ack));
                if (al > 0) (void)noise_send(c, ack, (size_t)al);
            } else if (ft == 0x00 && sid == stream_id) {
                if (blen + fl < TS_MAX_H2_BODY) {
                    memcpy(body + blen, fp, fl);
                    blen += fl;
                }
                if (fl > 0) {
                    u8 wu[32];
                    int w1 = ml_h2_build_window_update(wu, sizeof(wu), 0, fl);
                    int w2 = ml_h2_build_window_update(wu + w1, sizeof(wu) - (size_t)w1, sid, fl);
                    if (w1 > 0 && w2 > 0) (void)noise_send(c, wu, (size_t)(w1 + w2));
                }
                if (ff & 0x01)
                    done = true;
            } else if (ft == 0x01 && sid == stream_id && (ff & 0x01)) {
                done = true;
            }
            pos += 9u + fl;
        }
        if (pos > 0) {
            memmove(rxbuf, rxbuf + pos, rlen - pos);
            rlen -= pos;
        }
    }
    cz_free(rxbuf);
    if (!done) {
        cz_free(body);
        return r < 0 ? r : -CZ_EPROTO;
    }
    body[blen] = '\0';
    *resp_out = body;
    *resp_len = blen;
    return 0;
}

static char *build_register_json(const ts_ctx_t *t, const ctrl_conn_t *c)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddNumberToObject(root, "Version", ML_CTRL_PROTOCOL_VER);
    char hx[65], kstr[80];
    to_hex(t->wg_pub, 32, hx);
    snprintf(kstr, sizeof(kstr), "nodekey:%s", hx);
    cJSON_AddStringToObject(root, "NodeKey", kstr);

    const char *akey = cz_setting_get("tailscale.authkey", "");
    if (akey && *akey) {
        cJSON *auth = cJSON_CreateObject();
        cJSON_AddStringToObject(auth, "AuthKey", akey);
        cJSON_AddItemToObject(root, "Auth", auth);
    }
    cJSON *hi = cJSON_CreateObject();
    cJSON_AddStringToObject(hi, "Hostname", t->hostname);
    cJSON_AddStringToObject(hi, "OS", "cardputeros");
    cJSON_AddItemToObject(root, "Hostinfo", hi);

    if (c->has_challenge) {
        u8 ch[32], resp[32];
        memcpy(ch, c->challenge, 32);
        ch[31] &= 0x7Fu;
        wireguard_x25519(resp, t->wg_priv, ch);
        to_hex(resp, 32, hx);
        snprintf(kstr, sizeof(kstr), "chalresp:%s", hx);
        cJSON_AddStringToObject(root, "NodeKeyChallengeResponse", kstr);
    }
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

/* update: only tells the server about us, the answer has no peers. */
static char *build_map_json(const ts_ctx_t *t, bool update)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddNumberToObject(root, "Version", ML_CTRL_PROTOCOL_VER);
    char hx[65], kstr[80];
    to_hex(t->wg_pub, 32, hx);
    snprintf(kstr, sizeof(kstr), "nodekey:%s", hx);
    cJSON_AddStringToObject(root, "NodeKey", kstr);
    to_hex(t->disco_pub, 32, hx);
    snprintf(kstr, sizeof(kstr), "discokey:%s", hx);
    cJSON_AddStringToObject(root, "DiscoKey", kstr);
    cJSON_AddBoolToObject(root, "Stream", false);
    if (update)
        cJSON_AddBoolToObject(root, "OmitPeers", true);
    cJSON_AddBoolToObject(root, "KeepAlive", true);
    cJSON_AddStringToObject(root, "Compress", "");
    cJSON *hi = cJSON_CreateObject();
    cJSON_AddStringToObject(hi, "Hostname", t->hostname);
    cJSON_AddStringToObject(hi, "OS", "cardputeros");
    cJSON *ni = cJSON_CreateObject();
    cJSON_AddNumberToObject(ni, "PreferredDERP", t->derp_home);        /* 0 = not known yet */
    cJSON_AddItemToObject(hi, "NetInfo", ni);
    cJSON_AddItemToObject(root, "Hostinfo", hi);

    /* Advertise our local LAN UDP:51820 endpoint so same-LAN peers can reach
     * us directly without waiting for STUN/DERP. */
    cz_netinfo_t neti;
    if (cz_net_info(&neti) == 0 && neti.has_ip && neti.ip) {
        char ipstr[16], ep[32];
        cz_ip_to_str(neti.ip, ipstr);
        snprintf(ep, sizeof(ep), "%s:51820", ipstr);
        cJSON *eps = cJSON_CreateArray();
        if (eps) {
            cJSON_AddItemToArray(eps, cJSON_CreateString(ep));
            cJSON_AddItemToObject(root, "Endpoints", eps);
        }
    }
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

int ts_ctrl_sync(ts_ctx_t *t, volatile bool *stop)
{
    ts_keys_ensure(t);
    ctrl_conn_t c;
    memset(&c, 0, sizeof(c));
    int r = cz_tcp_connect(ML_CTRL_HOST, 80, 10000, &c.sk);
    if (r < 0) {
        snprintf(t->last_error, sizeof(t->last_error), "ctrl tcp connect failed (%d)", r);
        return r;
    }
    if (*stop) { r = -CZ_ECANCELED; goto out; }
    r = ts_noise_upgrade(&c, t);
    if (r < 0) {
        snprintf(t->last_error, sizeof(t->last_error), "noise upgrade failed (%d)", r);
        goto out;
    }
    u8 pref[64];
    int pl = ml_h2_build_preface(pref, sizeof(pref));
    if (pl <= 0 || noise_send(&c, pref, (size_t)pl) < 0) {
        snprintf(t->last_error, sizeof(t->last_error), "h2 preface failed");
        r = -CZ_EIO;
        goto out;
    }
    char *reg_json = build_register_json(t, &c);
    u8 *reg_resp = NULL;
    size_t reg_len = 0;
    r = reg_json ? h2_post_json(&c, 1, "/machine/register", reg_json, &reg_resp, &reg_len) : -CZ_ENOMEM;
    cz_free(reg_json);
    if (reg_resp)
        CZ_LOGI(TS_CTRL_TAG, "register resp: %u bytes, head=%.48s", (unsigned)reg_len, (char *)reg_resp);
    cz_free(reg_resp);
    if (r < 0) {
        snprintf(t->last_error, sizeof(t->last_error), "register failed (%d)", r);
        goto out;
    }
    if (*stop) { r = -CZ_ECANCELED; goto out; }
    char *map_json = build_map_json(t, false);
    const int told = t->derp_home;
    u8 *map_resp = NULL;
    size_t map_len = 0;
    r = map_json ? h2_post_json(&c, 3, "/machine/map", map_json, &map_resp, &map_len) : -CZ_ENOMEM;
    cz_free(map_json);
    if (r < 0) {
        snprintf(t->last_error, sizeof(t->last_error), "map fetch failed (%d)", r);
        goto out;
    }
    u8 *js = map_resp;
    size_t jlen = map_len;
    if (map_len >= 5 && map_resp[4] == '{') {
        u32 le = (u32)map_resp[0] | ((u32)map_resp[1] << 8) |
                 ((u32)map_resp[2] << 16) | ((u32)map_resp[3] << 24);
        js = map_resp + 4;
        jlen = (le > 0 && le <= map_len - 4u) ? (size_t)le : (map_len - 4u);
        js[jlen] = '\0';
    }
    CZ_LOGI(TS_CTRL_TAG, "map resp: total=%u json=%u head=%.48s",
            (unsigned)map_len, (unsigned)jlen, (char *)js);
    int applied = ts_map_apply_json(t, (const char *)js, jlen);
    cz_free(map_resp);
    if (applied < 0 || t->vpn_ip == 0) {
        snprintf(t->last_error, sizeof(t->last_error), "map parse failed (%d)", applied);
        r = applied < 0 ? applied : -CZ_EPROTO;
        goto out;
    }
    CZ_LOGI(TS_CTRL_TAG, "registered + map applied (%d peers, %d relay regions)", t->n_peers, t->n_regions);
    r = 0;
    /* Where peers can reach us through a relay: known only now, from the list. */
    t->derp_home = ts_derp_choose(t, stop);
    if (t->derp_home != told && !*stop) {
        map_json = build_map_json(t, true);
        map_resp = NULL;
        const int u = map_json ? h2_post_json(&c, 5, "/machine/map", map_json, &map_resp, &map_len) : -CZ_ENOMEM;
        cz_free(map_json);
        cz_free(map_resp);
        if (u < 0)
            CZ_LOGW(TS_CTRL_TAG, "home region not reported (%d)", u);
    }
out:
    cz_free(c.extra);
    if (c.sk) cz_sock_close(c.sk);
    return r;
}
