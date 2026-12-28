/* SSH client: known_hosts (trust on first use), publickey (ed25519) /
 * password / keyboard-interactive authentication, one session channel with
 * an optional pty, exposed as a cz_tty_t.  After connecting, a reader thread
 * ("ssh-rx") processes incoming packets; the tty may be used from any thread.*/
#include "ssh_int.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

struct cz_ssh_client {
    ssh_conn_t *c;
    ssh_chan_t *ch;
    char  host[128];
    u16   port;
    const cz_ssh_client_opts_t *opts;     /* valid during connect only */
    bool  err_set;
};

u64 ssh_client_rekey_limit;

static void cl_error(cz_ssh_client_t *cl, const char *msg)
{
    ssh_set_error("%s", msg);
    cl->err_set = true;
}

/* ---- host key ------------------------------------------------------------------------- */
static int verify_hostkey(ssh_conn_t *c, const u8 pub[32])
{
    cz_ssh_client_t *cl = c->user;
    const cz_ssh_client_opts_t *o = cl->opts;
    char fp[64], path[160], msg[512];
    ssh_fingerprint(pub, fp);
    ssh_path(path, sizeof(path), "known_hosts");
    int r = ssh_known_hosts_check(path, cl->host, cl->port, pub);
    if (r == 0)
        return 0;
    if (r == -CZ_EAUTH) {
        snprintf(msg, sizeof(msg), "HOST KEY CHANGED for %s (now %s); remove the old line from %s",
                 cl->host, fp, path);
        cl_error(cl, msg);
        ssh_conn_fail(c, "host key mismatch");
        return -1;
    }
    if (o->confirm_hostkey) {
        if (!o->confirm_hostkey(o->ctx, fp)) {
            cl_error(cl, "host key not accepted");
            ssh_conn_fail(c, "host key not accepted");
            return -1;
        }
    } else {
        SSH_LOGI("new host %s, key %s (trusted on first use)", cl->host, fp);
    }
    if (ssh_known_hosts_add(path, cl->host, cl->port, pub) < 0)
        SSH_LOGW("could not write %s", path);
    return 0;
}

/* ---- incoming channel requests ------------------------------------------------------------ */
static int chan_request(ssh_conn_t *c, ssh_chan_t *ch, const u8 *t, size_t tl, bool want, ssh_rd_t *r)
{
    if (ssh_str_is(t, tl, "exit-status")) {
        u32 st = ssh_get_u32(r);
        if (!r->err)
            ch->exit_status = (int)(st & 0xff);
        return 1;
    }
    if (ssh_str_is(t, tl, "exit-signal")) {
        char sig[32];
        ssh_get_cstr(r, sig, sizeof(sig));
        ch->exit_status = 255;
        SSH_LOGD("remote process killed by SIG%s", r->err ? "?" : sig);
        return 1;
    }
    if (ssh_str_is(t, tl, "eow@openssh.com"))
        return 1;
    return 0;
}

/* Receive and handle one message before the reader thread runs. */
static int pump(ssh_conn_t *c, int timeout_ms)
{
    int t = ssh_tp_recv(c, timeout_ms);
    if (t < 0)
        return t;
    int r = ssh_chan_dispatch(c, t);
    if (r < 0)
        return r;
    if (r == 0 && t != SSH_MSG_USERAUTH_BANNER && t != SSH_MSG_USERAUTH_SUCCESS)
        ssh_send_unimplemented(c, c->in_seq);
    return t;
}

