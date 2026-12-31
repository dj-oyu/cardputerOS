/* SSH connection protocol (RFC 4254) parts shared by client and server:
 * channel table, flow control (windows), EOF/CLOSE, and the cz_tty_t adapter
 * that lets a shell (server) or a terminal (client) use a channel as a tty. */
#include "ssh_int.h"
#include <string.h>
#include <stdlib.h>

static int tty_read(cz_tty_t *t, void *buf, size_t n, int timeout_ms)
{
    return ssh_chan_read(t->priv, buf, n, timeout_ms);
}

/* Lets callers tell a channel's tty from other ttys. */
int (*const g_chan_tty_read)(cz_tty_t *t, void *buf, size_t n, int timeout_ms) = tty_read;

static int tty_write(cz_tty_t *t, const void *buf, size_t n)
{
    return ssh_chan_write(t->priv, buf, n);
}

static void tty_size(cz_tty_t *t, int *cols, int *rows)
{
    ssh_chan_t *ch = t->priv;
    if (cols)
        *cols = ch->cols;
    if (rows)
        *rows = ch->rows;
}

ssh_chan_t *ssh_chan_new(ssh_conn_t *c)
{
    int slot = -1;
    for (int i = 0; i < SSH_MAX_CHANS; i++)
        if (!c->chans[i]) {
            slot = i;
            break;
        }
    if (slot < 0)
        return NULL;
    ssh_chan_t *ch = calloc(1, sizeof(*ch));
    if (!ch)
        return NULL;
    ch->ring = malloc(SSH_CHAN_WINDOW);
    if (!ch->ring) {
        free(ch);
        return NULL;
    }
    ch->c = c;
    ch->lid = (++c->chan_seq << 4) | (u32)slot;
    ch->rcap = SSH_CHAN_WINDOW;
    ch->lwin = SSH_CHAN_WINDOW;
    ch->lmaxpkt = SSH_CHAN_MAXPKT;
    ch->cols = 80;
    ch->rows = 24;
    ch->exit_status = -1;
    ch->tty.read = tty_read;
    ch->tty.write = tty_write;
    ch->tty.get_size = tty_size;
    ch->tty.priv = ch;
    c->chans[slot] = ch;
    return ch;
}

void ssh_chan_free(ssh_chan_t *ch)
{
    ssh_conn_t *c = ch->c;
    for (int i = 0; i < SSH_MAX_CHANS; i++)
        if (c->chans[i] == ch)
            c->chans[i] = NULL;
    if (ch->ring) {
        cz_secure_zero(ch->ring, ch->rcap);
        free(ch->ring);
    }
    free(ch->cmd);
    free(ch);
}

ssh_chan_t *ssh_chan_find(ssh_conn_t *c, u32 lid)
{
    u32 slot = lid & 15;
    if (slot >= SSH_MAX_CHANS)
        return NULL;
    ssh_chan_t *ch = c->chans[slot];
    return ch && ch->lid == lid ? ch : NULL;
}

void ssh_chan_reap(ssh_conn_t *c)
{
    for (int i = 0; i < SSH_MAX_CHANS; i++) {
        ssh_chan_t *ch = c->chans[i];
        if (ch && !ch->busy && !ch->pins && ((ch->close_rx && ch->close_tx) || ch->open_failed || c->dead))
            ssh_chan_free(ch);
    }
}

/* ---- sending ---------------------------------------------------------------------- */
static int send_simple(ssh_chan_t *ch, u8 type)
{
    ssh_buf_t *b = ssh_tx_begin(ch->c, type);
    if (!b)
        return -CZ_ECLOSED;
    ssh_put_u32(b, ch->rid);
    return ssh_tx_end(ch->c);
}

int ssh_chan_send_eof(ssh_chan_t *ch)
{
    if (ch->eof_tx || ch->close_tx || !ch->confirmed)
        return 0;
    ch->eof_tx = true;
    return send_simple(ch, SSH_MSG_CHANNEL_EOF);
}

int ssh_chan_send_close(ssh_chan_t *ch)
{
    if (ch->close_tx || !ch->confirmed)
        return 0;
    ch->close_tx = true;
    ssh_wq_wake(&ch->c->wq);
    return send_simple(ch, SSH_MSG_CHANNEL_CLOSE);
}

