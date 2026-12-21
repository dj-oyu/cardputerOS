/* WiFi manager: the cz_wifi_* API from <cz/wireless.h> on top of the active
 * backend (CYW43436 on hardware, PV mailbox in the emulator).
 *
 *  - serialises backend operations (scan / connect / disconnect / power)
 *  - powers the radio lazily: on when needed, parked again after
 *    wifi.idle_off_s without a connection (battery)
 *  - saved networks in the settings store (wifi.net.N.ssid / .pass, most
 *    recently used first), autoconnect after boot, reconnect with
 *    exponential backoff (5 s .. 5 min) after an unexpected link loss
 *  - restarts the radio (power off, on, reconnect) when the backend reports
 *    that the chip stopped working (cz_wifi_notify_fault), or on
 *    cz_wifi_restart (`wifi restart`)
 *  - cheap cached status for the status bar
 * The `wifi` shell command lives in wifi_cmd.c. */
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/wireless.h>
#include <cz/wifi_manager.h>
#include <string.h>
#include <stdio.h>

#define TAG "wifi"
#define SCAN_MAX         32
#define CONNECT_TIMEOUT  20000
#define SCAN_TIMEOUT     10000
#define BACKOFF_MIN_MS   5000u
#define BACKOFF_MAX_MS   300000u
#define PARK_BACKOFF_MS  60000u   /* park the radio between retries this far apart */
#define QUICK_RETRY_MS   1000u    /* the AP did not answer: once, before the backoff */
#define FAULT_RETRY_MS   500u     /* reconnect this soon after a restart for a fault */
#define FAULT_AGAIN_MS   60000u   /* a fault again within this: back off */

static const cz_wifi_ops_t *be;
static const cz_wifi_ext_ops_t *be_ext;
static cz_mutex_t op_lock = CZ_MUTEX_INIT(op_lock);
static cz_sem_t mgr_sem;
static bool mgr_sem_ready;

static struct {
    bool enabled;              /* runtime switch (mirrors wifi.enabled) */
    bool powered;              /* backend power(true) succeeded */
    int  busy;                 /* CZ_WIFI_SCANNING / CONNECTING during an op */
    cz_wifi_status_t cache;
    u32  seq;
    int  last_err;
    char cur_ssid[33];         /* last connect target (reconnect / save) */
    char cur_pass[65];
    bool have_target;
    bool user_disc;            /* user asked to stay disconnected */
    cz_wifi_ap_t scan[SCAN_MAX];
    int  scan_n;
    u64  next_retry;           /* ms timestamp, 0 = none */
    int  retry_n;
    bool quick_retried;        /* QUICK_RETRY_MS used since the last success */
    u64  last_activity;
    /* restarts after the backend reported a fault (the chip stopped working) */
    u32  restarts;
    int  fault_n;              /* faults in a row, each within FAULT_AGAIN_MS of the last */
    u64  last_fault;           /* ms */
    char fault_why[48];
    volatile bool ev_link_down, ev_link_up, ev_kick, ev_fault, boot_done;
} M = { .enabled = true };

/* ======================= small helpers ==================================== */
const char *cz_wifi_state_name(int s)
{
    switch (s) {
    case CZ_WIFI_OFF: return "off";
    case CZ_WIFI_IDLE: return "disconnected";
    case CZ_WIFI_SCANNING: return "scanning";
    case CZ_WIFI_CONNECTING: return "connecting";
    case CZ_WIFI_CONNECTED: return "connected";
    case CZ_WIFI_FAILED: return "failed";
    default: return "?";
    }
}

const char *cz_wifi_sec_name(int sec)
{
    switch (sec) {
    case CZ_WIFI_SEC_OPEN: return "open";
    case CZ_WIFI_SEC_WEP: return "WEP";
    case CZ_WIFI_SEC_WPA: return "WPA";
    case CZ_WIFI_SEC_WPA2: return "WPA2";
    case CZ_WIFI_SEC_WPA3: return "WPA3";
    default: return "?";
    }
}

int cz_wifi_rssi_bars(int rssi)
{
    if (rssi >= 0 || rssi < -95) return 0;
    if (rssi >= -55) return 4;
    if (rssi >= -67) return 3;
    if (rssi >= -78) return 2;
    return 1;
}