/* ---- authentication ------------------------------------------------------------------------ */
/* Next userauth reply: SUCCESS, FAILURE (methods updated), 60, 61 or <0. */
static int auth_reply(ssh_conn_t *c, char *methods, size_t mlen)
{
    for (;;) {
        int t = ssh_tp_recv(c, SSH_IO_TIMEOUT_MS * 2);
        if (t == -CZ_ETIMEDOUT)
            ssh_conn_fail(c, "timeout during authentication");
        if (t < 0)
            return t;
        if (t == SSH_MSG_USERAUTH_BANNER)
            continue;
        if (t == SSH_MSG_USERAUTH_FAILURE) {
            ssh_rd_t r;
            ssh_rd_init(&r, c->in + 1, c->in_len - 1);
            size_t n;
            const u8 *m = ssh_get_str(&r, &n);
            if (r.err)
                return -CZ_EPROTO;
            n = CZ_MIN(n, mlen - 1);
            memcpy(methods, m, n);
            methods[n] = 0;
            return t;
        }
        if (t == SSH_MSG_USERAUTH_SUCCESS || t == 60 || t == 61)
            return t;
        if (t == SSH_MSG_GLOBAL_REQUEST) {
            ssh_chan_dispatch(c, t);
            continue;
        }
        ssh_send_unimplemented(c, c->in_seq);
    }
}

static ssh_buf_t *auth_begin(ssh_conn_t *c, const char *user, const char *method)
{
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_USERAUTH_REQUEST);
    if (b) {
        ssh_put_cstr(b, user);
        ssh_put_cstr(b, "ssh-connection");
        ssh_put_cstr(b, method);
    }
    return b;
}

static bool get_password(const cz_ssh_client_opts_t *o, bool *used_opt, char *buf, size_t len)
{
    if (o->password && !*used_opt) {
        *used_opt = true;
        snprintf(buf, len, "%s", o->password);
        return true;
    }
    *used_opt = true;
    if (o->ask_password) {
        buf[0] = 0;
        if (o->ask_password(o->ctx, buf, len) >= 0) {
            buf[len - 1] = 0;
            return true;
        }
    }
    return false;
}

static int try_publickey(ssh_conn_t *c, const char *user, const ssh_key_t *k, char *methods, size_t ml)
{
    u8 blob[SSH_ED25519_BLOB_LEN];
    ssh_key_blob(k->pub, blob);
    ssh_buf_t d;
    ssh_buf_init(&d);
    ssh_put_str(&d, c->session_id, 32);
    ssh_put_u8(&d, SSH_MSG_USERAUTH_REQUEST);
    ssh_put_cstr(&d, user);
    ssh_put_cstr(&d, "ssh-connection");
    ssh_put_cstr(&d, "publickey");
    ssh_put_bool(&d, true);
    ssh_put_cstr(&d, "ssh-ed25519");
    ssh_put_str(&d, blob, sizeof(blob));
    u8 sig[64];
    cz_ed25519_sign(sig, k->seed, k->pub, d.p, d.len);
    bool err = d.err;
    ssh_buf_free(&d);
    if (err)
        return -CZ_ENOMEM;
    ssh_buf_t *b = auth_begin(c, user, "publickey");
    if (!b)
        return -CZ_ECLOSED;
    ssh_put_bool(b, true);
    ssh_put_cstr(b, "ssh-ed25519");
    ssh_put_str(b, blob, sizeof(blob));
    ssh_put_u32(b, 4 + 11 + 4 + 64);
    ssh_put_cstr(b, "ssh-ed25519");
    ssh_put_str(b, sig, 64);
    int r = ssh_tx_end(c);
    if (r < 0)
        return r;
    return auth_reply(c, methods, ml);
}

