/* SSH transport layer (RFC 4253): version exchange, binary packet protocol,
 * curve25519-sha256 key exchange (RFC 8731), ssh-ed25519 host keys
 * (RFC 8709), chacha20-poly1305@openssh.com / aes-ctr + hmac-sha2-256(-etm),
 * strict KEX (kex-strict-*-v00@openssh.com), ext-info (RFC 8308), re-keying.
 *
 * Threads: one "reader" thread per connection calls ssh_tp_recv(); it runs
 * key exchanges synchronously when the peer's KEXINIT arrives.  Any thread
 * may send.  Application messages built while our KEXINIT is outstanding are
 * either queued (control messages, ssh_tx_begin) or wait for the new keys
 * (channel data, ssh_tx_begin_data).                                        */
#include "ssh_int.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>

static const char KEX_ALGS[]     = "curve25519-sha256,curve25519-sha256@libssh.org";
static const char HOSTKEY_ALGS[] = "ssh-ed25519";
static const char CIPHERS[]      = "chacha20-poly1305@openssh.com,aes128-ctr,aes256-ctr";
static const char MACS[]         = "hmac-sha2-256-etm@openssh.com,hmac-sha2-256";

/* ---- connection object -------------------------------------------------------- */
ssh_conn_t *ssh_conn_new(int role, ssh_io_t *io)
{
    ssh_conn_t *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->role = role;
    c->io = io;
    snprintf(c->peer, sizeof(c->peer), "%s", io->peer[0] ? io->peer : "?");
    c->refs = 1;
    c->tx.block = c->rx.block = 8;
    c->rekey_limit = SSH_REKEY_BYTES;
    ssh_wq_init(&c->wq);
    ssh_buf_init(&c->txb);
    ssh_buf_init(&c->kex_local);
    ssh_buf_init(&c->deferred);
    c->last_rx_ms = ssh_os_now_ms();
    return c;
}

void ssh_conn_ref(ssh_conn_t *c) { c->refs++; }

void ssh_conn_unref(ssh_conn_t *c)
{
    if (--c->refs > 0)
        return;
    for (int i = 0; i < SSH_MAX_CHANS; i++)
        if (c->chans[i])
            ssh_chan_free(c->chans[i]);
    if (c->io)
        c->io->close(c->io);
    ssh_buf_free(&c->txb);
    ssh_buf_free(&c->kex_local);
    ssh_buf_free(&c->deferred);
    if (c->rxb) {
        cz_secure_zero(c->rxb, c->rxb_cap);
        free(c->rxb);
    }
    ssh_wq_destroy(&c->wq);
    cz_secure_zero(c, sizeof(*c));
    free(c);
}

void ssh_conn_fail(ssh_conn_t *c, const char *fmt, ...)
{
    if (!c->dead) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(c->err, sizeof(c->err), fmt, ap);
        va_end(ap);
        if (!c->closing)
            SSH_LOGW("%s: %s", c->peer, c->err);
        c->dead = true;
        for (int i = 0; i < SSH_MAX_CHANS; i++)
            if (c->chans[i]) cz_tty_signal_input(&c->chans[i]->tty);
    }
    ssh_wq_wake(&c->wq);
}

/* ---- raw I/O ---------------------------------------------------------------------- */
/* Read exactly n bytes. Returns n, 0 if nothing arrived within first_timeout,
 * <0 on error (a stall in the middle of a packet is an error). */
static int read_full(ssh_conn_t *c, u8 *buf, size_t n, int first_timeout)
{
    size_t got = 0;
    while (got < n) {
        int r = c->io->read(c->io, buf + got, n - got, got ? SSH_IO_TIMEOUT_MS : first_timeout);
        if (r == 0) {
            if (got == 0)
                return 0;
            return -CZ_ETIMEDOUT;
        }
        if (r < 0)
            return r;
        got += (size_t)r;
    }
    return (int)n;
}

static int io_fail(ssh_conn_t *c, int r)
{
    if (r == -CZ_ECLOSED || r == -CZ_ECONNRESET)
        ssh_conn_fail(c, "connection closed by peer");
    else
        ssh_conn_fail(c, "I/O error %d", r);
    return r < 0 ? r : -CZ_EIO;
}