const char *cz_wifi_strerror(int err)
{
    switch (err) {
    case 0: return "ok";
    case -CZ_EAUTH: return "authentication failed (wrong password?)";
    case -CZ_EHOSTUNREACH: return "the access point did not answer";
    case -CZ_ENOENT: return "network not found";
    case -CZ_ETIMEDOUT: return "timed out";
    case -CZ_ENODEV: return "no WiFi hardware";
    case -CZ_EPERM: return "WiFi is off";
    case -CZ_EINVAL: return "invalid SSID or password";
    case -CZ_ENOSYS: return "security type not supported";
    case -CZ_EBUSY: return "busy";
    case -CZ_ECONNRESET: return "connection lost";
    case -CZ_EIO: return "I/O error";
    default: return "error";
    }
}

static void bump(void) { M.seq++; }

static u32 backoff_ms(int n)
{
    u32 d = BACKOFF_MIN_MS;
    while (n-- > 0 && d < BACKOFF_MAX_MS)
        d *= 2;
    return d > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : d;
}

static int cmp_rssi(const cz_wifi_ap_t *a, const cz_wifi_ap_t *b) { return b->rssi - a->rssi; }

static void sort_aps(cz_wifi_ap_t *ap, int n)
{
    for (int i = 1; i < n; i++) {            /* insertion sort: n <= 32 */
        cz_wifi_ap_t t = ap[i];
        int j = i - 1;
        while (j >= 0 && cmp_rssi(&ap[j], &t) > 0) {
            ap[j + 1] = ap[j];
            j--;
        }
        ap[j + 1] = t;
    }
}

/* ======================= backend registration ============================ */
void cz_wifi_register_backend(const cz_wifi_ops_t *ops)
{
    be = ops;
    M.cache.state = CZ_WIFI_OFF;
    CZ_LOGI(TAG, "backend %s registered", ops ? ops->name : "-");
    bump();
}

void cz_wifi_register_ext(const cz_wifi_ext_ops_t *ext) { be_ext = ext; }
bool cz_wifi_has_backend(void) { return be != NULL; }
const char *cz_wifi_backend_name(void) { return be ? be->name : "none"; }
bool cz_wifi_is_enabled(void) { return M.enabled; }
bool cz_wifi_is_powered(void) { return M.powered; }

int  cz_wifi_last_error(void) { return M.last_err; }
u32  cz_wifi_status_seq(void) { return M.seq; }

void cz_wifi_notify_link(bool up)
{
    if (up)
        M.ev_link_up = true;
    else
        M.ev_link_down = true;
    bump();
    if (mgr_sem_ready)
        cz_sem_post(&mgr_sem);
}

void cz_wifi_notify_fault(const char *why)
{
    snprintf(M.fault_why, sizeof(M.fault_why), "%s", why ? why : "fault");
    M.ev_fault = true;
    bump();
    if (mgr_sem_ready)
        cz_sem_post(&mgr_sem);
}

static void kick_manager(void)
{
    M.ev_kick = true;
    if (mgr_sem_ready)
        cz_sem_post(&mgr_sem);
}

/* ======================= power ============================================== */
/* op_lock held */
static int power_locked(bool on)
{
    if (on == M.powered)
        return 0;
    int r = be->power(on);
    if (r == 0 || !on) {
        M.powered = on && r == 0;
        memset(&M.cache, 0, sizeof(M.cache));
        M.cache.state = M.powered ? CZ_WIFI_IDLE : (M.enabled ? CZ_WIFI_IDLE : CZ_WIFI_OFF);
        bump();
    }
    if (r && on) {
        M.last_err = r;                 /* shown by `wifi status` / the UI */
        bump();
    }
    if (r)
        CZ_LOGW(TAG, "radio power %s failed: %d", on ? "on" : "off", r);
    else
        CZ_LOGI(TAG, "radio %s", on ? "on" : "off");
    M.last_activity = cz_time_ms();
    return on ? r : 0;
}

static int ensure_power_locked(void)
{
    if (!be)
        return -CZ_ENODEV;
    if (!M.enabled)
        return -CZ_EPERM;
    return power_locked(true);
}