static int client_auth(cz_ssh_client_t *cl, const cz_ssh_client_opts_t *o)
{
    ssh_conn_t *c = cl->c;
    const char *user = o->user && *o->user ? o->user : "root";
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_SERVICE_REQUEST);
    if (!b)
        return -CZ_ECLOSED;
    ssh_put_cstr(b, "ssh-userauth");
    if (ssh_tx_end(c) < 0)
        return -CZ_ECLOSED;
    int t = ssh_tp_recv(c, SSH_IO_TIMEOUT_MS);
    if (t != SSH_MSG_SERVICE_ACCEPT) {
        if (t >= 0)
            ssh_conn_fail(c, "service request refused");
        return t < 0 ? t : -CZ_EPROTO;
    }
    char methods[200] = "";
    b = auth_begin(c, user, "none");
    if (!b || ssh_tx_end(c) < 0)
        return -CZ_ECLOSED;
    t = auth_reply(c, methods, sizeof(methods));
    if (t == SSH_MSG_USERAUTH_SUCCESS)
        return 0;
    if (t < 0)
        return t;

    ssh_key_t key;
    char kpath[160];
    const char *kp = o->key_path ? o->key_path : ssh_path(kpath, sizeof(kpath), "id_ed25519");
    int kr = ssh_key_load(kp, &key);
    bool have_key = kr == 0;
    if (kr < 0 && kr != -CZ_ENOENT)
        SSH_LOGW("cannot use key %s (%s)", kp, kr == -CZ_ENOSYS ? "passphrase protected" : "invalid");
    bool tried_pk = false, used_opt_pw = false;
    int pw_tries = 0, kbi_tries = 0;
    char pw[128];
    for (;;) {
        const u8 *ml = (const u8 *)methods;
        size_t mn = strlen(methods);
        if (have_key && !tried_pk && ssh_namelist_has(ml, mn, "publickey")) {
            tried_pk = true;
            t = try_publickey(c, user, &key, methods, sizeof(methods));
        } else if (pw_tries < 3 && ssh_namelist_has(ml, mn, "password")) {
            if (!get_password(o, &used_opt_pw, pw, sizeof(pw)))
                break;
            pw_tries++;
            b = auth_begin(c, user, "password");
            if (!b)
                return -CZ_ECLOSED;
            ssh_put_bool(b, false);
            ssh_put_cstr(b, pw);
            cz_secure_zero(pw, sizeof(pw));
            if (ssh_tx_end(c) < 0)
                return -CZ_ECLOSED;
            t = auth_reply(c, methods, sizeof(methods));
            if (t == SSH_MSG_USERAUTH_PASSWD_CHANGEREQ) {
                cl_error(cl, "password expired; change it with another client");
                cz_secure_zero(&key, sizeof(key));
                return -CZ_EAUTH;
            }
        } else if (kbi_tries < 3 && ssh_namelist_has(ml, mn, "keyboard-interactive")) {
            kbi_tries++;
            b = auth_begin(c, user, "keyboard-interactive");
            if (!b)
                return -CZ_ECLOSED;
            ssh_put_cstr(b, "");
            ssh_put_cstr(b, "");
            if (ssh_tx_end(c) < 0)
                return -CZ_ECLOSED;
            for (;;) {
                t = auth_reply(c, methods, sizeof(methods));
                if (t != SSH_MSG_USERAUTH_INFO_REQUEST)
                    break;
                ssh_rd_t r;
                ssh_rd_init(&r, c->in + 1, c->in_len - 1);
                size_t n;
                ssh_get_str(&r, &n);        /* name */
                ssh_get_str(&r, &n);        /* instruction */
                ssh_get_str(&r, &n);        /* language */
                u32 np = ssh_get_u32(&r);
                if (r.err || np > 16)
                    return -CZ_EPROTO;
                ssh_buf_t *rb = ssh_tx_begin(c, SSH_MSG_USERAUTH_INFO_RESPONSE);
                if (!rb)
                    return -CZ_ECLOSED;
                ssh_put_u32(rb, np);
                for (u32 i = 0; i < np; i++) {
                    if (!get_password(o, &used_opt_pw, pw, sizeof(pw)))
                        pw[0] = 0;
                    ssh_put_cstr(rb, pw);
                    cz_secure_zero(pw, sizeof(pw));
                }
                if (ssh_tx_end(c) < 0)
                    return -CZ_ECLOSED;
            }
        } else
            break;
        if (t == SSH_MSG_USERAUTH_SUCCESS) {
            cz_secure_zero(&key, sizeof(key));
            return 0;
        }
        if (t < 0) {
            cz_secure_zero(&key, sizeof(key));
            return t;
        }
    }
    cz_secure_zero(&key, sizeof(key));
    char msg[240];
    snprintf(msg, sizeof(msg), "permission denied (%s)", methods);
    cl_error(cl, msg);
    return -CZ_EAUTH;
}