/* ---- version exchange ------------------------------------------------------------- */
static int version_exchange(ssh_conn_t *c)
{
    snprintf(c->v_local, sizeof(c->v_local), "%s", SSH_VERSION_STRING);
    char line[300];
    int n = snprintf(line, sizeof(line), "%s\r\n", c->v_local);
    int r = c->io->write(c->io, line, (size_t)n);
    if (r < 0)
        return io_fail(c, r);
    for (int lines = 0; lines < 64; lines++) {
        size_t len = 0;
        for (;;) {
            u8 ch;
            r = read_full(c, &ch, 1, SSH_IO_TIMEOUT_MS);
            if (r == 0)
                r = -CZ_ETIMEDOUT;
            if (r < 0)
                return io_fail(c, r);
            if (ch == '\n')
                break;
            if (len >= 255) {
                ssh_conn_fail(c, "identification line too long");
                return -CZ_EPROTO;
            }
            line[len++] = (char)ch;
        }
        if (len && line[len - 1] == '\r')
            len--;
        line[len] = 0;
        if (strncmp(line, "SSH-", 4) != 0)
            continue;               /* pre-banner text (servers may send it) */
        if (strncmp(line, "SSH-2.0-", 8) != 0 && strncmp(line, "SSH-1.99-", 9) != 0) {
            ssh_conn_fail(c, "unsupported protocol version: %.40s", line);
            return -CZ_EPROTO;
        }
        if (len >= sizeof(c->v_peer)) {
            ssh_conn_fail(c, "identification line too long");
            return -CZ_EPROTO;
        }
        snprintf(c->v_peer, sizeof(c->v_peer), "%.*s", (int)len, line);
        return 0;
    }
    ssh_conn_fail(c, "no identification string");
    return -CZ_EPROTO;
}

/* ---- packet transmit -------------------------------------------------------------- */
static bool is_app_msg(u8 type)
{
    return type >= 50 || type == SSH_MSG_SERVICE_REQUEST || type == SSH_MSG_SERVICE_ACCEPT;
}

static ssh_buf_t *tx_lock(ssh_conn_t *c, u8 type, bool data)
{
    for (;;) {
        if (c->dead)
            return NULL;
        if (!c->tx_busy && !(data && (c->kex_active || c->tx_hold)))
            break;
        ssh_wq_wait(&c->wq, -1);
    }
    c->tx_busy = true;
    c->tx_defer = is_app_msg(type) && c->kex_active;
    c->txb.len = 0;
    c->txb.err = false;
    ssh_buf_reserve(&c->txb, 5);
    c->txb.len = 5;
    ssh_put_u8(&c->txb, type);
    return &c->txb;
}

ssh_buf_t *ssh_tx_begin(ssh_conn_t *c, u8 type)
{
    return tx_lock(c, type, false);
}

static bool rekey_due(ssh_conn_t *c)
{
    return c->kex_done_once && !c->kex_active && !c->tx_hold &&
           (c->tx.bytes > c->rekey_limit || c->rx.bytes > c->rekey_limit ||
            c->tx.packets > 0x40000000u || c->rx.packets > 0x40000000u);
}

ssh_buf_t *ssh_tx_begin_data(ssh_conn_t *c, u8 type)
{
    while (rekey_due(c) && !c->dead)
        if (ssh_tp_rekey(c) < 0)
            return NULL;
    return tx_lock(c, type, true);
}

static void tx_unlock(ssh_conn_t *c)
{
    c->tx_busy = false;
    ssh_wq_wake(&c->wq);
}

static void hmac_packet(const ssh_dir_t *d, const u8 *pkt, size_t len, u8 out[32])
{
    cz_hmac_sha256_ctx h;
    u8 seq[4];
    ssh_wbe32(seq, d->seq);
    cz_hmac_sha256_init(&h, d->mac_key, 32);
    cz_hmac_sha256_update(&h, seq, 4);
    cz_hmac_sha256_update(&h, pkt, len);
    cz_hmac_sha256_final(&h, out);
}

/* encrypt and send the packet in c->txb (payload starts at offset 5) */
static int send_packet(ssh_conn_t *c)
{
    ssh_buf_t *b = &c->txb;
    ssh_dir_t *d = &c->tx;
    bool aad = d->cipher == SSH_CIPHER_CHACHAPOLY || d->mac == SSH_MAC_HMAC_SHA256_ETM;
    size_t bs = d->block;
    size_t pad = bs - ((b->len - (aad ? 4 : 0)) % bs);
    if (pad < 4)
        pad += bs;
    if (!ssh_buf_reserve(b, pad + d->taglen))
        return -CZ_ENOMEM;
    cz_random_bytes(b->p + b->len, pad);
    b->len += pad;
    size_t total = b->len;
    ssh_wbe32(b->p, (u32)(total - 4));
    b->p[4] = (u8)pad;
    switch (d->cipher) {
    case SSH_CIPHER_CHACHAPOLY:
        cz_chachapoly_encrypt(&d->cp, d->seq, b->p, b->p, total);
        break;
    case SSH_CIPHER_AES128_CTR:
    case SSH_CIPHER_AES256_CTR:
        if (d->mac == SSH_MAC_HMAC_SHA256_ETM) {
            cz_aes_ctr(&d->aes, d->ctr, b->p + 4, b->p + 4, total - 4);
            hmac_packet(d, b->p, total, b->p + total);
        } else {
            hmac_packet(d, b->p, total, b->p + total);
            cz_aes_ctr(&d->aes, d->ctr, b->p, b->p, total);
        }
        break;
    default:
        break;
    }
    total += d->taglen;
    int r = c->io->write(c->io, b->p, total);
    if (r < 0)
        return io_fail(c, r);
    d->seq++;
    d->bytes += total;
    d->packets++;
    if (c->strict && c->in_first_kex && d->seq == 0) {
        ssh_conn_fail(c, "sequence number wrapped during strict KEX");
        return -CZ_EPROTO;
    }
    return 0;
}

