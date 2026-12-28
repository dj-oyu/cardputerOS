/* SSH client app: saved hosts, new-connection form, host key confirmation,
 * then a full-screen VT100 terminal bridged to the SSH session.
 *
 * Saved hosts: settings ssh.client.N.host / .port / .user (N = 0..15).
 * Passwords are never stored: an empty password means "try the key
 * (/sd/system/ssh/id_ed25519), then ask".
 * Other settings: ssh.client.fullscreen (default 1: 53x21, hides the status
 * bar), ssh.client.last_user, term.cursor_blink, term.reflow (default 1: a
 * larger desktop window has more columns and rows; the host is told).      */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/ssh.h>
#include <cz/term_vt.h>
#include <cz/services.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "sshapp"

/* Degrade gracefully in partial builds where net/ssh is not linked. */
#pragma weak cz_ssh_connect
#define MAX_HOSTS 16

typedef struct {
    char host[96];
    int  port;
    char user[48];
} host_t;

/* ---- saved hosts --------------------------------------------------------------- */
static const char *hkey(char *buf, size_t len, int i, const char *field)
{
    snprintf(buf, len, "ssh.client.%d.%s", i, field);
    return buf;
}

static int load_hosts(host_t *h)
{
    char k[48];
    int n = 0;
    for (int i = 0; i < MAX_HOSTS; i++) {
        const char *v = cz_setting_get(hkey(k, sizeof k, i, "host"), "");
        if (!v || !*v)
            continue;
        snprintf(h[n].host, sizeof h[n].host, "%s", v);
        h[n].port = cz_setting_get_int(hkey(k, sizeof k, i, "port"), 22);
        snprintf(h[n].user, sizeof h[n].user, "%s", cz_setting_get(hkey(k, sizeof k, i, "user"), "root"));
        if (h[n].port <= 0 || h[n].port > 65535)
            h[n].port = 22;
        n++;
    }
    return n;
}

static void save_hosts(const host_t *h, int n)
{
    char k[48];
    for (int i = 0; i < MAX_HOSTS; i++) {
        if (i < n) {
            cz_setting_set(hkey(k, sizeof k, i, "host"), h[i].host);
            cz_setting_set_int(hkey(k, sizeof k, i, "port"), h[i].port);
            cz_setting_set(hkey(k, sizeof k, i, "user"), h[i].user);
        } else {
            const char *v = cz_setting_get(hkey(k, sizeof k, i, "host"), "");
            if (v && *v) {
                cz_setting_set(hkey(k, sizeof k, i, "host"), "");
                cz_setting_set(hkey(k, sizeof k, i, "user"), "");
            }
        }
    }
    cz_settings_save();
}

static bool same_host(const host_t *a, const host_t *b)
{
    return !strcmp(a->host, b->host) && a->port == b->port && !strcmp(a->user, b->user);
}

static void host_label(const host_t *h, char *buf, size_t len)
{
    if (h->port == 22)
        snprintf(buf, len, "%s@%s", h->user, h->host);
    else
        snprintf(buf, len, "%s@%s:%d", h->user, h->host, h->port);
}

/* ---- connection form ----------------------------------------------------------- */
/* Accepts "host", "user@host", "host:port", "user@host:port" in the host field. */
static void parse_target(host_t *h)
{
    char tmp[sizeof h->host];
    snprintf(tmp, sizeof tmp, "%s", h->host);
    char *p = tmp;
    char *at = strrchr(p, '@');
    if (at) {
        *at = 0;
        if (*p)
            snprintf(h->user, sizeof h->user, "%s", p);
        p = at + 1;
    }
    char *colon = strchr(p, ':');
    if (colon && !strchr(colon + 1, ':')) {       /* not an IPv6 literal */
        *colon = 0;
        int port = atoi(colon + 1);
        if (port > 0 && port <= 65535)
            h->port = port;
    }
    snprintf(h->host, sizeof h->host, "%s", p);
}

