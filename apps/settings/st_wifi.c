/* Settings > WiFi: power, status, scan + connect (password entry), saved
 * networks (forget), auto-connect, hidden networks. */
#include "settings.h"
#include <cz/wireless.h>
#include <cz/wifi_manager.h>
#include <cz/net.h>
#include <string.h>
#include <stdio.h>

enum { R_POWER = 1, R_STATUS, R_IP, R_SCAN, R_SAVED, R_HIDDEN, R_DISCONNECT, R_AUTO, R_PSAVE, R_MAC, R_IP6, R_NA,
       R_AP = 100 };

#define MAX_APS   32
#define MAX_SAVED 16

static cz_wifi_ap_t aps[MAX_APS];
static int naps;
static int scan_err;
static char saved[MAX_SAVED][33];
static int nsaved;

/* ----------------------------------------------------------- state ------- */
static bool have_wifi(void)
{
    if (!AK_HAVE(cz_wifi_status) || !AK_HAVE(cz_wifi_power))
        return false;
    return !AK_HAVE(cz_wifi_has_backend) || cz_wifi_has_backend();
}

static void status(cz_wifi_status_t *s)
{
    memset(s, 0, sizeof *s);
    s->state = CZ_WIFI_OFF;
    /* never blocks: refreshes the manager's cache when the radio is idle */
    if (AK_HAVE(cz_wifi_status) && cz_wifi_status(s) < 0)
        s->state = CZ_WIFI_OFF;
}

/* Saved networks live in the WiFi manager ("wifi.net.N.*"). */
static void saved_load(void)
{
    nsaved = 0;
    if (!AK_HAVE(cz_wifi_saved_count) || !AK_HAVE(cz_wifi_saved_get))
        return;
    int n = cz_wifi_saved_count();
    for (int i = 0; i < n && nsaved < MAX_SAVED; i++)
        if (cz_wifi_saved_get(i, saved[nsaved]) == 0)
            nsaved++;
}

static bool is_saved(const char *ssid)
{
    if (AK_HAVE(cz_wifi_is_saved))
        return cz_wifi_is_saved(ssid);
    return false;
}

static void forget(const char *ssid)
{
    if (AK_HAVE(cz_wifi_forget_network))
        cz_wifi_forget_network(ssid);
}

static const char *wifi_err(int r)
{
    if (AK_HAVE(cz_wifi_strerror))
        return cz_wifi_strerror(r);
    return r == -CZ_EAUTH ? "wrong password?" : r == -CZ_ETIMEDOUT ? "no answer (timeout)"
         : r == -CZ_EHOSTUNREACH ? "the access point did not answer"
         : r == -CZ_ENOENT ? "network not found" : "connection failed";
}

/* ------------------------------------------------------------ jobs ------- */
static int autoconnect_job(void *arg)
{
    (void)arg;
    return cz_wifi_autoconnect();
}

static int power_job(void *arg)
{
    bool on = arg != NULL;
    if (AK_HAVE(cz_wifi_set_enabled))
        return cz_wifi_set_enabled(on);      /* persists wifi.enabled + autoconnect */
    int r = cz_wifi_power(on);
    if (r >= 0)
        st_set_int("wifi.enabled", on);
    return r;
}

static int scan_job(void *arg)
{
    (void)arg;
    int n = cz_wifi_scan(aps, MAX_APS, 6000);
    if (n < 0)
        return n;
    naps = n;
    return n;
}

static struct {
    char ssid[33];
    char pass[65];
    bool use_saved;
} conn;

static int connect_job(void *arg)
{
    (void)arg;
    int r = cz_wifi_connect(conn.ssid, conn.use_saved ? NULL : conn.pass, 20000);
    if (r < 0)
        return r;
    /* wait for DHCP so we can show the address */
    char ip[AK_IP_STR];
    for (int i = 0; i < 50 && !ak_ip_string(ip, sizeof ip); i++)
        cz_sleep_ms(200);
    return 0;
}