int ssh_tx_end(ssh_conn_t *c)
{
    int r;
    if (c->txb.err)
        r = -CZ_ENOMEM;
    else if (c->dead)
        r = -CZ_ECLOSED;
    else if (c->tx_defer) {
        /* queue the payload until NEWKEYS has been sent */
        size_t n = c->txb.len - 5;
        ssh_put_u32(&c->deferred, (u32)n);
        ssh_put(&c->deferred, c->txb.p + 5, n);
        r = c->deferred.err ? -CZ_ENOMEM : 0;
        if (r < 0)
            ssh_conn_fail(c, "out of memory");
    } else
        r = send_packet(c);
    c->tx_defer = false;
    tx_unlock(c);
    return r;
}

int ssh_send_disconnect(ssh_conn_t *c, u32 reason, const char *msg)
{
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_DISCONNECT);
    if (!b)
        return -CZ_ECLOSED;
    ssh_put_u32(b, reason);
    ssh_put_cstr(b, msg);
    ssh_put_cstr(b, "");
    int r = ssh_tx_end(c);
    c->closing = true;
    ssh_conn_fail(c, "disconnected: %s", msg);
    return r;
}

int ssh_send_unimplemented(ssh_conn_t *c, u32 seq)
{
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_UNIMPLEMENTED);
    if (!b)
        return -CZ_ECLOSED;
    ssh_put_u32(b, seq);
    return ssh_tx_end(c);
}

/* ---- packet receive ------------------------------------------------------------------ */
static bool rxb_reserve(ssh_conn_t *c, size_t n)
{
    if (n <= c->rxb_cap)
        return true;
    size_t cap = c->rxb_cap ? c->rxb_cap : 2048;
    while (cap < n)
        cap *= 2;
    u8 *p = malloc(cap);
    if (!p)
        return false;
    if (c->rxb) {
        memcpy(p, c->rxb, c->rxb_cap);
        cz_secure_zero(c->rxb, c->rxb_cap);
        free(c->rxb);
    }
    c->rxb = p;
    c->rxb_cap = cap;
    return true;
}

/* Returns the message number, -CZ_ETIMEDOUT if nothing arrived, <0 error. */
static int recv_packet(ssh_conn_t *c, int timeout_ms)
{
    ssh_dir_t *d = &c->rx;
    if (c->dead)
        return -CZ_ECLOSED;
    bool aes_plain_len = (d->cipher == SSH_CIPHER_AES128_CTR || d->cipher == SSH_CIPHER_AES256_CTR) &&
                         d->mac != SSH_MAC_HMAC_SHA256_ETM;
    bool aad = d->cipher == SSH_CIPHER_CHACHAPOLY || d->mac == SSH_MAC_HMAC_SHA256_ETM;
    size_t first = aes_plain_len ? 16 : 4;
    if (!rxb_reserve(c, 2048)) {
        ssh_conn_fail(c, "out of memory");
        return -CZ_ENOMEM;
    }
    int r = read_full(c, c->rxb, first, timeout_ms);
    if (r == 0)
        return -CZ_ETIMEDOUT;
    if (r < 0)
        return io_fail(c, r);
    u32 plen;
    if (d->cipher == SSH_CIPHER_CHACHAPOLY)
        cz_chachapoly_get_length(&d->cp, d->seq, c->rxb, &plen);
    else {
        if (aes_plain_len)
            cz_aes_ctr(&d->aes, d->ctr, c->rxb, c->rxb, 16);
        plen = ssh_be32(c->rxb);
    }
    if (plen < 5 || plen > SSH_MAX_PACKET || ((aad ? plen : plen + 4) % d->block) != 0) {
        ssh_conn_fail(c, "bad packet length %u", plen);
        return -CZ_EPROTO;
    }
    size_t total = 4 + plen + d->taglen;
    if (!rxb_reserve(c, total)) {
        ssh_conn_fail(c, "out of memory");
        return -CZ_ENOMEM;
    }
    r = read_full(c, c->rxb + first, total - first, SSH_IO_TIMEOUT_MS);
    if (r == 0)
        r = -CZ_ETIMEDOUT;
    if (r < 0)
        return io_fail(c, r);
    u8 mac[32];
    switch (d->cipher) {
    case SSH_CIPHER_CHACHAPOLY:
        if (cz_chachapoly_decrypt(&d->cp, d->seq, c->rxb, c->rxb, 4 + plen) != 0) {
            ssh_conn_fail(c, "message authentication failed");
            return -CZ_EPROTO;
        }
        break;
    case SSH_CIPHER_AES128_CTR:
    case SSH_CIPHER_AES256_CTR:
        if (d->mac == SSH_MAC_HMAC_SHA256_ETM) {
            hmac_packet(d, c->rxb, 4 + plen, mac);
            if (!cz_ct_memeq(mac, c->rxb + 4 + plen, 32)) {
                ssh_conn_fail(c, "message authentication failed");
                return -CZ_EPROTO;
            }
            cz_aes_ctr(&d->aes, d->ctr, c->rxb + 4, c->rxb + 4, plen);
        } else {
            cz_aes_ctr(&d->aes, d->ctr, c->rxb + 16, c->rxb + 16, 4 + plen - 16);
            hmac_packet(d, c->rxb, 4 + plen, mac);
            if (!cz_ct_memeq(mac, c->rxb + 4 + plen, 32)) {
                ssh_conn_fail(c, "message authentication failed");
                return -CZ_EPROTO;
            }
        }
        break;
    default:
        break;
    }
    u8 padlen = c->rxb[4];
    if (padlen < 4 || (u32)padlen + 2 > plen) {
        ssh_conn_fail(c, "bad padding");
        return -CZ_EPROTO;
    }
    c->in = c->rxb + 5;
    c->in_len = plen - padlen - 1;
    c->in_seq = d->seq;
    d->seq++;
    d->bytes += total;
    d->packets++;
    if (c->strict && c->in_first_kex && d->seq == 0) {
        ssh_conn_fail(c, "sequence number wrapped during strict KEX");
        return -CZ_EPROTO;
    }
    c->last_rx_ms = ssh_os_now_ms();
    return c->in[0];
}