int ssh_chan_reply(ssh_chan_t *ch, bool ok)
{
    return send_simple(ch, ok ? SSH_MSG_CHANNEL_SUCCESS : SSH_MSG_CHANNEL_FAILURE);
}

int ssh_chan_send_request(ssh_chan_t *ch, const char *type, bool want_reply, const ssh_buf_t *extra)
{
    if (ch->close_tx)
        return -CZ_ECLOSED;
    ssh_buf_t *b = ssh_tx_begin(ch->c, SSH_MSG_CHANNEL_REQUEST);
    if (!b)
        return -CZ_ECLOSED;
    ssh_put_u32(b, ch->rid);
    ssh_put_cstr(b, type);
    ssh_put_bool(b, want_reply);
    if (extra)
        ssh_put(b, extra->p, extra->len);
    if (want_reply)
        ch->req_state = 1;
    return ssh_tx_end(ch->c);
}

/* Data out: respects the peer's window, optional "\n" -> "\r\n" (pty onlcr). */
static int chan_write_raw(ssh_chan_t *ch, const void *data, size_t n);

/* The shell turns "\n" into "\r\n" on every tty.  Without a pty the client
 * expects raw output (ssh host cat file > copy), so undo it there. */
int ssh_chan_write(ssh_chan_t *ch, const void *data, size_t n)
{
    if (!ch->strip_cr)
        return chan_write_raw(ch, data, n);
    const u8 *p = data;
    u8 out[512];
    size_t i = 0;
    while (i < n) {
        size_t o = 0;
        if (ch->held_cr) {
            if (p[i] != '\n')
                out[o++] = '\r';
            ch->held_cr = false;
        }
        for (; i < n && o < sizeof(out) - 1; i++) {
            if (p[i] == '\r') {
                if (i + 1 == n) {
                    ch->held_cr = true;
                    continue;
                }
                if (p[i + 1] == '\n')
                    continue;
            }
            out[o++] = p[i];
        }
        if (o) {
            int r = chan_write_raw(ch, out, o);
            if (r < 0)
                return r;
        }
    }
    return (int)n;
}

void ssh_chan_flush(ssh_chan_t *ch)
{
    if (ch->held_cr) {
        ch->held_cr = false;
        chan_write_raw(ch, "\r", 1);
    }
}

static int chan_write_raw(ssh_chan_t *ch, const void *data, size_t n)
{
    ssh_conn_t *c = ch->c;
    const u8 *p = data;
    size_t off = 0;
    while (off < n) {
        while (!c->dead && !ch->close_rx && !ch->close_tx && !ch->eof_tx && ch->rwin == 0)
            ssh_wq_wait(&c->wq, -1);
        if (c->dead || ch->close_rx || ch->close_tx || ch->eof_tx)
            return -CZ_ECLOSED;
        ssh_buf_t *b = ssh_tx_begin_data(c, SSH_MSG_CHANNEL_DATA);
        if (!b)
            return -CZ_ECLOSED;
        size_t max = CZ_MIN((size_t)ch->rwin, (size_t)ch->rmaxpkt);
        max = CZ_MIN(max, (size_t)SSH_TX_CHUNK);
        if (max == 0 || ch->close_rx || ch->close_tx) {   /* changed while we waited */
            b->len = 0;
            b->err = true;
            ssh_tx_end(c);
            continue;
        }
        ssh_put_u32(b, ch->rid);
        size_t used;
        if (ch->onlcr) {
            size_t lenpos = b->len;
            ssh_put_u32(b, 0);
            if (!ssh_buf_reserve(b, max)) {
                ssh_tx_end(c);
                return -CZ_ENOMEM;
            }
            u8 *o = b->p + b->len;
            size_t k = 0;
            used = 0;
            while (off + used < n && k < max) {
                u8 ch8 = p[off + used];
                if (ch8 == '\n' && !ch->last_cr) {
                    if (k + 2 > max)
                        break;
                    o[k++] = '\r';
                }
                o[k++] = ch8;
                ch->last_cr = ch8 == '\r';
                used++;
            }
            if (used == 0) {            /* max == 1 and next byte needs 2 */
                o[k++] = '\r';
                ch->last_cr = true;
            }
            b->len += k;
            ssh_wbe32(b->p + lenpos, (u32)k);
            ch->rwin -= (u32)k;
        } else {
            used = CZ_MIN(n - off, max);
            ssh_put_str(b, p + off, used);
            ch->rwin -= (u32)used;
        }
        int r = ssh_tx_end(c);
        if (r < 0)
            return r;
        off += used;
    }
    return (int)n;
}

