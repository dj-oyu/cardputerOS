/* SSH server: user authentication (RFC 4252: password, publickey ssh-ed25519)
 * and session channels (RFC 4254: pty-req, env, shell, exec, subsystem "sftp",
 * window-change, exit-status).  One thread per connection (ssh_server_conn) plus one thread
 * per running shell/exec session.                                           */
#include "ssh_int.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

typedef struct srv {
    struct srv *next;
    const ssh_server_cfg_t *cfg;
    ssh_conn_t *c;
    char peer[48];
    char user[64];
} srv_t;

static srv_t *g_conns;
static int    g_count;
static u64    g_fail_window_ms;
static int    g_fail_count;

int ssh_server_count(void) { return g_count; }

void ssh_server_stop_all(void)
{
    ssh_conn_t *list[16];
    int n = 0;
    for (srv_t *s = g_conns; s && n < 16; s = s->next) {
        ssh_conn_ref(s->c);
        list[n++] = s->c;
    }
    for (int i = 0; i < n; i++) {
        if (!list[i]->dead)
            ssh_send_disconnect(list[i], SSH_DISC_BY_APPLICATION, "server shutting down");
        ssh_conn_unref(list[i]);
    }
}

/* ---- sessions ------------------------------------------------------------------------ */
static void session_main(void *arg)
{
    ssh_chan_t *ch = arg;
    ssh_conn_t *c = ch->c;
    const ssh_server_cfg_t *cfg = ((srv_t *)c->user)->cfg;
    int st;
    if (ch->sftp)
        st = ssh_sftp_serve(&ch->tty, cfg->sftp_root, cfg->sftp_home);
    else if (ch->cmd)
        st = cfg->exec ? cfg->exec(&ch->tty, ch->cmd, cfg->ctx) : 127;
    else
        st = cfg->shell ? cfg->shell(&ch->tty, cfg->ctx) : 1;
    if (!c->dead && !ch->close_tx) {
        ssh_chan_flush(ch);
        ssh_buf_t e;
        ssh_buf_init(&e);
        ssh_put_u32(&e, (u32)st);
        ssh_chan_send_request(ch, "exit-status", false, &e);
        ssh_buf_free(&e);
        ssh_chan_send_eof(ch);
        ssh_chan_send_close(ch);
    }
    ch->busy = false;
    ssh_wq_wake(&c->wq);
    ssh_chan_reap(c);
    ssh_conn_unref(c);
}

static int start_session(ssh_conn_t *c, ssh_chan_t *ch, bool want)
{
    srv_t *s = c->user;
    if (want)
        ssh_chan_reply(ch, true);
    ch->busy = true;
    ssh_conn_ref(c);
    SSH_LOGI("%s: %s session for %s%s%s", s->peer, ch->sftp ? "sftp" : ch->cmd ? "exec" : "shell", s->user,
             ch->cmd ? ": " : "", ch->cmd ? ch->cmd : "");
    if (ssh_os_thread("sshd-session", session_main, ch, s->cfg->session_stack) < 0) {
        ch->busy = false;
        ssh_conn_unref(c);
        ssh_buf_t e;
        ssh_buf_init(&e);
        ssh_put_u32(&e, 255);
        ssh_chan_send_request(ch, "exit-status", false, &e);
        ssh_buf_free(&e);
        ssh_chan_send_eof(ch);
        ssh_chan_send_close(ch);
    }
    return 1;
}

static int chan_open(ssh_conn_t *c, const u8 *type, size_t tl, u32 sender, u32 win, u32 maxpkt)
{
    if (!ssh_str_is(type, tl, "session"))
        return 0;
    ssh_chan_t *ch = ssh_chan_new(c);
    if (!ch) {
        ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_CHANNEL_OPEN_FAILURE);
        if (b) {
            ssh_put_u32(b, sender);
            ssh_put_u32(b, 4);              /* resource shortage */
            ssh_put_cstr(b, "too many channels");
            ssh_put_cstr(b, "");
            ssh_tx_end(c);
        }
        return 1;
    }
    ch->rid = sender;
    ch->rwin = win;
    ch->rmaxpkt = maxpkt < 64 ? 64 : maxpkt;
    ch->confirmed = true;
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_CHANNEL_OPEN_CONFIRMATION);
    if (b) {
        ssh_put_u32(b, ch->rid);
        ssh_put_u32(b, ch->lid);
        ssh_put_u32(b, ch->lwin);
        ssh_put_u32(b, ch->lmaxpkt);
        ssh_tx_end(c);
    }
    return 1;
}