static void log_disconnect(ssh_conn_t *c)
{
    ssh_rd_t r;
    ssh_rd_init(&r, c->in + 1, c->in_len - 1);
    u32 reason = ssh_get_u32(&r);
    char msg[100];
    ssh_get_cstr(&r, msg, sizeof(msg));
    c->closing = true;
    ssh_conn_fail(c, "peer disconnected (%u): %s", reason, r.err ? "" : msg);
}

/* ---- key exchange ---------------------------------------------------------------------- */
typedef struct {
    char kex[48], hostkey[24];
    char enc[2][40], mac[2][40];    /* [0] = client->server, [1] = server->client */
} kex_algs_t;

/* Sends our KEXINIT unless it is already out.  The check is done while
 * holding the transmit lock, so concurrent callers (a data writer starting a
 * re-key and the reader answering the peer's KEXINIT) send it only once and
 * both return after it has been written. */
static int send_kexinit(ssh_conn_t *c)
{
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_KEXINIT);
    if (!b)
        return -CZ_ECLOSED;
    if (c->kex_active) {
        tx_unlock(c);
        return 0;
    }
    ssh_buf_t *k = &c->kex_local;
    k->len = 0;
    k->err = false;
    ssh_put_u8(k, SSH_MSG_KEXINIT);
    u8 cookie[16];
    cz_random_bytes(cookie, sizeof(cookie));
    ssh_put(k, cookie, 16);
    char kex[160];
    if (!c->kex_done_once)
        snprintf(kex, sizeof(kex), "%s,%s", KEX_ALGS,
                 c->role == SSH_ROLE_CLIENT ? "ext-info-c,kex-strict-c-v00@openssh.com"
                                            : "kex-strict-s-v00@openssh.com");
    else
        snprintf(kex, sizeof(kex), "%s", KEX_ALGS);
    ssh_put_cstr(k, kex);
    ssh_put_cstr(k, HOSTKEY_ALGS);
    ssh_put_cstr(k, CIPHERS);
    ssh_put_cstr(k, CIPHERS);
    ssh_put_cstr(k, MACS);
    ssh_put_cstr(k, MACS);
    ssh_put_cstr(k, "none");
    ssh_put_cstr(k, "none");
    ssh_put_cstr(k, "");
    ssh_put_cstr(k, "");
    ssh_put_bool(k, false);
    ssh_put_u32(k, 0);
    if (k->err) {
        tx_unlock(c);
        ssh_conn_fail(c, "out of memory");
        return -CZ_ENOMEM;
    }
    b->len--;                       /* tx_begin wrote the type byte already */
    ssh_put(b, k->p, k->len);
    c->kex_active = true;
    return ssh_tx_end(c);
}

int ssh_tp_rekey(ssh_conn_t *c)
{
    if (c->kex_active || c->dead)
        return c->dead ? -CZ_ECLOSED : 0;
    SSH_LOGD("%s: initiating key re-exchange", c->peer);
    return send_kexinit(c);
}

void ssh_conn_shutdown(ssh_conn_t *c)
{
    if (!c->dead) {
        c->closing = true;
        ssh_conn_fail(c, "closed");
    }
    while (c->tx_busy)                /* let an in-flight write finish */
        ssh_wq_wait(&c->wq, 1000);
    if (c->io) {
        c->io->close(c->io);
        c->io = NULL;
    }
    ssh_wq_wake(&c->wq);
}