/* ---- session ----------------------------------------------------------------------------------- */
static int wait_reply(ssh_conn_t *c, ssh_chan_t *ch)
{
    while (ch->req_state == 1) {
        int t = pump(c, SSH_IO_TIMEOUT_MS);
        if (t == -CZ_ETIMEDOUT)
            ssh_conn_fail(c, "timeout waiting for the server");
        if (t < 0)
            return t;
    }
    return ch->req_state == 2 ? 0 : -1;
}

static int open_session(cz_ssh_client_t *cl, const cz_ssh_client_opts_t *o)
{
    ssh_conn_t *c = cl->c;
    ssh_chan_t *ch = ssh_chan_new(c);
    if (!ch)
        return -CZ_ENOMEM;
    ch->busy = true;
    ch->raw_stderr = !o->split_stderr;
    ch->eof_is_close = true;
    cl->ch = ch;
    ssh_buf_t *b = ssh_tx_begin(c, SSH_MSG_CHANNEL_OPEN);
    if (!b)
        return -CZ_ECLOSED;
    ssh_put_cstr(b, "session");
    ssh_put_u32(b, ch->lid);
    ssh_put_u32(b, ch->lwin);
    ssh_put_u32(b, ch->lmaxpkt);
    if (ssh_tx_end(c) < 0)
        return -CZ_ECLOSED;
    while (!ch->confirmed && !ch->open_failed) {
        int t = pump(c, SSH_IO_TIMEOUT_MS);
        if (t == -CZ_ETIMEDOUT)
            ssh_conn_fail(c, "timeout opening the session");
        if (t < 0)
            return t;
    }
    if (ch->open_failed) {
        cl->err_set = true;         /* message set by the channel layer */
        return -CZ_EPROTO;
    }
    ssh_buf_t e;
    ssh_buf_init(&e);
    if (!o->command) {
        ch->cols = o->cols > 0 ? o->cols : 80;
        ch->rows = o->rows > 0 ? o->rows : 24;
        static const u8 modes[] = { 3, 0, 0, 0, 0x7f, 0 };   /* VERASE = DEL, TTY_OP_END */
        ssh_put_cstr(&e, o->term ? o->term : "xterm-256color");
        ssh_put_u32(&e, (u32)ch->cols);
        ssh_put_u32(&e, (u32)ch->rows);
        ssh_put_u32(&e, 0);
        ssh_put_u32(&e, 0);
        ssh_put_str(&e, modes, sizeof(modes));
        if (ssh_chan_send_request(ch, "pty-req", true, &e) < 0 || wait_reply(c, ch) < 0) {
            if (c->dead) {
                ssh_buf_free(&e);
                return -CZ_ECLOSED;
            }
            SSH_LOGW("server refused the pty");
        }
        e.len = 0;
    } else {
        const char *eq = o->env ? strchr(o->env, '=') : NULL;
        if (eq) {
            ssh_put_str(&e, o->env, (size_t)(eq - o->env));
            ssh_put_cstr(&e, eq + 1);
            ssh_chan_send_request(ch, "env", false, &e);
            e.len = 0;
        }
        ssh_put_cstr(&e, o->command);
    }
    int r = ssh_chan_send_request(ch, o->command ? "exec" : "shell", true, &e);
    ssh_buf_free(&e);
    if (r < 0)
        return r;
    r = wait_reply(c, ch);
    if (r < 0 && !c->dead)
        cl_error(cl, o->command ? "server refused to run the command" : "server refused the shell");
    return r < 0 ? -CZ_EPROTO : 0;
}