/* Returns false when cancelled. pw may be NULL (edit mode: no password). */
static bool host_form(const char *title, host_t *h, char *pw, size_t pwlen)
{
    if (cz_ui_input(title, "Host (user@host:port ok)", h->host, sizeof h->host, false) <= 0)
        return false;
    parse_target(h);
    if (!h->host[0])
        return false;
    char port[8];
    snprintf(port, sizeof port, "%d", h->port > 0 ? h->port : 22);
    if (cz_ui_input(title, "Port", port, sizeof port, false) < 0)
        return false;
    h->port = atoi(port);
    if (h->port <= 0 || h->port > 65535)
        h->port = 22;
    if (cz_ui_input(title, "User", h->user, sizeof h->user, false) < 0)
        return false;
    if (!h->user[0])
        snprintf(h->user, sizeof h->user, "root");
    if (pw) {
        pw[0] = 0;
        if (cz_ui_input(title, "Password (empty: key / ask)", pw, pwlen, true) < 0)
            return false;
    }
    return true;
}

/* ---- connect callbacks -------------------------------------------------------- */
typedef struct {
    const host_t *h;
    char label[160];
} conn_ctx_t;

static int ask_password(void *ctx, char *buf, size_t len)
{
    conn_ctx_t *c = ctx;
    cz_ui_progress_done();
    buf[0] = 0;
    int r = cz_ui_input(c->label, "Password", buf, len, true);
    if (r < 0)
        return -1;
    cz_ui_progress("SSH", "Authenticating...", -1);
    return r;
}

static bool confirm_hostkey(void *ctx, const char *fp)
{
    conn_ctx_t *c = ctx;
    char msg[256];
    /* SHA256:<43 chars>: split so it fits the dialog */
    const char *b64 = strncmp(fp, "SHA256:", 7) ? fp : fp + 7;
    size_t l = strlen(b64);
    snprintf(msg, sizeof msg, "New host %s\nSHA256 fingerprint:\n%.*s\n%s\nTrust and remember it?",
             c->h->host, (int)CZ_MIN(l, (size_t)22), b64, l > 22 ? b64 + 22 : "");
    cz_ui_progress_done();
    bool ok = cz_ui_confirm("Host key", msg);
    if (ok)
        cz_ui_progress("SSH", "Logging in...", -1);
    return ok;
}

/* ---- session -------------------------------------------------------------------- */
typedef struct {
    cz_term_t *term;
    cz_tty_t  *tty;
    volatile bool stop;
    volatile bool done;
} bridge_t;

static void bridge_reader(void *arg)
{
    bridge_t *b = arg;
    char buf[1024];
    while (!b->stop) {
        int n = b->tty->read(b->tty, buf, sizeof buf, 500);
        if (n < 0)
            break;
        if (n > 0) {
            cz_term_feed(b->term, buf, n);
            cz_term_request_render(b->term);
        }
    }
    b->done = true;
    if (!b->stop)
        cz_ui_request_redraw();       /* wake the app loop */
}

static void bridge_reply(void *ctx, const char *data, size_t n)
{
    bridge_t *b = ctx;
    b->tty->write(b->tty, data, n);
}

/* Pasted text: a write waits for the host's window, so in pieces */
static void bridge_input(void *ctx, const char *data, size_t n)
{
    bridge_t *b = ctx;
    for (size_t k; n; data += k, n -= k) {
        k = CZ_MIN(n, (size_t)1024);
        if (b->stop || b->done || b->tty->write(b->tty, data, k) < 0)
            return;
    }
}