static bool cipher_from_name(const char *n, int *cipher, size_t *klen, size_t *ivlen)
{
    if (!strcmp(n, "chacha20-poly1305@openssh.com")) {
        *cipher = SSH_CIPHER_CHACHAPOLY; *klen = 64; *ivlen = 0;
    } else if (!strcmp(n, "aes128-ctr")) {
        *cipher = SSH_CIPHER_AES128_CTR; *klen = 16; *ivlen = 16;
    } else if (!strcmp(n, "aes256-ctr")) {
        *cipher = SSH_CIPHER_AES256_CTR; *klen = 32; *ivlen = 16;
    } else
        return false;
    return true;
}

static int negotiate(ssh_conn_t *c, const u8 *peer, size_t plen, kex_algs_t *a, bool *guess_follows,
                     bool *guess_ok)
{
    ssh_rd_t pr, lr;
    ssh_rd_init(&pr, peer + 17, plen - 17);
    ssh_rd_init(&lr, c->kex_local.p + 17, c->kex_local.len - 17);
    const u8 *pl[10], *ll[10];
    size_t pn[10], ln[10];
    for (int i = 0; i < 10; i++) {
        pl[i] = ssh_get_str(&pr, &pn[i]);
        ll[i] = ssh_get_str(&lr, &ln[i]);
    }
    *guess_follows = ssh_get_bool(&pr);
    ssh_get_u32(&pr);
    if (pr.err || plen < 17)
        return -CZ_EPROTO;
    bool client = c->role == SSH_ROLE_CLIENT;
#define CL(i) (client ? ll[i] : pl[i]), (client ? ln[i] : pn[i])
#define SL(i) (client ? pl[i] : ll[i]), (client ? pn[i] : ln[i])
    if (!ssh_namelist_pick(CL(0), SL(0), a->kex, sizeof(a->kex)) ||
        strncmp(a->kex, "curve25519-sha256", 17) != 0) {
        ssh_conn_fail(c, "no matching key exchange method");
        return -CZ_EPROTO;
    }
    if (!ssh_namelist_pick(CL(1), SL(1), a->hostkey, sizeof(a->hostkey))) {
        ssh_conn_fail(c, "no matching host key type (need ssh-ed25519)");
        return -CZ_EPROTO;
    }
    for (int dir = 0; dir < 2; dir++) {
        int cipher;
        size_t kl, il;
        if (!ssh_namelist_pick(CL(2 + dir), SL(2 + dir), a->enc[dir], sizeof(a->enc[dir])) ||
            !cipher_from_name(a->enc[dir], &cipher, &kl, &il)) {
            ssh_conn_fail(c, "no matching cipher");
            return -CZ_EPROTO;
        }
        a->mac[dir][0] = 0;
        if (cipher != SSH_CIPHER_CHACHAPOLY &&
            !ssh_namelist_pick(CL(4 + dir), SL(4 + dir), a->mac[dir], sizeof(a->mac[dir]))) {
            ssh_conn_fail(c, "no matching MAC");
            return -CZ_EPROTO;
        }
        char comp[16];
        if (!ssh_namelist_pick(CL(6 + dir), SL(6 + dir), comp, sizeof(comp)) || strcmp(comp, "none")) {
            ssh_conn_fail(c, "no matching compression");
            return -CZ_EPROTO;
        }
    }
    /* first_kex_packet_follows: the guess is right if both first entries match */
    char first[48];
    size_t i = 0;
    while (i < pn[0] && pl[0][i] != ',' && i < sizeof(first) - 1) {
        first[i] = (char)pl[0][i];
        i++;
    }
    first[i] = 0;
    *guess_ok = !strcmp(first, a->kex) && pn[1] >= strlen(a->hostkey) &&
                !memcmp(pl[1], a->hostkey, strlen(a->hostkey));
    if (!c->kex_done_once) {
        const char *strict = client ? "kex-strict-s-v00@openssh.com" : "kex-strict-c-v00@openssh.com";
        c->strict = ssh_namelist_has(pl[0], pn[0], strict);
        if (!client)
            c->peer_ext_info = ssh_namelist_has(pl[0], pn[0], "ext-info-c");
    }
#undef CL
#undef SL
    return 0;
}

/* Read the next key exchange packet of the given type. */
static int kex_recv(ssh_conn_t *c, u8 want)
{
    for (;;) {
        int t = recv_packet(c, SSH_IO_TIMEOUT_MS);
        if (t == -CZ_ETIMEDOUT) {
            ssh_conn_fail(c, "timeout during key exchange");
            return t;
        }
        if (t < 0)
            return t;
        if (c->skip_guess) {
            c->skip_guess = false;
            continue;
        }
        if (t == want)
            return t;
        if (t == SSH_MSG_DISCONNECT) {
            log_disconnect(c);
            return -CZ_ECLOSED;
        }
        if (!(c->strict && c->in_first_kex) &&
            (t == SSH_MSG_IGNORE || t == SSH_MSG_DEBUG || t == SSH_MSG_UNIMPLEMENTED))
            continue;
        ssh_conn_fail(c, "unexpected message %d during key exchange (wanted %d)%s", t, want,
                      c->strict ? " [strict]" : "");
        return -CZ_EPROTO;
    }
}