int cz_wifi_power(bool on)
{
    if (!be)
        return -CZ_ENODEV;
    cz_mutex_lock(&op_lock);
    M.enabled = on;
    if (!on) {
        M.next_retry = 0;
        M.have_target = false;
    }
    int r = power_locked(on);
    if (!on)
        M.cache.state = CZ_WIFI_OFF;
    cz_mutex_unlock(&op_lock);
    bump();
    return r;
}

/* Radio off but WiFi stays enabled (it powers up again when needed), as the
 * idle power-off does. */
int cz_wifi_radio_off(void)
{
    if (!be)
        return -CZ_ENODEV;
    cz_mutex_lock(&op_lock);
    int r = power_locked(false);
    cz_mutex_unlock(&op_lock);
    bump();
    return r;
}

/* Power the radio off and on again (a fresh chip and firmware), then rejoin
 * the network as after a link loss.  op_lock not held. */
static int restart_radio(void)
{
    cz_mutex_lock(&op_lock);
    power_locked(false);
    int r = power_locked(true);
    cz_mutex_unlock(&op_lock);
    bump();
    return r;
}

int cz_wifi_set_enabled(bool on)
{
    cz_setting_set_int("wifi.enabled", on ? 1 : 0);
    cz_settings_save();
    int r = cz_wifi_power(on);
    if (on && r == 0) {
        M.user_disc = false;
        M.retry_n = 0;
        kick_manager();
    }
    return r;
}

int cz_wifi_set_powersave(bool on)
{
    if (!be)
        return -CZ_ENODEV;
    cz_mutex_lock(&op_lock);
    int r = (M.powered && be->set_powersave) ? be->set_powersave(on) : 0;
    cz_mutex_unlock(&op_lock);
    return r;
}

/* ======================= scan / connect ===================================== */
int cz_wifi_scan(cz_wifi_ap_t *out, int max, int timeout_ms)
{
    cz_mutex_lock(&op_lock);
    int r = ensure_power_locked();
    if (r) {
        cz_mutex_unlock(&op_lock);
        return r;
    }
    M.busy = CZ_WIFI_SCANNING;
    bump();
    int n = be->scan(M.scan, SCAN_MAX, timeout_ms > 0 ? timeout_ms : SCAN_TIMEOUT);
    M.busy = 0;
    M.last_activity = cz_time_ms();
    if (n >= 0) {
        if (n > SCAN_MAX)
            n = SCAN_MAX;
        sort_aps(M.scan, n);
        M.scan_n = n;
        r = out ? CZ_MIN(n, max) : n;
        if (out && r > 0)
            memcpy(out, M.scan, sizeof(*out) * (size_t)r);
    } else {
        r = n;
    }
    cz_mutex_unlock(&op_lock);
    bump();
    return r;
}

int cz_wifi_last_scan(cz_wifi_ap_t *out, int max)
{
    int n = CZ_MIN(M.scan_n, max);
    if (n > 0)
        memcpy(out, M.scan, sizeof(*out) * (size_t)n);
    return n;
}

static int saved_find(const char *ssid);
static void saved_pass(int idx, char pass[65]);

