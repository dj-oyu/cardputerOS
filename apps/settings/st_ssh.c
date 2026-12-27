/* Settings > SSH server: enable/disable, password, user, address, host key
 * fingerprint, authorized keys; plus the SSH client's own key pair.
 * sshd re-reads ssh.password / ssh.user for every connection (net/ssh):
 * unset password = "cardputer", empty = password login disabled.         */
#include "settings.h"
#include <cz/ssh.h>
#include <cz/vfs.h>
#include <cz/crypto.h>
#include <cz/board.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

enum { R_ENABLE = 1, R_STATUS, R_ADDR, R_HOSTFWD, R_PASS, R_USER, R_FP, R_KEYS, R_H_CLIENT, R_CKEY, R_NA };

#define DEFAULT_PW "cardputer"     /* net/ssh/sshd.c default */

/* NULL = not set (server uses DEFAULT_PW), "" = password login off */
static const char *password(void)
{
    return cz_setting_get("ssh.password", NULL);
}

static bool password_login(void)
{
    const char *pw = password();
    return !pw || pw[0];
}

#define KEY_DIR   "/sd/system/ssh"
#define HOST_KEY  KEY_DIR "/ssh_host_ed25519_key"
#define AUTH_KEYS KEY_DIR "/authorized_keys"

static char fingerprint[64];

static bool have_sshd(void)
{
    return AK_HAVE(cz_sshd_start) && AK_HAVE(cz_sshd_running);
}

static int port(void)
{
    if (AK_HAVE(cz_sshd_port) && AK_HAVE(cz_sshd_running) && cz_sshd_running() && cz_sshd_port())
        return cz_sshd_port();
    return CZ_CLAMP(cz_setting_get_int("ssh.port", 22), 1, 65535);
}

/* --------------------------------------------------- key fingerprint ---- */
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

/* Public key blob from an "openssh-key-v1" private key file. */
static int blob_from_private(const char *txt, u8 *blob, size_t max)
{
    const char *b = strstr(txt, "-----BEGIN OPENSSH PRIVATE KEY-----");
    if (!b)
        return -1;
    b += 35;
    const char *e = strstr(b, "-----END");
    if (!e)
        return -1;
    u8 *bin = malloc(CZ_BASE64_DECODED_MAX(e - b) + 4);
    if (!bin)
        return -1;
    int n = cz_base64_decode(bin, CZ_BASE64_DECODED_MAX(e - b) + 4, b, (size_t)(e - b));
    int res = -1;
    if (n > 15 && !memcmp(bin, "openssh-key-v1", 15)) {
        size_t o = 15;
        for (int i = 0; i < 3 && o + 4 <= (size_t)n; i++)     /* cipher, kdf, kdf options */
            o += 4 + be32(bin + o);
        if (o + 8 <= (size_t)n && be32(bin + o) >= 1) {
            o += 4;
            u32 l = be32(bin + o);
            if (o + 4 + l <= (size_t)n && l <= max) {
                memcpy(blob, bin + o + 4, l);
                res = (int)l;
            }
        }
    }
    if (n > 0)
        memset(bin, 0, (size_t)n);
    free(bin);
    return res;
}

static void load_fingerprint(void)
{
    fingerprint[0] = 0;
    if (AK_HAVE(cz_sshd_fingerprint)) {
        const char *f = cz_sshd_fingerprint();
        if (f && f[0]) {
            snprintf(fingerprint, sizeof fingerprint, "%s", f);
            return;
        }
    }
    if (!AK_HAVE(cz_read_file) || !AK_HAVE(cz_sha256) || !AK_HAVE(cz_base64_decode))
        return;
    u8 blob[256];
    int bl = -1;
    char *data = NULL;
    size_t len = 0;
    if (cz_read_file(HOST_KEY ".pub", &data, &len) >= 0 && data) {
        char *sp = strchr(data, ' ');
        if (sp) {
            char *s = sp + 1, *e = strpbrk(s, " \r\n");
            bl = cz_base64_decode(blob, sizeof blob, s, e ? (size_t)(e - s) : strlen(s));
        }
        free(data);
        data = NULL;
    }
    if (bl <= 0 && cz_read_file(HOST_KEY, &data, &len) >= 0 && data) {
        bl = blob_from_private(data, blob, sizeof blob);
        memset(data, 0, len);
        free(data);
    }
    if (bl <= 0)
        return;
    u8 h[32];
    cz_sha256(blob, (size_t)bl, h);
    char b64[48];
    if (!cz_base64_encode(b64, sizeof b64, h, 32))
        return;
    char *eq = strchr(b64, '=');
    if (eq)
        *eq = 0;
    snprintf(fingerprint, sizeof fingerprint, "SHA256:%s", b64);
}