static void hash_str(cz_sha256_ctx *h, const void *d, size_t n)
{
    u8 l[4];
    ssh_wbe32(l, (u32)n);
    cz_sha256_update(h, l, 4);
    cz_sha256_update(h, d, n);
}

static void derive(const u8 *kmp, size_t kmplen, const u8 H[32], char letter, const u8 sid[32],
                   u8 *out, size_t need)
{
    u8 k[96];
    cz_sha256_ctx s;
    cz_sha256_init(&s);
    cz_sha256_update(&s, kmp, kmplen);
    cz_sha256_update(&s, H, 32);
    cz_sha256_update(&s, &letter, 1);
    cz_sha256_update(&s, sid, 32);
    cz_sha256_final(&s, k);
    size_t have = 32;
    while (have < need) {
        cz_sha256_init(&s);
        cz_sha256_update(&s, kmp, kmplen);
        cz_sha256_update(&s, H, 32);
        cz_sha256_update(&s, k, have);
        cz_sha256_final(&s, k + have);
        have += 32;
    }
    memcpy(out, k, need);
    cz_secure_zero(k, sizeof(k));
    cz_secure_zero(&s, sizeof(s));
}

static void dir_setup(ssh_dir_t *d, const char *enc, const char *mac, const u8 *kmp, size_t kmplen,
                      const u8 H[32], const u8 sid[32], char liv, char lkey, char lmac)
{
    int cipher = SSH_CIPHER_CHACHAPOLY;
    size_t kl = 64, il = 0;
    cipher_from_name(enc, &cipher, &kl, &il);
    u8 key[64], iv[16], mk[32];
    derive(kmp, kmplen, H, lkey, sid, key, kl);
    d->cipher = cipher;
    d->mac = SSH_MAC_NONE;
    d->bytes = 0;
    d->packets = 0;
    if (cipher == SSH_CIPHER_CHACHAPOLY) {
        cz_chachapoly_init(&d->cp, key);
        d->block = 8;
        d->taglen = 16;
    } else {
        derive(kmp, kmplen, H, liv, sid, iv, 16);
        cz_aes_init(&d->aes, key, kl);
        memcpy(d->ctr, iv, 16);
        derive(kmp, kmplen, H, lmac, sid, mk, 32);
        memcpy(d->mac_key, mk, 32);
        d->mac = !strcmp(mac, "hmac-sha2-256-etm@openssh.com") ? SSH_MAC_HMAC_SHA256_ETM
                                                               : SSH_MAC_HMAC_SHA256;
        d->block = 16;
        d->taglen = 32;
    }
    cz_secure_zero(key, sizeof(key));
    cz_secure_zero(iv, sizeof(iv));
    cz_secure_zero(mk, sizeof(mk));
}

static int send_ext_info(ssh_conn_t *c)
{
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_EXT_INFO);
    if (!b)
        return -CZ_ECLOSED;
    ssh_put_u32(b, 1);
    ssh_put_cstr(b, "server-sig-algs");
    ssh_put_cstr(b, "ssh-ed25519");
    return ssh_tx_end(c);
}

/* Send packets queued while our KEXINIT was outstanding. */
static int flush_deferred(ssh_conn_t *c)
{
    size_t off = 0;
    int r = 0;
    while (off + 4 <= c->deferred.len && r == 0) {
        u32 n = ssh_be32(c->deferred.p + off);
        off += 4;
        if (n < 1 || off + n > c->deferred.len)
            break;
        ssh_buf_t *b = ssh_tx_begin(c, c->deferred.p[off]);
        if (!b)
            return -CZ_ECLOSED;
        ssh_put(b, c->deferred.p + off + 1, n - 1);
        r = ssh_tx_end(c);
        off += n;
    }
    /* tx_begin may have deferred again only if a new kex started; keep the rest */
    if (off >= c->deferred.len)
        c->deferred.len = 0;
    else {
        memmove(c->deferred.p, c->deferred.p + off, c->deferred.len - off);
        c->deferred.len -= off;
    }
    return r;
}