int cz_wifi_connect(const char *ssid, const char *pass, int timeout_ms)
{
    if (!ssid || !*ssid || strlen(ssid) > 32 || (pass && strlen(pass) > 64))
        return -CZ_EINVAL;
    char pw[65] = "";
    if (pass)
        strncpy(pw, pass, 64);
    else {
        int i = saved_find(ssid);
        if (i >= 0)
            saved_pass(i, pw);
    }
    cz_mutex_lock(&op_lock);
    int r = ensure_power_locked();
    if (r) {
        cz_mutex_unlock(&op_lock);
        return r;
    }
    M.busy = CZ_WIFI_CONNECTING;
    strncpy(M.cache.ssid, ssid, 32);
    bump();
    CZ_LOGI(TAG, "connecting to '%s'%s", ssid, pw[0] ? "" : " (open)");
    r = be->connect(ssid, pw, timeout_ms > 0 ? timeout_ms : CONNECT_TIMEOUT);
    M.busy = 0;
    M.last_activity = cz_time_ms();
    M.last_err = r;
    if (r == 0) {
        strncpy(M.cur_ssid, ssid, 32);
        M.cur_ssid[32] = 0;
        strncpy(M.cur_pass, pw, 64);
        M.cur_pass[64] = 0;
        M.have_target = true;
        M.user_disc = false;
        M.retry_n = 0;
        M.next_retry = 0;
        if (be->set_powersave)
            be->set_powersave(cz_setting_get_int("wifi.powersave", 1) != 0);
        if (be->status)
            be->status(&M.cache);
        CZ_LOGI(TAG, "connected to '%s' (ch %u, %d dBm)", ssid, M.cache.channel, M.cache.rssi);
    } else {
        memset(&M.cache, 0, sizeof(M.cache));
        M.cache.state = CZ_WIFI_FAILED;
        CZ_LOGW(TAG, "connect '%s' failed: %s (%d)", ssid, cz_wifi_strerror(r), r);
    }
    cz_mutex_unlock(&op_lock);
    bump();
    return r;
}

int cz_wifi_disconnect(void)
{
    if (!be)
        return -CZ_ENODEV;
    M.user_disc = true;
    M.next_retry = 0;
    cz_mutex_lock(&op_lock);
    int r = M.powered ? be->disconnect() : 0;
    memset(&M.cache, 0, sizeof(M.cache));
    M.cache.state = M.enabled ? CZ_WIFI_IDLE : CZ_WIFI_OFF;
    M.last_activity = cz_time_ms();
    cz_mutex_unlock(&op_lock);
    bump();
    return r;
}

/* ======================= status ============================================= */
static void overlay(cz_wifi_status_t *st)
{
    if (!be || !M.enabled) {
        memset(st, 0, sizeof(*st));
        st->state = CZ_WIFI_OFF;
    } else if (M.busy == CZ_WIFI_CONNECTING) {
        st->state = CZ_WIFI_CONNECTING;
    } else if (M.busy == CZ_WIFI_SCANNING && st->state != CZ_WIFI_CONNECTED) {
        st->state = CZ_WIFI_SCANNING;
    } else if (!M.powered) {
        memset(st, 0, sizeof(*st));
        st->state = CZ_WIFI_IDLE;              /* enabled, radio parked */
    }
}

int cz_wifi_status(cz_wifi_status_t *st)
{
    if (!st)
        return -CZ_EINVAL;
    if (be && M.enabled && M.powered && !M.busy && be->status && cz_mutex_trylock(&op_lock)) {
        cz_wifi_status_t s;
        memset(&s, 0, sizeof(s));
        if (be->status(&s) == 0) {
            if (s.state != M.cache.state || strcmp(s.ssid, M.cache.ssid))
                bump();
            M.cache = s;
        }
        cz_mutex_unlock(&op_lock);
    }
    *st = M.cache;
    overlay(st);
    return be ? 0 : -CZ_ENODEV;
}

void cz_wifi_status_cached(cz_wifi_status_t *st)
{
    *st = M.cache;
    overlay(st);
}

static bool is_connected(void)
{
    cz_wifi_status_t st;
    cz_wifi_status(&st);
    return st.state == CZ_WIFI_CONNECTED;
}

/* ======================= saved networks ===================================== */
static void key(char *buf, size_t len, int idx, const char *field)
{
    snprintf(buf, len, "wifi.net.%d.%s", idx, field);
}

static void saved_ssid(int idx, char ssid[33])
{
    char k[32];
    key(k, sizeof(k), idx, "ssid");
    const char *v = cz_setting_get(k, "");
    strncpy(ssid, v ? v : "", 32);
    ssid[32] = 0;
}

static void saved_pass(int idx, char pass[65])
{
    char k[32];
    key(k, sizeof(k), idx, "pass");
    const char *v = cz_setting_get(k, "");
    strncpy(pass, v ? v : "", 64);
    pass[64] = 0;
}

static void saved_put(int idx, const char *ssid, const char *pass)
{
    char k[32];
    key(k, sizeof(k), idx, "ssid");
    cz_setting_set(k, ssid);
    key(k, sizeof(k), idx, "pass");
    cz_setting_set(k, pass);
}