static int chan_request(ssh_conn_t *c, ssh_chan_t *ch, const u8 *t, size_t tl, bool want, ssh_rd_t *r)
{
    if (ssh_str_is(t, tl, "pty-req")) {
        size_t n;
        const u8 *term = ssh_get_str(r, &n);
        u32 cols = ssh_get_u32(r), rows = ssh_get_u32(r);
        ssh_get_u32(r);
        ssh_get_u32(r);
        ssh_get_str(r, &n);         /* terminal modes: ignored */
        if (r->err || ch->busy)
            return 0;
        size_t tn = CZ_MIN(n, sizeof(ch->term) - 1);
        memcpy(ch->term, term, tn);
        ch->term[tn] = 0;
        ch->pty = ch->onlcr = true;
        ch->cols = cols ? (int)CZ_MIN(cols, 1000u) : 80;
        ch->rows = rows ? (int)CZ_MIN(rows, 1000u) : 24;
        if (want)
            ssh_chan_reply(ch, true);
        return 1;
    }
    if (ssh_str_is(t, tl, "window-change")) {
        u32 cols = ssh_get_u32(r), rows = ssh_get_u32(r);
        if (r->err)
            return 0;
        if (cols)
            ch->cols = (int)CZ_MIN(cols, 1000u);
        if (rows)
            ch->rows = (int)CZ_MIN(rows, 1000u);
        if (want)
            ssh_chan_reply(ch, true);
        return 1;
    }
    if (ssh_str_is(t, tl, "env")) {     /* accepted and ignored */
        if (want)
            ssh_chan_reply(ch, true);
        return 1;
    }
    if (ssh_str_is(t, tl, "shell") || ssh_str_is(t, tl, "exec")) {
        if (ch->busy || ch->cmd)
            return 0;
        if (t[0] == 'e') {
            size_t n;
            const u8 *cmd = ssh_get_str(r, &n);
            if (r->err || n > 4096)
                return 0;
            ch->cmd = malloc(n + 1);
            if (!ch->cmd)
                return 0;
            memcpy(ch->cmd, cmd, n);
            ch->cmd[n] = 0;
        }
        ch->strip_cr = !ch->pty && ((srv_t *)c->user)->cfg->strip_cr;
        return start_session(c, ch, want);
    }
    if (ssh_str_is(t, tl, "subsystem")) {
        size_t n;
        const u8 *name = ssh_get_str(r, &n);
        const ssh_server_cfg_t *cfg = ((srv_t *)c->user)->cfg;
        if (r->err || ch->busy || ch->cmd || ch->sftp || !ssh_str_is(name, n, "sftp") || !cfg->sftp_home)
            return 0;
        ch->sftp = true;
        ch->strip_cr = false;
        ch->eof_is_close = true;        /* the client's EOF ends the session */
        return start_session(c, ch, want);
    }
    return 0;   /* other subsystems, x11-req, signal, break, agent forwarding ...: FAILURE */
}

/* ---- authentication --------------------------------------------------------------------- */
static bool password_ok(const u8 *pw, size_t n, const char *expect)
{
    u8 a[32], b[32];
    cz_sha256(pw, n, a);
    cz_sha256(expect, strlen(expect), b);
    return cz_ct_memeq(a, b, 32) == 1;
}

static void auth_delay(int fails)
{
    u64 now = ssh_os_now_ms();
    if (now - g_fail_window_ms > 60000) {
        g_fail_window_ms = now;
        g_fail_count = 0;
    }
    g_fail_count++;
    u32 ms = 500u * (u32)CZ_MIN(fails, 6);
    if (g_fail_count > 10)                 /* many failures system wide: slow down more */
        ms += 3000;
    ssh_os_sleep_ms(ms);
}

static int send_failure(ssh_conn_t *c, const char *methods)
{
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_USERAUTH_FAILURE);
    if (!b)
        return -CZ_ECLOSED;
    ssh_put_cstr(b, methods);
    ssh_put_bool(b, false);
    return ssh_tx_end(c);
}