static void connect_to(const char *ssid, int security, bool known)
{
    snprintf(conn.ssid, sizeof conn.ssid, "%s", ssid);
    conn.pass[0] = 0;
    conn.use_saved = false;
    if (security != CZ_WIFI_SEC_OPEN) {
        if (known && is_saved(ssid)) {
            conn.use_saved = true;
        } else {
            for (;;) {
                if (ak_input("WiFi password", ssid, conn.pass, sizeof conn.pass, true) < 0)
                    return;
                if (security == CZ_WIFI_SEC_WEP || strlen(conn.pass) >= 8)
                    break;
                ak_message("WiFi", "The password must have at least 8 characters.");
                if (cz_ui_should_quit())
                    return;
            }
        }
    }
    char msg[64];
    snprintf(msg, sizeof msg, "Connecting to %s...", ssid);
    int r = ak_job_run("WiFi", msg, connect_job, NULL, 4000);
    if (r < 0 && conn.use_saved && security != CZ_WIFI_SEC_OPEN && !cz_ui_should_quit()) {
        /* stored credentials did not work: ask for the password */
        conn.use_saved = false;
        if (ak_input("WiFi password", ssid, conn.pass, sizeof conn.pass, true) < 0)
            return;
        r = ak_job_run("WiFi", msg, connect_job, NULL, 4000);
    }
    if (r >= 0) {
        if (!conn.use_saved && AK_HAVE(cz_wifi_save_network))
            cz_wifi_save_network(ssid, security == CZ_WIFI_SEC_OPEN ? "" : conn.pass);
        char ip[AK_IP_STR];
        if (ak_ip_string(ip, sizeof ip))
            snprintf(msg, sizeof msg, "Connected: %s", ip);
        else
            snprintf(msg, sizeof msg, "Connected to %s", ssid);
        ak_toast(msg);
    } else {
        char text[128];
        snprintf(text, sizeof text, "Could not connect to %s:\n%s (%d)", ssid, wifi_err(r), r);
        ak_message("WiFi", text);
    }
    memset(conn.pass, 0, sizeof conn.pass);
}

/* ----------------------------------------------------------- scan page --- */
static int ap_cmp_idx[MAX_APS];

static void sort_aps(void)
{
    /* dedupe by SSID (keep the strongest), drop hidden ones, sort by RSSI */
    int n = 0;
    for (int i = 0; i < naps; i++) {
        if (!aps[i].ssid[0])
            continue;
        int dup = -1;
        for (int j = 0; j < n; j++)
            if (!strcmp(aps[ap_cmp_idx[j]].ssid, aps[i].ssid))
                dup = j;
        if (dup >= 0) {
            if (aps[i].rssi > aps[ap_cmp_idx[dup]].rssi)
                ap_cmp_idx[dup] = i;
            continue;
        }
        ap_cmp_idx[n++] = i;
    }
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && aps[ap_cmp_idx[j]].rssi > aps[ap_cmp_idx[j - 1]].rssi; j--) {
            int t = ap_cmp_idx[j];
            ap_cmp_idx[j] = ap_cmp_idx[j - 1];
            ap_cmp_idx[j - 1] = t;
        }
    for (int i = n; i < MAX_APS; i++)
        ap_cmp_idx[i] = -1;
}

static void scan_build(ak_page_t *p)
{
    ak_page_clear(p);
    cz_wifi_status_t s;
    status(&s);
    for (int k = 0; k < MAX_APS && ap_cmp_idx[k] >= 0; k++) {
        const cz_wifi_ap_t *a = &aps[ap_cmp_idx[k]];
        ak_row_t *r = ak_row_add(p, AK_ROW_ACTION, R_AP + ap_cmp_idx[k], a->ssid);
        r->bars = (i8)ak_rssi_bars(a->rssi);
        r->lock = a->security != CZ_WIFI_SEC_OPEN;
        if (s.state == CZ_WIFI_CONNECTED && !strcmp(s.ssid, a->ssid)) {
            r->on = true;
            ak_row_value(r, "connected");
        } else if (is_saved(a->ssid)) {
            ak_row_value(r, "saved");
        }
    }
    p->empty_text = scan_err < 0 ? "Scan failed" : "No networks found";
}

static void do_scan(ak_page_t *p)
{
    naps = 0;
    scan_err = ak_job_run("WiFi", "Scanning for networks...", scan_job, NULL, 2500);
    if (scan_err < 0)
        naps = 0;
    sort_aps();
    saved_load();
    p->sel = 0;
    p->top = 0;
}