static int saved_find(const char *ssid)
{
    char s[33];
    for (int i = 0; i < CZ_WIFI_MAX_SAVED; i++) {
        saved_ssid(i, s);
        if (s[0] && !strcmp(s, ssid))
            return i;
    }
    return -1;
}

int cz_wifi_saved_count(void)
{
    char s[33];
    int n = 0;
    for (int i = 0; i < CZ_WIFI_MAX_SAVED; i++) {
        saved_ssid(i, s);
        if (s[0])
            n++;
    }
    return n;
}

int cz_wifi_saved_get(int idx, char ssid[33])
{
    char s[33];
    int n = 0;
    for (int i = 0; i < CZ_WIFI_MAX_SAVED; i++) {
        saved_ssid(i, s);
        if (!s[0])
            continue;
        if (n++ == idx) {
            strcpy(ssid, s);
            return 0;
        }
    }
    ssid[0] = 0;
    return -CZ_ENOENT;
}

bool cz_wifi_is_saved(const char *ssid) { return ssid && saved_find(ssid) >= 0; }

/* Load the list compactly (most recent first). Returns count. */
static int saved_load(char ssid[][33], char pass[][65])
{
    int n = 0;
    for (int i = 0; i < CZ_WIFI_MAX_SAVED; i++) {
        saved_ssid(i, ssid[n]);
        if (!ssid[n][0])
            continue;
        saved_pass(i, pass[n]);
        n++;
    }
    return n;
}

static void saved_store(char ssid[][33], char pass[][65], int n)
{
    /* there is no "unset": blank slots that were in use, leave never-used
     * ones out of settings.ini */
    for (int i = 0; i < CZ_WIFI_MAX_SAVED; i++) {
        if (i < n) {
            saved_put(i, ssid[i], pass[i]);
        } else {
            char cur[33];
            saved_ssid(i, cur);
            if (cur[0])
                saved_put(i, "", "");
        }
    }
    cz_settings_save();
}

int cz_wifi_save_network(const char *ssid, const char *pass)
{
    if (!ssid || !*ssid || strlen(ssid) > 32 || (pass && strlen(pass) > 64))
        return -CZ_EINVAL;
    static char s[CZ_WIFI_MAX_SAVED + 1][33], p[CZ_WIFI_MAX_SAVED + 1][65];
    int n = saved_load(s + 1, p + 1);
    /* new entry first, drop an older copy of the same SSID, cap the list */
    strncpy(s[0], ssid, 32); s[0][32] = 0;
    strncpy(p[0], pass ? pass : "", 64); p[0][64] = 0;
    int out = 1;
    for (int i = 1; i <= n; i++) {
        if (!strcmp(s[i], ssid))
            continue;
        if (out < CZ_WIFI_MAX_SAVED) {
            if (out != i) {
                memcpy(s[out], s[i], 33);
                memcpy(p[out], p[i], 65);
            }
            out++;
        }
    }
    saved_store(s, p, out);
    CZ_LOGI(TAG, "saved network '%s' (%d saved)", ssid, out);
    kick_manager();
    return 0;
}

int cz_wifi_forget_network(const char *ssid)
{
    if (!ssid || !*ssid)
        return -CZ_EINVAL;
    static char s[CZ_WIFI_MAX_SAVED][33], p[CZ_WIFI_MAX_SAVED][65];
    int n = saved_load(s, p), out = 0;
    bool found = false;
    for (int i = 0; i < n; i++) {
        if (!strcmp(s[i], ssid)) {
            found = true;
            continue;
        }
        if (out != i) {
            memcpy(s[out], s[i], 33);
            memcpy(p[out], p[i], 65);
        }
        out++;
    }
    if (!found)
        return -CZ_ENOENT;
    saved_store(s, p, out);
    if (M.have_target && !strcmp(M.cur_ssid, ssid)) {
        M.have_target = false;
        cz_wifi_status_t st;
        cz_wifi_status_cached(&st);
        if (st.state == CZ_WIFI_CONNECTED && !strcmp(st.ssid, ssid))
            cz_wifi_disconnect();
    }
    CZ_LOGI(TAG, "forgot network '%s'", ssid);
    return 0;
}

