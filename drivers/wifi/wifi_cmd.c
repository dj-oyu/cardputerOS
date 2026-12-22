/* `wifi` shell command (and the CZ_SELFTEST_WIFI boot test). */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/tty.h>
#include <cz/net.h>
#include <cz/wireless.h>
#include <cz/wifi_manager.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

extern int  cz_tty_printf(cz_tty_t *t, const char *fmt, ...) CZ_WEAK;
extern int  cz_net_info(cz_netinfo_t *info) CZ_WEAK;
extern int  cz_net_info6(cz_netinfo6_t *info) CZ_WEAK;
extern char *cz_ipaddr_to_str(const cz_ipaddr_t *a, char out[CZ_IPADDR_STRLEN]) CZ_WEAK;
extern void cz_ip_to_str(u32 ip_be, char out[16]) CZ_WEAK;

/* Print to the shell tty, or to the console when run without one. */
static void out(cz_tty_t *t, const char *fmt, ...) CZ_PRINTF(2, 3);
static void out(cz_tty_t *t, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (t && cz_tty_printf)
        cz_tty_printf(t, "%s", buf);
    else
        cz_printk("%s", buf);
}

static void ip_str(u32 ip, char s[16])
{
    if (cz_ip_to_str) {
        cz_ip_to_str(ip, s);
    } else {
        const u8 *b = (const u8 *)&ip;
        snprintf(s, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    }
}

static int show_status(cz_tty_t *t)
{
    cz_wifi_status_t st;
    cz_wifi_status(&st);
    out(t, "WiFi %s (backend %s, power save %s)\n", cz_wifi_is_enabled() ? "on" : "off",
        cz_wifi_backend_name(), cz_setting_get_int("wifi.powersave", 1) ? "on" : "off");
    if (st.state == CZ_WIFI_CONNECTED)
        out(t, "state: connected to \"%s\" ch %u, %d dBm (%d/4)\n", st.ssid, st.channel, st.rssi,
            cz_wifi_rssi_bars(st.rssi));
    else
        out(t, "state: %s\n", cz_wifi_state_name(st.state));
    if (cz_wifi_last_error())
        out(t, "last error: %s\n", cz_wifi_strerror(cz_wifi_last_error()));
    if (cz_net_info) {
        cz_netinfo_t ni;
        memset(&ni, 0, sizeof(ni));
        if (cz_net_info(&ni) == 0 && ni.up) {
            char ip[16], gw[16];
            ip_str(ni.ip, ip);
            ip_str(ni.gw, gw);
            if (ni.has_ip)
                out(t, "ip: %s gw %s\n", ip, gw);
            else
                out(t, "ip: (waiting for DHCP)\n");
        }
        cz_netinfo6_t n6;
        if (cz_net_info6 && ni.up && cz_net_info6(&n6) == 0)
            for (int i = 0; i < n6.naddr; i++) {
                char ip6[CZ_IPADDR_STRLEN];
                out(t, "ipv6: %s\n", cz_ipaddr_to_str(&n6.addr[i], ip6));
            }
    }
    out(t, "saved networks: %d\n", cz_wifi_saved_count());
    return 0;
}

static int do_scan(cz_tty_t *t)
{
    static cz_wifi_ap_t ap[32];
    out(t, "scanning...\n");
    int n = cz_wifi_scan(ap, 32, 10000);
    if (n < 0) {
        out(t, "wifi: scan failed: %s\n", cz_wifi_strerror(n));
        return 1;
    }
    out(t, " # %-32s  ch rssi sec\n", "SSID");
    for (int i = 0; i < n; i++)
        out(t, "%2d %-32s %3u %4d %-4s%s\n", i + 1, ap[i].ssid, ap[i].channel, ap[i].rssi,
            cz_wifi_sec_name(ap[i].security), cz_wifi_is_saved(ap[i].ssid) ? " saved" : "");
    out(t, "%d network%s\n", n, n == 1 ? "" : "s");
    return 0;
}

static void out_lines(cz_tty_t *t, char *buf)
{
    for (char *line = buf; *line;) {          /* out() formats into 256 bytes */
        char *nl = strchr(line, '\n');
        int len = nl ? (int)(nl - line) : (int)strlen(line);
        out(t, "%.*s\n", len > 240 ? 240 : len, line);
        line += len + (nl ? 1 : 0);
    }
}

static int do_info(cz_tty_t *t)
{
    static char buf[1024];
    cz_wifi_info(buf, sizeof(buf));
    out_lines(t, buf);
    return 0;
}

static int do_counters(cz_tty_t *t)
{
    char *buf = cz_malloc(4096);
    if (!buf)
        return 1;
    buf[0] = 0;
    int r = cz_wifi_counters(buf, 4096);
    if (r == -CZ_ENOSYS)
        out(t, "wifi: the %s backend has no firmware counters\n", cz_wifi_backend_name());
    else if (r < 0)
        out(t, "wifi: no firmware counters (%s)\n", cz_wifi_strerror(r));
    else
        out_lines(t, buf);
    cz_free(buf);
    return r < 0;
}

/* Bring-up check: radio on WITHOUT saving wifi.enabled (a radio that hangs
 * must not come back at the next boot), chip info, one scan, then the radio
 * goes back to the state it had (off, enabled or not).  If the radio is
 * already powered it only reports and scans. */
static int do_test(cz_tty_t *t)
{
    bool was_powered = cz_wifi_is_powered(), was_enabled = cz_wifi_is_enabled();
    u64 t0 = cz_time_ms();
    if (!was_powered) {
        out(t, "wifi test: powering the radio on (setting not saved)...\n");
        int r = cz_wifi_power(true);
        if (r) {
            out(t, "wifi test: power on failed after %llu ms: %s (%d)\n",
                (unsigned long long)(cz_time_ms() - t0), cz_wifi_strerror(r), r);
            if (was_enabled)
                cz_wifi_radio_off();
            else
                cz_wifi_power(false);
            return 1;
        }
        out(t, "radio up in %llu ms\n", (unsigned long long)(cz_time_ms() - t0));
    }
    do_info(t);
    int rc = do_scan(t);
    if (!was_powered) {
        if (was_enabled)
            cz_wifi_radio_off();
        else
            cz_wifi_power(false);
        out(t, "radio off\n");
    }
    return rc;
}

static int do_connect(cz_tty_t *t, const char *ssid, const char *pass)
{
    out(t, "connecting to \"%s\"...\n", ssid);
    int r = cz_wifi_connect(ssid, pass, 20000);
    if (r) {
        out(t, "wifi: connect failed: %s\n", cz_wifi_strerror(r));
        return 1;
    }
    cz_wifi_status_t st;
    cz_wifi_status(&st);
    out(t, "connected to \"%s\" (ch %u, %d dBm)\n", st.ssid, st.channel, st.rssi);
    /* remember networks the user joined explicitly */
    if (pass || !cz_wifi_is_saved(ssid)) {
        char pw[65] = "";
        if (pass)
            strncpy(pw, pass, 64);
        if (cz_wifi_save_network(ssid, pw) == 0)
            out(t, "saved \"%s\"\n", ssid);
    }
    return 0;
}

static int do_list(cz_tty_t *t)
{
    int n = cz_wifi_saved_count();
    char ssid[33];
    for (int i = 0; i < n; i++)
        if (cz_wifi_saved_get(i, ssid) == 0)
            out(t, "%d %s\n", i + 1, ssid);
    if (!n)
        out(t, "no saved networks\n");
    return 0;
}

static int usage(cz_tty_t *t)
{
    out(t, "usage: wifi [status|on|off|scan|connect <ssid> [pass]|disconnect|restart|\n"
           "             save [<ssid> [pass]]|forget <ssid>|list|ps on|off|info|counters|\n"
           "             iovar <name> [value]|debug <0-3>|\n"
           "             test (on without saving, info, scan, off)]\n");
    return 2;
}

static int cmd_wifi(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    if (!cz_wifi_has_backend() && strcmp(sub, "list") && strcmp(sub, "forget") && strcmp(sub, "save")) {
        out(t, "wifi: no WiFi hardware/backend on this platform\n");
        return 1;
    }
    if (!strcmp(sub, "status"))
        return show_status(t);
    if (!strcmp(sub, "on") || !strcmp(sub, "off")) {
        bool on = sub[1] == 'n';
        int r = cz_wifi_set_enabled(on);
        if (r) {
            out(t, "wifi: %s failed: %s\n", sub, cz_wifi_strerror(r));
            return 1;
        }
        out(t, "WiFi %s\n", on ? "on" : "off");
        return 0;
    }
    if (!strcmp(sub, "scan"))
        return do_scan(t);
    if (!strcmp(sub, "test"))
        return do_test(t);
    if (!strcmp(sub, "connect")) {
        if (argc < 3 || argc > 4)
            return usage(t);
        return do_connect(t, argv[2], argc > 3 ? argv[3] : NULL);
    }
    if (!strcmp(sub, "disconnect")) {
        int r = cz_wifi_disconnect();
        if (r)
            out(t, "wifi: disconnect: %s\n", cz_wifi_strerror(r));
        else
            out(t, "disconnected\n");
        return r ? 1 : 0;
    }
    if (!strcmp(sub, "restart")) {
        out(t, "restarting the radio...\n");
        int r = cz_wifi_restart();
        if (!cz_wifi_is_powered()) {
            out(t, "wifi: restart: %s\n", cz_wifi_strerror(r));
            return 1;
        }
        cz_wifi_status_t st;
        cz_wifi_status_cached(&st);
        if (st.state == CZ_WIFI_CONNECTED)
            out(t, "restarted, connected to %s\n", st.ssid);
        else if (r)
            out(t, "restarted, not connected yet (%s): retrying in the background\n", cz_wifi_strerror(r));
        else
            out(t, "restarted, not connected\n");
        return 0;
    }
    if (!strcmp(sub, "save")) {
        int r;
        if (argc >= 3)
            r = cz_wifi_save_network(argv[2], argc > 3 ? argv[3] : "");
        else
            r = cz_wifi_save_current();     /* current link, with the password used */
        if (r)
            out(t, "wifi: save failed: %s\n", r == -CZ_ENOTCONN ? "not connected (wifi save <ssid> [pass])"
                                                                 : cz_wifi_strerror(r));
        else
            out(t, "saved\n");
        return r ? 1 : 0;
    }
    if (!strcmp(sub, "forget")) {
        if (argc != 3)
            return usage(t);
        int r = cz_wifi_forget_network(argv[2]);
        if (r)
            out(t, "wifi: %s: not saved\n", argv[2]);
        else
            out(t, "forgot %s\n", argv[2]);
        return r ? 1 : 0;
    }
    if (!strcmp(sub, "list"))
        return do_list(t);
    if (!strcmp(sub, "ps")) {
        if (argc != 3 || (strcmp(argv[2], "on") && strcmp(argv[2], "off")))
            return usage(t);
        bool on = !strcmp(argv[2], "on");
        cz_setting_set_int("wifi.powersave", on);
        cz_settings_save();
        int r = cz_wifi_set_powersave(on);
        out(t, "power save %s%s\n", on ? "on" : "off", r ? " (applies on next connect)" : "");
        return 0;
    }
    if (!strcmp(sub, "info"))
        return do_info(t);
    if (!strcmp(sub, "counters"))
        return do_counters(t);
    if (!strcmp(sub, "iovar") && (argc == 3 || argc == 4)) {
        u32 v = argc == 4 ? (u32)strtoul(argv[3], NULL, 0) : 0;
        int r = cz_wifi_iovar(argv[2], argc == 4, &v);
        if (r == -CZ_ENOSYS) {
            out(t, "wifi: the %s backend has no firmware variables\n", cz_wifi_backend_name());
            return 1;
        }
        if (r < 0) {
            out(t, "wifi iovar %s: %s\n", argv[2], cz_wifi_strerror(r));
            return 1;
        }
        out(t, "%s = %u (0x%x)\n", argv[2], (unsigned)v, (unsigned)v);
        return 0;
    }
    if (!strcmp(sub, "debug")) {
        if (argc != 3)
            return usage(t);
        int lvl = atoi(argv[2]);
        cz_setting_set_int("wifi.debug", lvl);
        cz_wifi_set_debug(lvl);
        out(t, "wifi debug level %d\n", lvl);
        return 0;
    }
    return usage(t);
}
CZ_SHELL_CMD(wifi, "wifi [on|off|scan|connect <ssid> [pass]|disconnect|restart|status|save|forget|list|ps on|off|info] - WiFi",
             cmd_wifi);

#ifdef CZ_SELFTEST_WIFI
/* Boot self test for the emulator (needs `czrun --net`): scan, wrong password,
 * unknown SSID, connect, link + DHCP, disconnect, autoconnect. Ends with
 * "wifitest: PASS" or "wifitest: FAIL (n)". */
static int st_fail;
static void st_check(bool ok, const char *what, int r)
{
    CZ_LOGI("wifitest", "%s %s (%d)", ok ? "ok  " : "FAIL", what, r);
    if (!ok)
        st_fail++;
}

static void selftest_thread(void *arg)
{
    cz_sleep_ms(1500);
    CZ_LOGI("wifitest", "begin (backend %s)", cz_wifi_backend_name());
    cz_wifi_set_enabled(true);
    static cz_wifi_ap_t ap[16];
    int n = cz_wifi_scan(ap, 16, 10000);
    bool found = false;
    for (int i = 0; i < n; i++)
        if (!strcmp(ap[i].ssid, "CardputerNet") && ap[i].security == CZ_WIFI_SEC_WPA2)
            found = true;
    st_check(n >= 2 && found, "scan sees CardputerNet (WPA2)", n);
    int r = cz_wifi_connect("CardputerNet", "wrongpass", 10000);
    st_check(r == -CZ_EAUTH, "wrong password rejected", r);
    r = cz_wifi_connect("NoSuchNet", "whatever1", 10000);
    st_check(r == -CZ_ENOENT, "unknown SSID", r);
    char *a2[] = {"wifi", "connect", "CardputerNet", "cardputer"};
    cmd_wifi(NULL, 4, a2);
    cz_wifi_status_t st;
    cz_wifi_status(&st);
    st_check(st.state == CZ_WIFI_CONNECTED && !strcmp(st.ssid, "CardputerNet"), "connected", st.state);
    st_check(cz_wifi_is_saved("CardputerNet"), "network saved", 0);
    bool ip = false;
    for (int i = 0; i < 100 && !ip; i++) {
        cz_netinfo_t ni;
        if (cz_net_info && cz_net_info(&ni) == 0 && ni.has_ip)
            ip = true;
        else
            cz_sleep_ms(100);
    }
    st_check(ip || !cz_net_info, "DHCP lease", ip);
    char *a3[] = {"wifi", "status"};
    cmd_wifi(NULL, 2, a3);
    r = cz_wifi_disconnect();
    cz_wifi_status(&st);
    st_check(r == 0 && st.state != CZ_WIFI_CONNECTED, "disconnect", r);
    r = cz_wifi_autoconnect();
    cz_wifi_status(&st);
    st_check(r == 0 && st.state == CZ_WIFI_CONNECTED, "autoconnect", r);
    char *a6[] = {"wifi", "info"};
    cmd_wifi(NULL, 2, a6);
    if (st_fail)
        CZ_LOGE("wifitest", "FAIL (%d)", st_fail);
    else
        CZ_LOGI("wifitest", "PASS");
}

static int wifi_selftest(void)
{
    cz_thread_create("wifitest", selftest_thread, NULL, 16 * 1024, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(wifi_selftest, CZ_INIT_APP);
#endif