static int count_keys(void)
{
    if (!AK_HAVE(cz_read_file))
        return -1;
    char *data = NULL;
    size_t len = 0;
    if (cz_read_file(AUTH_KEYS, &data, &len) < 0 || !data)
        return 0;
    int n = 0;
    for (char *l = data; l && *l;) {
        while (*l == ' ' || *l == '\t')
            l++;
        if (*l && *l != '#' && *l != '\n' && *l != '\r')
            n++;
        l = strchr(l, '\n');
        if (l)
            l++;
    }
    free(data);
    return n;
}

/* ------------------------------------------------------------- page ----- */
static int keys_cached = -2;

static void build(ak_page_t *p)
{
    ak_page_clear(p);
    if (!have_sshd()) {
        ak_row_t *r = ak_row_add(p, AK_ROW_INFO, R_NA, "SSH server");
        ak_row_value(r, "not available");
        r->disabled = true;
        return;
    }
    bool run = cz_sshd_running();
    ak_row_t *r = ak_row_add(p, AK_ROW_TOGGLE, R_ENABLE, "SSH server");
    r->on = run;
    r = ak_row_add(p, AK_ROW_INFO, R_STATUS, "Status");
    if (run) {
        int s = AK_HAVE(cz_sshd_sessions) ? cz_sshd_sessions() : 0;
        char tmp[AK_IP_STR];
        if (s > 0)
            ak_row_value(r, "%d active session%s", s, s == 1 ? "" : "s");
        else if (!ak_ip_string(tmp, sizeof tmp))
            ak_row_value(r, "waiting for network");   /* sshd listens once DHCP is done */
        else
            ak_row_value(r, "waiting for connections");
    } else {
        ak_row_value(r, "stopped");
    }
    char ip[AK_IP_STR];
    r = ak_row_add(p, AK_ROW_INFO, R_ADDR, "Address");
    if (ak_ip_string(ip, sizeof ip))
        ak_row_value(r, strchr(ip, ':') ? "[%s]:%d" : "%s:%d", ip, port());
    else
        ak_row_value(r, "no network (port %d)", port());
    if (cz_platform() == CZ_PLATFORM_EMU && port() == 22) {
        r = ak_row_add(p, AK_ROW_INFO, R_HOSTFWD, "From host PC");
        ak_row_value(r, "localhost:2222");
    }
    const char *pw = password();
    r = ak_row_add(p, AK_ROW_ACTION, R_PASS, "Password");
    if (!pw) {
        ak_row_value(r, "default (%s)", DEFAULT_PW);
    } else if (pw[0]) {
        int l = CZ_MIN((int)strlen(pw), 12);
        memset(r->value, '*', (size_t)l);
        r->value[l] = 0;
    } else {
        ak_row_value(r, "off (keys only)");
    }
    const char *user = cz_setting_get("ssh.user", "");
    r = ak_row_add(p, AK_ROW_ACTION, R_USER, "User name");
    ak_row_value(r, "%s", user[0] ? user : "any");
    r = ak_row_add(p, AK_ROW_ACTION, R_FP, "Host key");
    ak_row_value(r, "%s", fingerprint[0] ? fingerprint : "not created yet");
    if (keys_cached >= 0) {
        r = ak_row_add(p, AK_ROW_INFO, R_KEYS, "Authorized keys");
        ak_row_value(r, "%d", keys_cached);
    }
    if (AK_HAVE(cz_ssh_pubkey)) {
        ak_row_add(p, AK_ROW_HEADER, R_H_CLIENT, "SSH CLIENT");
        r = ak_row_add(p, AK_ROW_ACTION, R_CKEY, "My key");
        char line[160];
        ak_row_value(r, "%s", cz_ssh_pubkey(NULL, line, sizeof line) >= 0 ? "ed25519" : "none - create");
    }
}

/* ---------------------------------------------------------- client key -- */
static char publine[200];