static int do_auth(srv_t *s)
{
    ssh_conn_t *c = s->c;
    const ssh_server_cfg_t *cfg = s->cfg;
    bool pw_on = cfg->password && *cfg->password;
    bool pk_on = cfg->authorized_keys != NULL;
    char methods[40];
    snprintf(methods, sizeof(methods), "%s%s%s", pk_on ? "publickey" : "", pk_on && pw_on ? "," : "",
             pw_on ? "password" : "");
    u64 deadline = ssh_os_now_ms() + 1000ull * (u64)(cfg->login_grace_s > 0 ? cfg->login_grace_s : 60);
    int max_tries = cfg->max_auth_tries > 0 ? cfg->max_auth_tries : 6;
    int fails = 0;
    for (;;) {
        u64 now = ssh_os_now_ms();
        if (now >= deadline) {
            ssh_send_disconnect(c, SSH_DISC_BY_APPLICATION, "login grace time exceeded");
            return -CZ_ETIMEDOUT;
        }
        int t = ssh_tp_recv(c, (int)(deadline - now));
        if (t == -CZ_ETIMEDOUT)
            continue;
        if (t < 0)
            return t;
        ssh_rd_t r;
        ssh_rd_init(&r, c->in + 1, c->in_len - 1);
        if (t == SSH_MSG_SERVICE_REQUEST) {
            char svc[32];
            if (!ssh_get_cstr(&r, svc, sizeof(svc)) || strcmp(svc, "ssh-userauth")) {
                ssh_send_disconnect(c, SSH_DISC_SERVICE_NOT_AVAILABLE, "service not available");
                return -CZ_EPROTO;
            }
            ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_SERVICE_ACCEPT);
            if (!b)
                return -CZ_ECLOSED;
            ssh_put_cstr(b, svc);
            ssh_tx_end(c);
            continue;
        }
        if (t != SSH_MSG_USERAUTH_REQUEST) {
            if (t != SSH_MSG_GLOBAL_REQUEST)
                ssh_send_unimplemented(c, c->in_seq);
            continue;
        }
        char user[64], svc[32], method[40];
        ssh_get_cstr(&r, user, sizeof(user));
        ssh_get_cstr(&r, svc, sizeof(svc));
        ssh_get_cstr(&r, method, sizeof(method));
        if (r.err) {
            ssh_send_disconnect(c, SSH_DISC_PROTOCOL_ERROR, "bad userauth request");
            return -CZ_EPROTO;
        }
        if (strcmp(svc, "ssh-connection")) {
            ssh_send_disconnect(c, SSH_DISC_SERVICE_NOT_AVAILABLE, "service not available");
            return -CZ_EPROTO;
        }
        bool user_ok = !cfg->user || !*cfg->user || !strcmp(user, cfg->user);
        int res = 0;            /* 0 failure, 1 success, 2 answered (PK_OK) */
        bool counted = false;
        if (pw_on && !strcmp(method, "password")) {
            bool change = ssh_get_bool(&r);
            size_t pl;
            const u8 *pw = ssh_get_str(&r, &pl);
            if (!r.err && !change)
                res = password_ok(pw, pl, cfg->password) && user_ok;
            counted = !res;
        } else if (pk_on && !strcmp(method, "publickey")) {
            bool has_sig = ssh_get_bool(&r);
            size_t al, bl;
            const u8 *alg = ssh_get_str(&r, &al);
            const u8 *blob = ssh_get_str(&r, &bl);
            u8 pub[32];
            bool known = !r.err && ssh_str_is(alg, al, "ssh-ed25519") &&
                         ssh_key_blob_parse(blob, bl, pub) == 0 && user_ok &&
                         ssh_authorized_key(cfg->authorized_keys, pub);
            if (!has_sig) {
                if (known) {
                    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_USERAUTH_PK_OK);
                    if (!b)
                        return -CZ_ECLOSED;
                    ssh_put_str(b, alg, al);
                    ssh_put_str(b, blob, bl);
                    ssh_tx_end(c);
                    res = 2;
                }
            } else {
                size_t sl;
                const u8 *sig = ssh_get_str(&r, &sl);
                ssh_rd_t sr;
                ssh_rd_init(&sr, sig, sl);
                size_t tl, s64;
                const u8 *st = ssh_get_str(&sr, &tl);
                const u8 *sv = ssh_get_str(&sr, &s64);
                if (known && !r.err && !sr.err && ssh_str_is(st, tl, "ssh-ed25519") && s64 == 64) {
                    ssh_buf_t d;
                    ssh_buf_init(&d);
                    ssh_put_str(&d, c->session_id, 32);
                    ssh_put_u8(&d, SSH_MSG_USERAUTH_REQUEST);
                    ssh_put_cstr(&d, user);
                    ssh_put_cstr(&d, svc);
                    ssh_put_cstr(&d, "publickey");
                    ssh_put_bool(&d, true);
                    ssh_put_str(&d, alg, al);
                    ssh_put_str(&d, blob, bl);
                    res = !d.err && cz_ed25519_verify(sv, pub, d.p, d.len) == 0;
                    ssh_buf_free(&d);
                }
                counted = !res;
            }
        }
        if (res == 2)
            continue;
        if (res == 1) {
            ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_USERAUTH_SUCCESS);
            if (!b)
                return -CZ_ECLOSED;
            ssh_tx_end(c);
            snprintf(s->user, sizeof(s->user), "%s", user);
            SSH_LOGI("%s: accepted %s for %s", s->peer, method, user);
            return 0;
        }
        if (counted) {
            fails++;
            SSH_LOGW("%s: failed %s for %s (%d/%d)", s->peer, method, user, fails, max_tries);
            auth_delay(fails);
            if (fails >= max_tries) {
                ssh_send_disconnect(c, SSH_DISC_NO_MORE_AUTH_METHODS, "too many authentication failures");
                return -CZ_EAUTH;
            }
        }
        if (send_failure(c, methods) < 0)
            return -CZ_ECLOSED;
    }
}