static void reader_main(void *arg)
{
    ssh_conn_t *c = arg;
    for (;;) {
        int t = ssh_tp_recv(c, 30000);
        if (t == -CZ_ETIMEDOUT) {
            if (c->closing)
                break;
            continue;
        }
        if (t < 0)
            break;
        int r = ssh_chan_dispatch(c, t);
        if (r < 0) {
            if (!c->dead)
                ssh_send_disconnect(c, SSH_DISC_PROTOCOL_ERROR, "protocol error");
            break;
        }
        if (r == 0 && t != SSH_MSG_USERAUTH_BANNER && t != SSH_MSG_USERAUTH_SUCCESS)
            ssh_send_unimplemented(c, c->in_seq);
    }
    if (!c->closing && c->err[0])
        ssh_set_error("%s", c->err);        /* why the session dropped */
    ssh_conn_shutdown(c);
    ssh_conn_unref(c);
}

int ssh_client_start(ssh_io_t *io, const cz_ssh_client_opts_t *o, cz_ssh_client_t **out)
{
    *out = NULL;
    ssh_set_error("%s", "");
    cz_ssh_client_t *cl = calloc(1, sizeof(*cl));
    ssh_conn_t *c = cl ? ssh_conn_new(SSH_ROLE_CLIENT, io) : NULL;
    if (!c) {
        free(cl);
        io->close(io);
        ssh_set_error("out of memory");
        return -CZ_ENOMEM;
    }
    cl->c = c;
    snprintf(cl->host, sizeof(cl->host), "%s", o->host ? o->host : "");
    cl->port = o->port ? o->port : 22;
    cl->opts = o;
    c->user = cl;
    c->verify_hostkey = verify_hostkey;
    c->chan_request = chan_request;
    if (ssh_client_rekey_limit)
        c->rekey_limit = ssh_client_rekey_limit;
    int r = ssh_tp_handshake(c);
    if (r == 0)
        r = client_auth(cl, o);
    if (r == 0)
        r = open_session(cl, o);
    if (r == 0) {
        ssh_conn_ref(c);
        if (ssh_os_thread("ssh-rx", reader_main, c, 24 * 1024) < 0) {
            ssh_conn_unref(c);
            cl_error(cl, "cannot start the reader thread");
            r = -CZ_ENOMEM;
        }
    }
    cl->opts = NULL;
    if (r < 0) {
        if (!cl->err_set)
            ssh_set_error("%s", c->err[0] ? c->err : "connection failed");
        if (!c->dead)
            ssh_send_disconnect(c, SSH_DISC_BY_APPLICATION, "bye");
        ssh_conn_shutdown(c);
        ssh_conn_unref(c);
        free(cl);
        return r;
    }
    SSH_LOGI("connected to %s:%u", cl->host, cl->port);
    *out = cl;
    return 0;
}

/* ---- public API (include/cz/ssh.h) ----------------------------------------------------- */
int cz_ssh_connect(const cz_ssh_client_opts_t *opts, cz_ssh_client_t **out)
{
    *out = NULL;
    if (!opts || !opts->host || !*opts->host) {
        ssh_set_error("no host");
        return -CZ_EINVAL;
    }
    /* "[2001:db8::1]" or "[2001:db8::1]:2222": the port in the name wins */
    cz_ssh_client_opts_t o = *opts;
    char bare[128];
    const char *end = o.host[0] == '[' ? strchr(o.host, ']') : NULL;
    if (end) {
        if (end[1] == ':')
            o.port = (u16)atoi(end + 2);
        snprintf(bare, sizeof(bare), "%.*s", (int)(end - o.host - 1), o.host + 1);
        o.host = bare;
    }
    opts = &o;                         /* ssh_client_start copies it */
    ssh_io_t *io;
    u16 port = opts->port ? opts->port : 22;
    int r = ssh_os_tcp_connect(opts->host, port, 15000, &io);
    if (r < 0) {
        ssh_set_error("cannot connect to %s port %u (%s)", opts->host, port,
                      r == -CZ_ETIMEDOUT ? "timeout" : r == -CZ_ECONNREFUSED ? "connection refused" :
                      r == -CZ_EHOSTUNREACH ? "host unreachable" : r == -CZ_ENOENT ? "unknown host" : "error");
        return r;
    }
    return ssh_client_start(io, opts, out);
}