static int keygen_job(void *arg)
{
    (void)arg;
    return cz_ssh_keygen(NULL, false, publine, sizeof publine);
}

static void client_key(void)
{
    publine[0] = 0;
    if (cz_ssh_pubkey(NULL, publine, sizeof publine) < 0) {
        if (!AK_HAVE(cz_ssh_keygen) || !cz_is_mounted("/sd")) {
            ak_message("SSH key", "Insert an SD card to create a key.");
            return;
        }
        if (!ak_confirm("SSH key", "Create a key pair for logging in to other computers without a password?"))
            return;
        int r = ak_job_run("SSH key", "Creating ed25519 key...", keygen_job, NULL, 1500);
        if (r < 0) {
            char m[64];
            snprintf(m, sizeof m, "Could not create the key (%d).", r);
            ak_message("SSH key", m);
            return;
        }
    }
    char msg[400];
    snprintf(msg, sizeof msg,
             "Public key of this Cardputer. Add this line to ~/.ssh/authorized_keys on the computers "
             "you log in to (it is also in %s.pub):\n\n%s",
             KEY_DIR "/id_ed25519", publine);
    ak_text_screen("My SSH key", msg);
}

static int start_job(void *arg)
{
    return cz_sshd_start((u16)port());
}

static void adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    if (r->id != R_ENABLE)
        return;
    bool on = dir == 0 ? !r->on : dir > 0;
    if (on == r->on)
        return;
    if (on) {
        if (!password_login() && keys_cached <= 0)
            ak_message("SSH server", "Password login is off and there are no authorized keys: set a password to log in.");
        int res = ak_job_run("SSH server", "Starting SSH server...", start_job, NULL, 800);
        if (res < 0)
            ak_message("SSH server", "Could not start the SSH server.");
        else
            st_set_int("ssh.enabled", 1);
        load_fingerprint();          /* the host key is created on first start */
    } else {
        cz_sshd_stop();
        st_set_int("ssh.enabled", 0);
    }
    ak_page_invalidate(p);
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    if (r->id == R_PASS) {
        char pw[64];
        const char *cur = password();
        snprintf(pw, sizeof pw, "%s", cur ? cur : DEFAULT_PW);
        int n = ak_input("SSH password", "Login password (empty = keys only)", pw, sizeof pw, false);
        if (n > 0 && n < 4) {
            ak_message("SSH server", "Use at least 4 characters.");
        } else if (n > 0) {
            st_set_str("ssh.password", pw);
            ak_toast("Password saved");
        } else if (n == 0 && ak_confirm("SSH server", "Turn off password login? Only authorized keys will work.")) {
            st_set_str("ssh.password", "");
            ak_toast("Password login off");
        }
        memset(pw, 0, sizeof pw);
    } else if (r->id == R_USER) {
        char u[33];
        snprintf(u, sizeof u, "%s", cz_setting_get("ssh.user", ""));
        if (ak_input("SSH server", "Allowed user (empty = any)", u, sizeof u, false) >= 0) {
            for (char *c = u; *c; c++)          /* no spaces in user names */
                if (*c == ' ')
                    *c = '_';
            st_set_str("ssh.user", u);
        }
    } else if (r->id == R_CKEY) {
        client_key();
    } else if (r->id == R_FP) {
        if (!fingerprint[0])
            load_fingerprint();
        char msg[256];
        if (fingerprint[0]) {
            snprintf(msg, sizeof msg,
                     "ED25519 host key fingerprint. The first time you connect, check that your SSH client "
                     "shows the same value:\n\n%s", fingerprint);
            ak_text_screen("Host key", msg);
        } else {
            ak_message("Host key", "No host key yet: it is created when the server first runs with a network connection.");
        }
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static ak_page_t page = {
    .title = "SSH server",
    .hint = ST_HINT_LIST,
    .tick_ms = 2000,
    .build = build,
    .on_adjust = adjust,
    .on_enter = enter,
};

int st_ssh_run(void)
{
    load_fingerprint();
    keys_cached = count_keys();
    return ak_page_run(&page);
}

void st_ssh_summary(char *out, size_t n)
{
    if (!have_sshd())
        snprintf(out, n, "n/a");
    else
        snprintf(out, n, "%s", cz_sshd_running() ? "On" : "Off");
}