/* Returns true if the user quit the app (HOME) during the session. */
static bool run_session(const host_t *h, const char *password)
{
    conn_ctx_t cc = { .h = h };
    host_label(h, cc.label, sizeof cc.label);
    if (!cz_ssh_connect) {
        cz_ui_message("SSH", "SSH support is not included in this build.");
        return false;
    }
    bool fullscreen = cz_setting_get_int("ssh.client.fullscreen", 1);
    int y = fullscreen ? 0 : CZ_UI_APP_Y;
    int cols = CZ_LCD_WIDTH / 6, rows = (CZ_LCD_HEIGHT - y) / 8;   /* matches cz_term_create */

    char msg[200];
    snprintf(msg, sizeof msg, "Connecting to %s...", cc.label);
    cz_ui_progress("SSH", msg, -1);
    cz_ssh_client_opts_t o = {
        .host = h->host, .port = (u16)h->port, .user = h->user,
        .password = password && *password ? password : NULL,
        .key_path = NULL,
        .ask_password = ask_password, .confirm_hostkey = confirm_hostkey, .ctx = &cc,
        .cols = cols, .rows = rows, .term = "xterm-256color", .command = NULL,
    };
    cz_ssh_client_t *c = NULL;
    int r = cz_ssh_connect(&o, &c);
    cz_ui_progress_done();
    if (r < 0 || !c) {
        const char *e = cz_ssh_last_error();
        snprintf(msg, sizeof msg, "%s:\n%s", cc.label, e && *e ? e : "connection failed");
        cz_ui_message("SSH error", msg);
        return cz_ui_should_quit();
    }
    cz_setting_set("ssh.client.last_user", h->user);

    if (fullscreen)
        cz_ui_set_fullscreen(true);
    cz_ui_set_title(cc.label);
    cz_ui_set_reflow(cz_setting_get_int("term.reflow", 1) != 0);    /* the dialogs before kept 320x170 */
    bridge_t b = { 0 };
    b.term = cz_term_create_text(0, y, cz_gfx()->width, cz_gfx()->height - y);
    b.tty = cz_ssh_client_tty(c);
    if (!b.term || !b.tty) {
        cz_ssh_client_close(c);
        cz_term_destroy(b.term);
        cz_ui_set_reflow(false);
        if (fullscreen)
            cz_ui_set_fullscreen(false);
        cz_ui_message("SSH", "Not enough memory");
        return false;
    }
    int tc, tr;
    cz_term_size(b.term, &tc, &tr);
    cz_ssh_client_resize(c, tc, tr);
    cz_term_set_reply_cb(b.term, bridge_reply, &b);
    cz_term_set_input_cb(b.term, bridge_input, &b);
    bool was_ptr = cz_ui_set_pointer(true);
    bool blink = cz_setting_get_int("term.cursor_blink", 0);
    cz_term_set_cursor_blink(b.term, blink);
    if (blink)
        cz_ui_set_tick(500);
    cz_term_invalidate(b.term);
    cz_term_render(b.term);
    bool was_text = cz_ui_set_text_input(true);   /* the remote shell gets every letter */
    cz_thread_t *thr = cz_thread_create("ssh-term", bridge_reader, &b, 16 * 1024, CZ_PRIO_NORMAL);
    bool quit = false;
    if (!thr)
        b.done = true;
    while (!b.done) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (b.done)
            break;
        if (type == CZ_UI_EV_QUIT) {
            quit = true;
            break;
        }
        switch (type) {
        case CZ_UI_EV_KEY: {
            char out[CZ_TERM_TEXT_CAP];
            int n = cz_term_text_key(b.term, &ev.key, out);
            if (n > 0 && b.tty->write(b.tty, out, n) < 0)
                b.done = true;
            break;
        }
        case CZ_UI_EV_POINTER:
            cz_term_pointer(b.term, ev.ptr.x, ev.ptr.y, ev.ptr.buttons, ev.ptr.pressed, ev.ptr.released,
                            ev.ptr.clicks, ev.ptr.wheel);
            break;
        case CZ_UI_EV_TICK:
            cz_term_blink_tick(b.term);
            break;
        case CZ_UI_EV_REDRAW:
            if (cz_term_resize(b.term, 0, y, cz_gfx()->width, cz_gfx()->height - y) > 0) {
                cz_term_size(b.term, &tc, &tr);
                cz_ssh_client_resize(c, tc, tr);
            }
            cz_term_invalidate(b.term);
            cz_term_render(b.term);
            break;
        default:
            break;
        }
    }
    cz_ui_set_tick(0);
    cz_ui_set_pointer(was_ptr);
    cz_ui_set_text_input(was_text);
    b.stop = true;
    if (thr)
        cz_thread_join(thr);              /* returns within ~500 ms (read timeout) */
    bool remote_closed = cz_ssh_client_closed(c);
    int status = remote_closed ? cz_ssh_client_wait(c, 300) : -1;
    const char *e = cz_ssh_last_error();
    if (e && *e)
        snprintf(msg, sizeof msg, "%s", e);
    else
        msg[0] = 0;
    cz_term_set_active(b.term, false);
    cz_ssh_client_close(c);
    cz_term_destroy(b.term);
    cz_ui_set_reflow(false);
    if (fullscreen)
        cz_ui_set_fullscreen(false);
    cz_ui_set_title("SSH");
    if (!quit) {
        /* do not leave the old session as the backdrop of the host list */
        int ay = cz_ui_app_y();
        cz_gfx_fill_rect(0, ay, CZ_LCD_WIDTH, CZ_LCD_HEIGHT - ay, cz_theme()->bg);
        cz_gfx_present();
        char m2[260];
        if (status >= 0)
            snprintf(m2, sizeof m2, "Connection to %s closed (exit %d).", h->host, status);
        else
            snprintf(m2, sizeof m2, "Connection to %s lost.%s%s", h->host, msg[0] ? "\n" : "", msg);
        if (status == 0)
            cz_ui_toast(m2, 2000);
        else
            cz_ui_message("SSH", m2);
    }
    CZ_LOGI(TAG, "session %s ended (status %d)", cc.label, status);
    return quit || cz_ui_should_quit();
}