/* Give consumed receive space back to the peer once half the window is used. */
static void maybe_adjust(ssh_chan_t *ch)
{
    ssh_conn_t *c = ch->c;
    if (ch->consumed < ch->rcap / 2 || ch->eof_rx || ch->close_rx || ch->close_tx || c->dead)
        return;
    u32 add = ch->consumed;
    ch->consumed = 0;
    ch->lwin += add;
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_CHANNEL_WINDOW_ADJUST);
    if (b) {
        ssh_put_u32(b, ch->rid);
        ssh_put_u32(b, add);
        ssh_tx_end(c);
    }
}

int ssh_chan_read(ssh_chan_t *ch, void *buf, size_t n, int timeout_ms)
{
    ssh_conn_t *c = ch->c;
    u64 deadline = ssh_os_now_ms() + (u64)(timeout_ms < 0 ? 0 : timeout_ms);
    while (ch->rlen == 0) {
        if (ch->close_rx || c->dead || (ch->eof_rx && ch->eof_is_close))
            return -CZ_ECLOSED;
        int left = -1;
        if (timeout_ms >= 0) {
            u64 now = ssh_os_now_ms();
            if (now >= deadline)
                return 0;
            left = (int)(deadline - now);
        }
        ssh_wq_wait(&c->wq, left);
    }
    size_t k = CZ_MIN(n, (size_t)ch->rlen);
    size_t first = CZ_MIN(k, (size_t)(ch->rcap - ch->rhead));
    memcpy(buf, ch->ring + ch->rhead, first);
    if (k > first)
        memcpy((u8 *)buf + first, ch->ring, k - first);
    ch->rhead = (ch->rhead + (u32)k) % ch->rcap;
    ch->rlen -= (u32)k;
    ch->consumed += (u32)k;
    maybe_adjust(ch);
    return (int)k;
}

/* ---- receiving ---------------------------------------------------------------------- */
static void ring_put(ssh_chan_t *ch, const u8 *d, size_t n)
{
    u32 tail = (ch->rhead + ch->rlen) % ch->rcap;
    size_t first = CZ_MIN(n, (size_t)(ch->rcap - tail));
    memcpy(ch->ring + tail, d, first);
    if (n > first)
        memcpy(ch->ring, d + first, n - first);
    ch->rlen += (u32)n;
}

static int global_request(ssh_conn_t *c, ssh_rd_t *r)
{
    size_t nl;
    const u8 *name = ssh_get_str(r, &nl);
    bool want = ssh_get_bool(r);
    if (r->err)
        return -CZ_EPROTO;
    (void)name;
    if (want) {
        ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_REQUEST_FAILURE);
        if (b)
            ssh_tx_end(c);
    }
    return 1;
}