static int scan_enter(ak_page_t *p, ak_row_t *r)
{
    if (r->id < R_AP)
        return AK_STAY;
    cz_wifi_ap_t ap = aps[r->id - R_AP];
    cz_wifi_status_t s;
    status(&s);
    if (s.state == CZ_WIFI_CONNECTED && !strcmp(s.ssid, ap.ssid)) {
        static const char *const items[] = { "Disconnect", "Forget network", "Cancel" };
        int c = ak_menu(ap.ssid, items, 3, 2);
        if (c == 0 || c == 1)
            cz_wifi_disconnect();
        if (c == 1)
            forget(ap.ssid);
        return AK_STAY;
    }
    connect_to(ap.ssid, ap.security, true);
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static bool scan_key(ak_page_t *p, ak_row_t *r, const cz_key_event_t *k, int *res)
{
    if (k->action != CZ_KEY_PRESSED || (k->ch != 'r' && k->ch != 'R'))
        return false;
    do_scan(p);
    ak_page_invalidate(p);
    return true;
}

static ak_page_t scan_page = {
    .title = "WiFi networks",
    .hint = "Enter: connect   R: rescan   Esc: back",
    .tick_ms = 3000,
    .build = scan_build,
    .on_enter = scan_enter,
    .on_key = scan_key,
};

static int run_scan(void)
{
    do_scan(&scan_page);
    if (cz_ui_should_quit())
        return AK_QUIT;
    return ak_page_run(&scan_page);
}

/* ---------------------------------------------------------- saved page --- */
static void saved_build(ak_page_t *p)
{
    ak_page_clear(p);
    saved_load();
    cz_wifi_status_t s;
    status(&s);
    for (int i = 0; i < nsaved; i++) {
        ak_row_t *r = ak_row_add(p, AK_ROW_ACTION, i, saved[i]);
        r->icon = AK_IC_WIFI;
        if (s.state == CZ_WIFI_CONNECTED && !strcmp(s.ssid, saved[i])) {
            r->on = true;
            ak_row_value(r, "connected");
        }
    }
    p->empty_text = "No saved networks";
}

static int saved_enter(ak_page_t *p, ak_row_t *r)
{
    char ssid[33];
    snprintf(ssid, sizeof ssid, "%s", r->label);
    static const char *const items[] = { "Connect", "Forget network", "Cancel" };
    int c = ak_menu(ssid, items, 3, 0);
    if (c == 0) {
        connect_to(ssid, CZ_WIFI_SEC_WPA2, true);
    } else if (c == 1) {
        char q[80];
        snprintf(q, sizeof q, "Forget %s?", ssid);
        if (ak_confirm("WiFi", q)) {
            cz_wifi_status_t s;
            status(&s);
            if (s.state == CZ_WIFI_CONNECTED && !strcmp(s.ssid, ssid))
                cz_wifi_disconnect();
            forget(ssid);
            ak_toast("Network forgotten");
        }
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static bool saved_key(ak_page_t *p, ak_row_t *r, const cz_key_event_t *k, int *res)
{
    if (!r || k->action != CZ_KEY_PRESSED || !(k->code == CZ_KEY_DELETE || k->ch == 'f' || k->ch == 'd'))
        return false;
    char q[80];
    snprintf(q, sizeof q, "Forget %s?", r->label);
    if (ak_confirm("WiFi", q))
        forget(r->label);
    ak_page_invalidate(p);
    return true;
}

static ak_page_t saved_page = {
    .title = "Saved networks",
    .hint = "Enter: options   D: forget   Esc: back",
    .build = saved_build,
    .on_enter = saved_enter,
    .on_key = saved_key,
};

/* ----------------------------------------------------------- main page --- */
static void build(ak_page_t *p)
{
    ak_page_clear(p);
    if (!have_wifi()) {
        ak_row_t *r = ak_row_add(p, AK_ROW_INFO, R_NA, "WiFi");
        ak_row_value(r, "not available");
        r->disabled = true;
        return;
    }
    cz_wifi_status_t s;
    status(&s);
    bool on = s.state != CZ_WIFI_OFF;
    ak_row_t *r = ak_row_add(p, AK_ROW_TOGGLE, R_POWER, "WiFi");
    r->on = on;
    if (on) {
        char ip[AK_IP_STR];
        bool has_ip = ak_ip_string(ip, sizeof ip);
        cz_netinfo6_t v6;
        bool has_ip6 = AK_HAVE(cz_net_info6) && cz_net_info6(&v6) == 0 && v6.has_ip6;
        r = ak_row_add(p, AK_ROW_INFO, R_STATUS, "Status");
        switch (s.state) {
        case CZ_WIFI_CONNECTED:
            snprintf(r->label, sizeof r->label, "%s", s.ssid);
            r->icon = AK_IC_WIFI;
            r->bars = (i8)ak_rssi_bars(s.rssi);
            ak_row_value(r, "%s", has_ip || has_ip6 ? "connected" : "getting IP...");
            break;
        case CZ_WIFI_CONNECTING:
            ak_row_value(r, "connecting %s", s.ssid);
            break;
        case CZ_WIFI_SCANNING:
            ak_row_value(r, "scanning...");
            break;
        case CZ_WIFI_FAILED:
            ak_row_value(r, "connection failed");
            break;
        default:
            ak_row_value(r, "not connected");
            break;
        }
        if (has_ip && s.state == CZ_WIFI_CONNECTED) {
            r = ak_row_add(p, AK_ROW_INFO, R_IP, "IP address");
            ak_row_value(r, "%s", ip);
        }
        if (has_ip6 && s.state == CZ_WIFI_CONNECTED) {
            char a[CZ_IPADDR_STRLEN];
            r = ak_row_add(p, AK_ROW_INFO, R_IP6, "IPv6");
            ak_row_value(r, "%s", cz_ipaddr_to_str(&v6.addr[0], a));
        }
        ak_row_add(p, AK_ROW_NAV, R_SCAN, "Available networks");
        saved_load();
        r = ak_row_add(p, AK_ROW_NAV, R_SAVED, "Saved networks");
        ak_row_value(r, "%d", nsaved);
        ak_row_add(p, AK_ROW_ACTION, R_HIDDEN, "Add hidden network");
        if (s.state == CZ_WIFI_CONNECTED || s.state == CZ_WIFI_CONNECTING)
            ak_row_add(p, AK_ROW_ACTION, R_DISCONNECT, "Disconnect");
    }
    if (on) {
        /* wifi.autoconnect=0: only re-join a network the user chose (wifi manager) */
        r = ak_row_add(p, AK_ROW_TOGGLE, R_AUTO, "Join saved networks");
        r->on = cz_setting_get_int("wifi.autoconnect", 1) != 0;
        r = ak_row_add(p, AK_ROW_TOGGLE, R_PSAVE, "Power saving");
        r->on = cz_setting_get_int("wifi.powersave", 1) != 0;
        r->disabled = !AK_HAVE(cz_wifi_set_powersave);
    }
    if (AK_HAVE(cz_net_info)) {
        cz_netinfo_t ni;
        memset(&ni, 0, sizeof ni);
        if (cz_net_info(&ni) >= 0 && (ni.mac[0] | ni.mac[1] | ni.mac[2] | ni.mac[3] | ni.mac[4] | ni.mac[5])) {
            r = ak_row_add(p, AK_ROW_INFO, R_MAC, "MAC address");
            ak_row_value(r, "%02X:%02X:%02X:%02X:%02X:%02X", ni.mac[0], ni.mac[1], ni.mac[2], ni.mac[3],
                         ni.mac[4], ni.mac[5]);
        }
    }
}

static void adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    bool on = dir == 0 ? !r->on : dir > 0;
    if (r->id == R_POWER) {
        if (on == r->on)
            return;
        int res = ak_job_run("WiFi", on ? "Turning WiFi on..." : "Turning WiFi off...", power_job,
                             on ? (void *)1 : NULL, on ? 1500 : 300);
        if (res < 0)
            ak_message("WiFi", on ? "Could not turn WiFi on." : "Could not turn WiFi off.");
        ak_page_invalidate(p);
    } else if (r->id == R_AUTO) {
        st_set_int("wifi.autoconnect", on);
        cz_wifi_status_t st;
        status(&st);
        /* join the best saved network now (scan + connect: blocking, run as a job) */
        if (on && AK_HAVE(cz_wifi_autoconnect) && st.state != CZ_WIFI_CONNECTED && nsaved > 0) {
            if (ak_job_run("WiFi", "Looking for saved networks...", autoconnect_job, NULL, 3000) >= 0)
                ak_toast("Connected");
            ak_page_invalidate(p);
        }
    } else if (r->id == R_PSAVE) {
        st_set_int("wifi.powersave", on);
        cz_wifi_set_powersave(on);
    }
}

static int add_hidden(void)
{
    char ssid[33] = "";
    if (ak_input("Hidden network", "Network name (SSID)", ssid, sizeof ssid, false) <= 0)
        return AK_STAY;
    static const char *const sec[] = { "WPA/WPA2 (password)", "Open (no password)" };
    int c = ak_menu("Security", sec, 2, 0);
    if (c < 0)
        return AK_STAY;
    connect_to(ssid, c == 0 ? CZ_WIFI_SEC_WPA2 : CZ_WIFI_SEC_OPEN, false);
    return AK_STAY;
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    int res = AK_STAY;
    switch (r->id) {
    case R_SCAN:
        res = run_scan();
        break;
    case R_SAVED:
        res = ak_page_run(&saved_page);
        break;
    case R_HIDDEN:
        res = add_hidden();
        break;
    case R_DISCONNECT:
        if (AK_HAVE(cz_wifi_disconnect))
            cz_wifi_disconnect();
        break;
    }
    if (res == AK_QUIT || cz_ui_should_quit())
        return AK_QUIT;
    return AK_STAY;
}

static ak_page_t page = {
    .title = "WiFi",
    .hint = ST_HINT_LIST,
    .tick_ms = 1000,
    .build = build,
    .on_adjust = adjust,
    .on_enter = enter,
};

int st_wifi_run(void)
{
    return ak_page_run(&page);
}

void st_wifi_summary(char *out, size_t n)
{
    if (!have_wifi()) {
        snprintf(out, n, "n/a");
        return;
    }
    cz_wifi_status_t s;
    status(&s);
    if (s.state == CZ_WIFI_CONNECTED)
        snprintf(out, n, "%s", s.ssid);
    else if (s.state == CZ_WIFI_OFF)
        snprintf(out, n, "Off");
    else if (s.state == CZ_WIFI_CONNECTING)
        snprintf(out, n, "Connecting");
    else
        snprintf(out, n, "On");
}