int cz_wifi_save_current(void)
{
    cz_wifi_status_t st;
    cz_wifi_status(&st);
    if (st.state != CZ_WIFI_CONNECTED || !M.have_target || strcmp(st.ssid, M.cur_ssid))
        return -CZ_ENOTCONN;
    return cz_wifi_save_network(M.cur_ssid, M.cur_pass);
}

int cz_wifi_info(char *buf, size_t len)
{
    cz_wifi_status_t st;
    cz_wifi_status_cached(&st);
    int n = snprintf(buf, len,
                     "manager: enabled %d powered %d state %s busy %d, saved %d, target '%s'\n"
                     "         retry #%d in %lld ms, user-disconnected %d, last error %d, seq %u\n"
                     "         restarts after a fault %u%s%s\n",
                     M.enabled, M.powered, cz_wifi_state_name(st.state), M.busy, cz_wifi_saved_count(),
                     M.have_target ? M.cur_ssid : "", M.retry_n,
                     M.next_retry ? (long long)M.next_retry - (long long)cz_time_ms() : -1LL,
                     M.user_disc, M.last_err, M.seq, M.restarts, M.restarts ? ", last: " : "",
                     M.restarts ? M.fault_why : "");
    if (n < 0)
        n = 0;
    if ((size_t)n < len && be_ext && be_ext->info)
        n += be_ext->info(buf + n, len - (size_t)n);
    return n;
}

int cz_wifi_counters(char *buf, size_t len)
{
    if (!be_ext || !be_ext->counters)
        return -CZ_ENOSYS;
    return be_ext->counters(buf, len);
}

int cz_wifi_iovar(const char *name, bool set, u32 *val)
{
    if (!be_ext || !be_ext->iovar)
        return -CZ_ENOSYS;
    return be_ext->iovar(name, set, val);
}

void cz_wifi_set_debug(int level)
{
    if (be_ext && be_ext->set_debug)
        be_ext->set_debug(level);
}

/* ======================= autoconnect ======================================= */
typedef struct { char ssid[33]; char pass[65]; int rssi; bool visible; } cand_t;

/* wifi.autoconnect=0: never join saved networks on our own (boot, "wifi on");
 * only re-join the network the user explicitly connected to after a drop. */
static bool auto_enabled(void)
{
    return cz_setting_get_int("wifi.autoconnect", 1) != 0;
}

/* Something to (re)connect to without a user request? */
static bool have_auto_work(void)
{
    return M.have_target || (auto_enabled() && cz_wifi_saved_count() > 0);
}

/* Build the candidate list: the last target first, then (with_saved) the
 * saved networks. With scan results, keep only visible ones ordered by
 * signal strength. */
static int build_candidates(cand_t *c, int max, const cz_wifi_ap_t *scan, int nscan, bool with_saved)
{
    static char s[CZ_WIFI_MAX_SAVED][33], p[CZ_WIFI_MAX_SAVED][65];
    int n = 0;
    if (M.have_target && n < max) {
        strcpy(c[n].ssid, M.cur_ssid);
        strcpy(c[n].pass, M.cur_pass);
        n++;
    }
    int ns = with_saved ? saved_load(s, p) : 0;
    for (int i = 0; i < ns && n < max; i++) {
        bool dup = false;
        for (int j = 0; j < n; j++)
            if (!strcmp(c[j].ssid, s[i]))
                dup = true;
        if (dup)
            continue;
        strcpy(c[n].ssid, s[i]);
        strcpy(c[n].pass, p[i]);
        n++;
    }
    for (int i = 0; i < n; i++) {
        c[i].visible = false;
        c[i].rssi = -128;
        for (int k = 0; k < nscan; k++) {
            if (!strcmp(scan[k].ssid, c[i].ssid)) {
                c[i].visible = true;
                c[i].rssi = scan[k].rssi;
                break;
            }
        }
    }
    if (nscan <= 0)
        return n;                    /* scan failed: try them all (hidden SSIDs) */
    int m = 0;
    for (int i = 0; i < n; i++)
        if (c[i].visible)
            c[m++] = c[i];
    for (int i = 1; i < m; i++) {    /* strongest first (stable) */
        cand_t t = c[i];
        int j = i - 1;
        while (j >= 0 && c[j].rssi < t.rssi) {
            c[j + 1] = c[j];
            j--;
        }
        c[j + 1] = t;
    }
    return m;
}