static int chan_message(ssh_conn_t *c, int type, ssh_chan_t **pin)
{
    ssh_rd_t r;
    ssh_rd_init(&r, c->in + 1, c->in_len - 1);
    switch (type) {
    case SSH_MSG_GLOBAL_REQUEST:
        return global_request(c, &r);
    case SSH_MSG_REQUEST_SUCCESS:
    case SSH_MSG_REQUEST_FAILURE:
        return 1;
    case SSH_MSG_CHANNEL_OPEN: {
        size_t tl;
        const u8 *t = ssh_get_str(&r, &tl);
        u32 sender = ssh_get_u32(&r), win = ssh_get_u32(&r), maxpkt = ssh_get_u32(&r);
        if (r.err)
            return -CZ_EPROTO;
        if (c->chan_open && c->chan_open(c, t, tl, sender, win, maxpkt) == 1)
            return 1;
        ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_CHANNEL_OPEN_FAILURE);
        if (b) {
            ssh_put_u32(b, sender);
            ssh_put_u32(b, 1);          /* administratively prohibited */
            ssh_put_cstr(b, "channel type not supported");
            ssh_put_cstr(b, "");
            ssh_tx_end(c);
        }
        return 1;
    }
    case SSH_MSG_CHANNEL_OPEN_CONFIRMATION ... SSH_MSG_CHANNEL_FAILURE:
        break;
    default:
        return 0;
    }
    u32 lid = ssh_get_u32(&r);
    ssh_chan_t *ch = ssh_chan_find(c, lid);
    if (r.err)
        return -CZ_EPROTO;
    if (!ch) {
        SSH_LOGD("message %d for unknown channel %u", type, lid);
        return 1;
    }
    *pin = ch;
    ch->pins++;                     /* a send below may block, and the session thread reaps when it ends */
    switch (type) {
    case SSH_MSG_CHANNEL_OPEN_CONFIRMATION:
        ch->rid = ssh_get_u32(&r);
        ch->rwin = ssh_get_u32(&r);
        ch->rmaxpkt = ssh_get_u32(&r);
        if (r.err)
            return -CZ_EPROTO;
        if (ch->rmaxpkt < 64)
            ch->rmaxpkt = 64;
        ch->confirmed = true;
        break;
    case SSH_MSG_CHANNEL_OPEN_FAILURE: {
        u32 reason = ssh_get_u32(&r);
        char msg[80];
        ssh_get_cstr(&r, msg, sizeof(msg));
        ssh_set_error("channel open failed (%u): %s", reason, r.err ? "" : msg);
        ch->open_failed = true;
        break;
    }
    case SSH_MSG_CHANNEL_WINDOW_ADJUST: {
        u32 add = ssh_get_u32(&r);
        if (r.err)
            return -CZ_EPROTO;
        ch->rwin = (u64)ch->rwin + add > 0xffffffffu ? 0xffffffffu : ch->rwin + add;
        break;
    }
    case SSH_MSG_CHANNEL_DATA:
    case SSH_MSG_CHANNEL_EXTENDED_DATA: {
        u32 code = type == SSH_MSG_CHANNEL_EXTENDED_DATA ? ssh_get_u32(&r) : 0;
        size_t n;
        const u8 *d = ssh_get_str(&r, &n);
        if (r.err)
            return -CZ_EPROTO;
        if (n > ch->lwin) {
            ssh_conn_fail(c, "peer exceeded the channel window");
            return -CZ_EPROTO;
        }
        ch->lwin -= (u32)n;
        if (ch->eof_rx || ch->close_rx || (type == SSH_MSG_CHANNEL_EXTENDED_DATA && (code != 1 || !ch->raw_stderr))) {
            if (type == SSH_MSG_CHANNEL_EXTENDED_DATA && code == 1) {
                size_t have = strlen(ch->errtext), k = CZ_MIN(n, sizeof(ch->errtext) - 1 - have);
                memcpy(ch->errtext + have, d, k);
                ch->errtext[have + k] = 0;
            }
            ch->consumed += (u32)n;     /* discarded: give the window back */
            maybe_adjust(ch);
            break;
        }
        ring_put(ch, d, n);
        cz_tty_signal_input(&ch->tty);
        break;
    }
    case SSH_MSG_CHANNEL_EOF:
        cz_tty_signal_input(&ch->tty);
        ch->eof_rx = true;
        break;
    case SSH_MSG_CHANNEL_CLOSE:
        cz_tty_signal_input(&ch->tty);
        ch->close_rx = true;
        ch->eof_rx = true;
        if (!ch->close_tx && ch->confirmed)
            ssh_chan_send_close(ch);
        break;
    case SSH_MSG_CHANNEL_REQUEST: {
        size_t tl;
        const u8 *t = ssh_get_str(&r, &tl);
        bool want = ssh_get_bool(&r);
        if (r.err)
            return -CZ_EPROTO;
        int h = c->chan_request ? c->chan_request(c, ch, t, tl, want, &r) : 0;
        if (h < 0)
            return h;
        if (h == 0 && want)
            ssh_chan_reply(ch, false);
        break;
    }
    case SSH_MSG_CHANNEL_SUCCESS:
        ch->req_state = 2;
        break;
    case SSH_MSG_CHANNEL_FAILURE:
        ch->req_state = 3;
        break;
    }
    ssh_wq_wake(&c->wq);
    return 1;
}

int ssh_chan_dispatch(ssh_conn_t *c, int type)
{
    ssh_chan_t *pin = NULL;
    int r = chan_message(c, type, &pin);
    if (pin) {
        pin->pins--;
        ssh_chan_reap(c);
    }
    return r;
}