/* Run a key exchange. The peer's KEXINIT is the current packet (c->in). */
static int kex_run(ssh_conn_t *c)
{
    int ret = -CZ_EPROTO;
    bool client = c->role == SSH_ROLE_CLIENT;
    size_t plen = c->in_len;
    u8 *peer = malloc(plen);
    if (!peer) {
        ssh_conn_fail(c, "out of memory");
        return -CZ_ENOMEM;
    }
    memcpy(peer, c->in, plen);
    u32 peer_seq = c->in_seq;
    int sr = send_kexinit(c);       /* no-op if ours is already out */
    if (sr < 0) {
        free(peer);
        return sr;
    }
    kex_algs_t a;
    bool follows, guess_ok;
    if (negotiate(c, peer, plen, &a, &follows, &guess_ok) < 0) {
        if (!c->dead)
            ssh_conn_fail(c, "malformed KEXINIT");
        goto out;
    }
    if (!c->kex_done_once && c->strict && peer_seq != 0) {
        ssh_conn_fail(c, "strict KEX violation: KEXINIT was not the first packet");
        goto out;
    }
    c->skip_guess = follows && !guess_ok;
    SSH_LOGD("%s: kex %s hostkey %s c2s %s %s s2c %s %s%s", c->peer, a.kex, a.hostkey,
             a.enc[0], a.mac[0], a.enc[1], a.mac[1], c->strict ? " strict" : "");

    u8 eph[32], qc[32], qs[32], k[32], H[32];
    u8 *myq = client ? qc : qs, *peerq = client ? qs : qc;
    cz_random_bytes(eph, 32);
    cz_x25519_public(myq, eph);
    u8 hostblob[SSH_ED25519_BLOB_LEN];
    u8 hostpub[32];
    const u8 *sigp = NULL;
    size_t sigl = 0;
    if (client) {
        ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_KEX_ECDH_INIT);
        if (!b)
            goto out;
        ssh_put_str(b, qc, 32);
        if (ssh_tx_end(c) < 0)
            goto out;
        if (kex_recv(c, SSH_MSG_KEX_ECDH_REPLY) < 0)
            goto out;
        ssh_rd_t r;
        ssh_rd_init(&r, c->in + 1, c->in_len - 1);
        size_t kl, ql;
        const u8 *ks = ssh_get_str(&r, &kl);
        const u8 *q = ssh_get_str(&r, &ql);
        sigp = ssh_get_str(&r, &sigl);
        if (r.err || ql != 32 || ssh_key_blob_parse(ks, kl, hostpub) < 0) {
            ssh_conn_fail(c, "bad ECDH reply / unsupported host key");
            goto out;
        }
        memcpy(qs, q, 32);
    } else {
        if (kex_recv(c, SSH_MSG_KEX_ECDH_INIT) < 0)
            goto out;
        ssh_rd_t r;
        ssh_rd_init(&r, c->in + 1, c->in_len - 1);
        size_t ql;
        const u8 *q = ssh_get_str(&r, &ql);
        if (r.err || ql != 32) {
            ssh_conn_fail(c, "bad ECDH init");
            goto out;
        }
        memcpy(qc, q, 32);
        memcpy(hostpub, c->hostkey->pub, 32);
    }
    ssh_key_blob(hostpub, hostblob);
    if (cz_x25519(k, eph, peerq) != 0) {
        ssh_conn_fail(c, "invalid curve25519 public key");
        goto out;
    }
    cz_secure_zero(eph, sizeof(eph));
    /* K as mpint */
    ssh_buf_t kmp;
    ssh_buf_init(&kmp);
    ssh_put_mpint(&kmp, k, 32);
    cz_secure_zero(k, sizeof(k));
    /* exchange hash */
    cz_sha256_ctx h;
    cz_sha256_init(&h);
    const char *vc = client ? c->v_local : c->v_peer, *vs = client ? c->v_peer : c->v_local;
    hash_str(&h, vc, strlen(vc));
    hash_str(&h, vs, strlen(vs));
    if (client) {
        hash_str(&h, c->kex_local.p, c->kex_local.len);
        hash_str(&h, peer, plen);
    } else {
        hash_str(&h, peer, plen);
        hash_str(&h, c->kex_local.p, c->kex_local.len);
    }
    hash_str(&h, hostblob, sizeof(hostblob));
    hash_str(&h, qc, 32);
    hash_str(&h, qs, 32);
    cz_sha256_update(&h, kmp.p, kmp.len);
    cz_sha256_final(&h, H);
    ssh_os_yield();

    if (client) {
        ssh_rd_t r;
        ssh_rd_init(&r, sigp, sigl);
        size_t tl, sl;
        const u8 *t = ssh_get_str(&r, &tl);
        const u8 *s = ssh_get_str(&r, &sl);
        if (r.err || !ssh_str_is(t, tl, "ssh-ed25519") || sl != 64 ||
            cz_ed25519_verify(s, hostpub, H, 32) != 0) {
            ssh_conn_fail(c, "host key signature verification failed");
            ssh_buf_free(&kmp);
            goto out;
        }
        if (!c->kex_done_once) {
            if (c->verify_hostkey && c->verify_hostkey(c, hostpub) != 0) {
                if (!c->dead)
                    ssh_conn_fail(c, "host key rejected");
                ssh_buf_free(&kmp);
                goto out;
            }
            memcpy(c->peer_hostkey, hostpub, 32);
        } else if (memcmp(c->peer_hostkey, hostpub, 32) != 0) {
            ssh_conn_fail(c, "server host key changed during re-key");
            ssh_buf_free(&kmp);
            goto out;
        }
    } else {
        u8 sig[64];
        cz_ed25519_sign(sig, c->hostkey->seed, c->hostkey->pub, H, 32);
        ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_KEX_ECDH_REPLY);
        if (!b) {
            ssh_buf_free(&kmp);
            goto out;
        }
        ssh_put_str(b, hostblob, sizeof(hostblob));
        ssh_put_str(b, qs, 32);
        ssh_put_u32(b, 4 + 11 + 4 + 64);
        ssh_put_cstr(b, "ssh-ed25519");
        ssh_put_str(b, sig, 64);
        if (ssh_tx_end(c) < 0) {
            ssh_buf_free(&kmp);
            goto out;
        }
    }
    ssh_os_yield();
    if (!c->kex_done_once)
        memcpy(c->session_id, H, 32);

    /* new keys: c2s uses A/C/E, s2c uses B/D/F */
    ssh_dir_t ntx = c->tx, nrx = c->rx;
    if (client) {
        dir_setup(&ntx, a.enc[0], a.mac[0], kmp.p, kmp.len, H, c->session_id, 'A', 'C', 'E');
        dir_setup(&nrx, a.enc[1], a.mac[1], kmp.p, kmp.len, H, c->session_id, 'B', 'D', 'F');
    } else {
        dir_setup(&ntx, a.enc[1], a.mac[1], kmp.p, kmp.len, H, c->session_id, 'B', 'D', 'F');
        dir_setup(&nrx, a.enc[0], a.mac[0], kmp.p, kmp.len, H, c->session_id, 'A', 'C', 'E');
    }
    ssh_buf_free(&kmp);

    /* NEWKEYS out: switch the transmit direction */
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_NEWKEYS);
    if (!b)
        goto wipe;
    /* hold the tx lock across the key switch so nothing slips in between */
    if (c->txb.err || send_packet(c) < 0) {
        tx_unlock(c);
        goto wipe;
    }
    u32 seq = c->tx.seq;
    c->tx = ntx;
    c->tx.seq = c->strict ? 0 : seq;
    c->kex_active = false;
    c->tx_hold = true;          /* data writers wait until the queue is flushed */
    tx_unlock(c);
    if (!c->kex_done_once && !client && c->peer_ext_info && send_ext_info(c) < 0)
        goto wipe;
    if (flush_deferred(c) < 0)
        goto wipe;
    c->tx_hold = false;
    ssh_wq_wake(&c->wq);

    /* NEWKEYS in: switch the receive direction */
    if (kex_recv(c, SSH_MSG_NEWKEYS) < 0)
        goto wipe;
    seq = c->rx.seq;
    c->rx = nrx;
    c->rx.seq = c->strict ? 0 : seq;
    c->tx.bytes = 0;
    c->tx.packets = 0;
    c->kex_done_once = true;
    c->in_first_kex = false;
    ret = 0;