static int autoconnect(bool with_saved)
{
    if (!be)
        return -CZ_ENODEV;
    if (!M.enabled)
        return -CZ_EPERM;
    if (!M.have_target && (!with_saved || cz_wifi_saved_count() == 0))
        return -CZ_ENOENT;
    static cz_wifi_ap_t scan[SCAN_MAX];
    int ns = cz_wifi_scan(scan, SCAN_MAX, SCAN_TIMEOUT);
    if (ns == -CZ_EPERM || ns == -CZ_ENODEV)
        return ns;
    static cand_t cand[CZ_WIFI_MAX_SAVED + 1];
    int nc = build_candidates(cand, CZ_WIFI_MAX_SAVED + 1, scan, ns, with_saved);
    if (nc == 0) {
        CZ_LOGI(TAG, "autoconnect: no known network in range");
        return -CZ_ENOENT;
    }
    int r = -CZ_ENOENT;
    for (int i = 0; i < nc; i++) {
        if (M.user_disc || !M.enabled)
            return -CZ_EPERM;
        r = cz_wifi_connect(cand[i].ssid, cand[i].pass, CONNECT_TIMEOUT);
        if (r == 0)
            return 0;
    }
    return r;
}

/* Explicit request (shell, UI): saved networks always count, and it clears
 * a previous "stay disconnected". */
int cz_wifi_autoconnect(void)
{
    M.user_disc = false;
    return autoconnect(true);
}

/* `wifi restart`: a fresh chip, then the network again unless the user left
 * it.  Right after a power cycle the AP often ignores the first join (HW runs
 * 23-24): a failed join hands over to the manager, which retries with its
 * quick retry and backoff, so the radio is never left unconnected. */
int cz_wifi_restart(void)
{
    if (!be)
        return -CZ_ENODEV;
    if (!M.enabled)
        return -CZ_EPERM;
    int r = restart_radio();
    if (r)
        return r;
    if (M.user_disc || !have_auto_work())
        return 0;
    M.next_retry = 0;
    r = autoconnect(auto_enabled());
    if (r && r != -CZ_EPERM && !M.user_disc)
        kick_manager();
    return r;
}

/* ======================= manager thread ====================================== */
static void park_radio(const char *why)
{
    cz_mutex_lock(&op_lock);
    if (M.powered && !M.busy) {
        CZ_LOGI(TAG, "parking radio (%s)", why);
        power_locked(false);
    }
    cz_mutex_unlock(&op_lock);
}

static u32 idle_off_ms(void)
{
    int s = cz_setting_get_int("wifi.idle_off_s", 120);
    return s > 0 ? (u32)s * 1000u : 0;
}