/* ---- app ------------------------------------------------------------------------- */
static void ssh_main(void *arg)
{
    (void)arg;
    static host_t hosts[MAX_HOSTS];
    static char labels[MAX_HOSTS + 1][160];
    const char *items[MAX_HOSTS + 1];
    int sel = 0;
    cz_ui_set_title("SSH");
    while (!cz_ui_should_quit()) {
        int n = load_hosts(hosts);
        snprintf(labels[0], sizeof labels[0], "+ New connection");
        items[0] = labels[0];
        for (int i = 0; i < n; i++) {
            host_label(&hosts[i], labels[i + 1], sizeof labels[i + 1]);
            items[i + 1] = labels[i + 1];
        }
        sel = cz_ui_menu("SSH", items, n + 1, CZ_MIN(sel, n));
        if (sel < 0 || cz_ui_should_quit())
            break;
        if (sel == 0) {
            host_t h = { .port = 22 };
            char pw[128] = "";
            snprintf(h.user, sizeof h.user, "%s", cz_setting_get("ssh.client.last_user", "root"));
            if (!host_form("New connection", &h, pw, sizeof pw))
                continue;
            bool known = false;
            for (int i = 0; i < n; i++)
                known |= same_host(&hosts[i], &h);
            if (!known && n < MAX_HOSTS) {
                char q[200], lab[160];
                host_label(&h, lab, sizeof lab);
                snprintf(q, sizeof q, "Save %s to the host list?", lab);
                if (cz_ui_confirm("SSH", q)) {
                    hosts[n++] = h;
                    save_hosts(hosts, n);
                    sel = n;
                }
            }
            bool quit = run_session(&h, pw);
            memset(pw, 0, sizeof pw);
            if (quit)
                break;
            continue;
        }
        int idx = sel - 1;
        static const char *const actions[] = { "Connect", "Edit", "Delete" };
        int a = cz_ui_menu(labels[sel], actions, 3, 0);
        if (cz_ui_should_quit())
            break;
        if (a == 0) {
            if (run_session(&hosts[idx], NULL))
                break;
        } else if (a == 1) {
            host_t h = hosts[idx];
            if (host_form("Edit host", &h, NULL, 0)) {
                hosts[idx] = h;
                save_hosts(hosts, n);
            }
        } else if (a == 2) {
            char q[200];
            snprintf(q, sizeof q, "Delete %s?", labels[sel]);
            if (cz_ui_confirm("SSH", q)) {
                memmove(&hosts[idx], &hosts[idx + 1], sizeof(host_t) * (n - idx - 1));
                save_hosts(hosts, n - 1);
                sel = 0;
            }
        }
    }
}

CZ_APP(ssh, .title = "SSH", .glyph = '$', .color = CZ_RGB(0x18, 0x38, 0x60),
       .main = ssh_main, .order = 21, .flags = CZ_APP_F_RAW_HOME);