wipe:
    cz_secure_zero(&ntx, sizeof(ntx));
    cz_secure_zero(&nrx, sizeof(nrx));
out:
    cz_secure_zero(peer, plen);
    free(peer);
    if (ret < 0 && !c->dead)
        ssh_conn_fail(c, "key exchange failed");
    return ret;
}

/* ---- public entry points ---------------------------------------------------------- */
int ssh_tp_handshake(ssh_conn_t *c)
{
    int r = version_exchange(c);
    if (r < 0)
        return r;
    c->in_first_kex = true;
    r = send_kexinit(c);
    if (r < 0)
        return r;
    for (;;) {
        int t = recv_packet(c, SSH_IO_TIMEOUT_MS);
        if (t == -CZ_ETIMEDOUT) {
            ssh_conn_fail(c, "timeout waiting for KEXINIT");
            return t;
        }
        if (t < 0)
            return t;
        if (t == SSH_MSG_KEXINIT)
            return kex_run(c);
        if (t == SSH_MSG_DISCONNECT) {
            log_disconnect(c);
            return -CZ_ECLOSED;
        }
        if (t != SSH_MSG_IGNORE && t != SSH_MSG_DEBUG) {
            ssh_conn_fail(c, "unexpected message %d before KEXINIT", t);
            return -CZ_EPROTO;
        }
    }
}

int ssh_tp_recv(ssh_conn_t *c, int timeout_ms)
{
    for (;;) {
        if (c->dead)
            return -CZ_ECLOSED;
        if (rekey_due(c)) {
            int r = ssh_tp_rekey(c);
            if (r < 0)
                return r;
        }
        int t = recv_packet(c, timeout_ms);
        if (t < 0)
            return t;
        switch (t) {
        case SSH_MSG_DISCONNECT:
            log_disconnect(c);
            return -CZ_ECLOSED;
        case SSH_MSG_IGNORE:
        case SSH_MSG_DEBUG:
            continue;
        case SSH_MSG_UNIMPLEMENTED:
            SSH_LOGD("%s: peer did not implement one of our messages", c->peer);
            continue;
        case SSH_MSG_EXT_INFO:
            continue;           /* server-sig-algs etc.: nothing we need */
        case SSH_MSG_KEXINIT: {
            int r = kex_run(c);
            if (r < 0)
                return r;
            continue;
        }
        default:
            if (t == SSH_MSG_NEWKEYS || (t >= 30 && t <= 49) || t == 0) {
                ssh_conn_fail(c, "unexpected message %d", t);
                return -CZ_EPROTO;
            }
            return t;
        }
    }
}