/* One iteration of the manager state machine (also driven by host tests). */
static void mgr_step(u64 now)
{
    /* "check now" requests (wifi on, network saved): run soon unless connected */
    if (M.ev_kick) {
        M.ev_kick = false;
        if (M.enabled && !M.user_disc && !M.busy && have_auto_work() && !is_connected())
            M.next_retry = now;
    }
    if (M.ev_link_down) {
        M.ev_link_down = false;
        if (M.cache.state == CZ_WIFI_CONNECTED) {
            M.cache.state = CZ_WIFI_IDLE;
            M.cache.rssi = 0;
        }
        bump();
        if (M.enabled && !M.user_disc) {
            CZ_LOGI(TAG, "link lost: reconnecting");
            M.retry_n = 0;
            M.next_retry = now + 1000;      /* give the AP a moment */
        }
    }
    if (M.ev_link_up) {
        M.ev_link_up = false;
        bump();
    }
    /* The backend says the chip stopped working (no answers, no send credit):
     * restart it and rejoin.  A chip that keeps failing is retried with the
     * backoff, so a broken one does not spin. */
    if (M.ev_fault) {
        M.ev_fault = false;
        if (M.powered) {
            M.restarts++;
            CZ_LOGW(TAG, "radio stopped working (%s): restarting it", M.fault_why);
            cz_mutex_lock(&op_lock);
            power_locked(false);
            cz_mutex_unlock(&op_lock);
            bump();
            if (M.last_fault && now - M.last_fault < FAULT_AGAIN_MS)
                M.fault_n++;
            else
                M.fault_n = 0;
            M.last_fault = now;
            if (M.enabled && !M.user_disc && have_auto_work()) {
                M.retry_n = 0;
                M.next_retry = now + (M.fault_n ? backoff_ms(M.fault_n - 1) : FAULT_RETRY_MS);
            }
        }
    }
    if (M.next_retry && now >= M.next_retry) {
        M.next_retry = 0;
        if (M.enabled && !M.user_disc && !is_connected()) {
            int r = autoconnect(auto_enabled());
            if (r == 0) {
                M.retry_n = 0;
                M.quick_retried = false;
            } else if (r != -CZ_EPERM && r != -CZ_ENODEV && !M.user_disc && have_auto_work()) {
                /* An AP that did not answer our authentication (e.g. right
                 * after we left it, `wifi off` / `wifi on`) answers the next
                 * one: retry it once soon rather than after 5 s. */
                u32 d;
                if (r == -CZ_EHOSTUNREACH && !M.quick_retried) {
                    d = QUICK_RETRY_MS;
                    M.quick_retried = true;
                } else {
                    d = backoff_ms(M.retry_n++);
                }
                M.next_retry = cz_time_ms() + d;
                CZ_LOGI(TAG, "autoconnect failed (%s), retry in %u s", cz_wifi_strerror(r), (d + 999) / 1000);
                if (d >= PARK_BACKOFF_MS && idle_off_ms())
                    park_radio("no known network");
            }
        }
    }
    /* idle: radio on, not connected, nothing scheduled -> park it */
    u32 idle = idle_off_ms();
    if (idle && M.powered && !M.busy && !M.next_retry && now - M.last_activity >= idle && !is_connected())
        park_radio("idle");
}

/* ms until the next scheduled action, -1 = none */
static int mgr_next_wait(u64 now)
{
    u64 due = 0;
    if (M.next_retry)
        due = M.next_retry;
    u32 idle = idle_off_ms();
    if (idle && M.powered && !M.next_retry && M.cache.state != CZ_WIFI_CONNECTED) {
        u64 t = M.last_activity + idle;
        if (!due || t < due)
            due = t;
    }
    if (!due)
        return -1;
    if (due <= now)
        return 0;
    u64 d = due - now;
    return d > 3600000 ? 3600000 : (int)d;
}

static void mgr_thread(void *arg)
{
    /* Settings are loaded by the time CZ_INIT_APP runs (it posts boot_done). */
    for (int i = 0; i < 50 && !M.boot_done; i++)
        cz_sem_wait(&mgr_sem, 100);
    M.enabled = cz_setting_get_int("wifi.enabled", 1) != 0;
    M.last_activity = cz_time_ms();
    if (!M.enabled)
        M.cache.state = CZ_WIFI_OFF;
    else if (be && auto_enabled() && cz_wifi_saved_count() > 0)
        M.next_retry = cz_time_ms();     /* boot autoconnect */
    bump();
    for (;;) {
        int w = mgr_next_wait(cz_time_ms());
        if (w != 0)
            cz_sem_wait(&mgr_sem, w);
        mgr_step(cz_time_ms());
    }
}

static int wifi_mgr_init(void)
{
    cz_sem_init(&mgr_sem, 0);
    mgr_sem_ready = true;
    if (!be) {
        CZ_LOGI(TAG, "no WiFi backend on this platform");
        return 0;
    }
    if (!cz_thread_create("wifimgr", mgr_thread, NULL, 16 * 1024, CZ_PRIO_NORMAL))
        return -CZ_ENOMEM;
    return 0;
}
CZ_INIT(wifi_mgr_init, CZ_INIT_NET);

static int wifi_mgr_boot_done(void)
{
    M.boot_done = true;
    if (mgr_sem_ready)
        cz_sem_post(&mgr_sem);
    return 0;
}
CZ_INIT(wifi_mgr_boot_done, CZ_INIT_APP);