cz_tty_t *cz_ssh_client_tty(cz_ssh_client_t *c)
{
    return c && c->ch ? &c->ch->tty : NULL;
}

int cz_ssh_client_resize(cz_ssh_client_t *cl, int cols, int rows)
{
    if (!cl || !cl->ch || cols <= 0 || rows <= 0)
        return -CZ_EINVAL;
    if (cl->ch->cols == cols && cl->ch->rows == rows)
        return 0;
    cl->ch->cols = cols;
    cl->ch->rows = rows;
    ssh_buf_t e;
    ssh_buf_init(&e);
    ssh_put_u32(&e, (u32)cols);
    ssh_put_u32(&e, (u32)rows);
    ssh_put_u32(&e, 0);
    ssh_put_u32(&e, 0);
    int r = ssh_chan_send_request(cl->ch, "window-change", false, &e);
    ssh_buf_free(&e);
    return r;
}

int cz_ssh_client_send_eof(cz_ssh_client_t *cl)
{
    return cl && cl->ch ? ssh_chan_send_eof(cl->ch) : -CZ_EINVAL;
}

int cz_ssh_client_exit_status(cz_ssh_client_t *cl)
{
    return cl && cl->ch ? cl->ch->exit_status : -1;
}

int cz_ssh_client_write_some(cz_ssh_client_t *cl, const void *data, size_t n, int timeout_ms)
{
    if (!cl || !cl->ch)
        return -CZ_EINVAL;
    ssh_chan_t *ch = cl->ch;
    if (!cz_ssh_client_closed(cl) && !ch->rwin)
        ssh_wq_wait(&cl->c->wq, timeout_ms);
    if (cz_ssh_client_closed(cl))
        return -CZ_ECLOSED;
    n = CZ_MIN(n, (size_t)ch->rwin);
    return n ? ssh_chan_write(ch, data, n) : 0;
}

const char *cz_ssh_client_stderr(cz_ssh_client_t *cl)
{
    return cl && cl->ch ? cl->ch->errtext : "";
}

int cz_ssh_client_wait(cz_ssh_client_t *cl, int timeout_ms)
{
    if (!cl || !cl->ch)
        return -CZ_EINVAL;
    u64 deadline = ssh_os_now_ms() + (u64)(timeout_ms < 0 ? 0 : timeout_ms);
    while (!cl->c->dead && !cl->ch->close_rx) {
        int left = -1;
        if (timeout_ms >= 0) {
            u64 now = ssh_os_now_ms();
            if (now >= deadline)
                return -CZ_ETIMEDOUT;
            left = (int)(deadline - now);
        }
        ssh_wq_wait(&cl->c->wq, left);
    }
    return cl->ch->exit_status;
}

bool cz_ssh_client_closed(cz_ssh_client_t *cl)
{
    return !cl || !cl->ch || cl->c->dead || cl->ch->close_rx;
}

void cz_ssh_client_close(cz_ssh_client_t *cl)
{
    if (!cl)
        return;
    ssh_conn_t *c = cl->c;
    c->closing = true;
    if (!c->dead) {
        if (cl->ch && !cl->ch->close_tx)
            ssh_chan_send_close(cl->ch);
        ssh_send_disconnect(c, SSH_DISC_BY_APPLICATION, "disconnected by user");
    }
    if (cl->ch)
        cl->ch->busy = false;
    ssh_chan_reap(c);
    ssh_conn_unref(c);          /* the reader thread holds the other reference */
    free(cl);
}