/* ---- connection service ------------------------------------------------------------------- */
static int serve(srv_t *s)
{
    ssh_conn_t *c = s->c;
    const ssh_server_cfg_t *cfg = s->cfg;
    u64 last_activity = ssh_os_now_ms();
    u32 last_tx = c->tx.packets;
    for (;;) {
        int t = ssh_tp_recv(c, 15000);
        u64 now = ssh_os_now_ms();
        if (c->tx.packets != last_tx) {
            last_tx = c->tx.packets;
            last_activity = now;
        }
        if (t == -CZ_ETIMEDOUT) {
            if (cfg->idle_timeout_s > 0 && now - last_activity > 1000ull * (u64)cfg->idle_timeout_s) {
                SSH_LOGI("%s: idle timeout", s->peer);
                ssh_send_disconnect(c, SSH_DISC_BY_APPLICATION, "idle timeout");
                return 0;
            }
            continue;
        }
        if (t < 0)
            return t;
        last_activity = now;
        int r = ssh_chan_dispatch(c, t);
        if (r < 0) {
            if (!c->dead)
                ssh_send_disconnect(c, SSH_DISC_PROTOCOL_ERROR, "protocol error");
            return r;
        }
        if (r == 0 && t != SSH_MSG_USERAUTH_REQUEST)     /* late auth requests are ignored */
            ssh_send_unimplemented(c, c->in_seq);
    }
}

int ssh_server_conn(ssh_io_t *io, const ssh_server_cfg_t *cfg)
{
    srv_t *s = calloc(1, sizeof(*s));
    ssh_conn_t *c = s ? ssh_conn_new(SSH_ROLE_SERVER, io) : NULL;
    if (!c) {
        free(s);
        io->close(io);
        return -CZ_ENOMEM;
    }
    s->cfg = cfg;
    s->c = c;
    snprintf(s->peer, sizeof(s->peer), "%s", c->peer);
    c->hostkey = cfg->hostkey;
    c->user = s;
    c->chan_open = chan_open;
    c->chan_request = chan_request;
    if (cfg->rekey_limit)
        c->rekey_limit = cfg->rekey_limit;
    s->next = g_conns;
    g_conns = s;
    g_count++;
    SSH_LOGI("%s: connection", s->peer);

    int r = ssh_tp_handshake(c);
    if (r == 0)
        r = do_auth(s);
    if (r == 0)
        r = serve(s);

    ssh_conn_shutdown(c);
    /* wait for the session threads (their tty reads/writes now fail) */
    for (;;) {
        bool busy = false;
        for (int i = 0; i < SSH_MAX_CHANS; i++)
            if (c->chans[i] && c->chans[i]->busy)
                busy = true;
        if (!busy)
            break;
        ssh_wq_wait(&c->wq, 1000);
    }
    ssh_chan_reap(c);
    for (srv_t **pp = &g_conns; *pp; pp = &(*pp)->next)
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    g_count--;
    SSH_LOGI("%s: closed (%s)", s->peer, c->err[0] ? c->err : "ok");
    ssh_conn_unref(c);
    free(s);
    return r < 0 ? r : 0;
}
