/* Rows of Settings > About (device identity, OS, CPU, memory, addresses). */
#include "appkit.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <cz/soc.h>
#include <cz/net.h>
#include <cz/wireless.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>

enum { R_DEVICE = 1, R_VERSION, R_BUILD, R_UPTIME, R_CPU, R_TEMP, R_MEM, R_THREADS, R_BOARD, R_SERIAL,
       R_IP, R_MAC, R_BTADDR, R_H_SYS, R_H_HW, R_H_NET, R_BUILDID };

/* services/update (optional): build id stamped by tools/build.py */
extern const char *cz_build_id(void) __attribute__((weak));

static void version_parts(char *ver, size_t vn, char *built, size_t bn)
{
    const char *v = cz_version_string;
    const char *sp = strchr(v, ' ');
    const char *par = strchr(v, '(');
    const char *start = sp ? sp + 1 : v;
    size_t l = par && par > start ? (size_t)(par - start) : strlen(start);
    while (l && start[l - 1] == ' ')
        l--;
    snprintf(ver, vn, "%.*s", (int)l, start);
    built[0] = 0;
    if (par) {
        const char *e = strchr(par, ')');
        snprintf(built, bn, "%.*s", e ? (int)(e - par - 1) : (int)strlen(par + 1), par + 1);
    }
}

void ak_about_build(ak_page_t *p)
{
    ak_page_clear(p);
    ak_row_t *r;
    char ver[32], built[40];
    version_parts(ver, sizeof ver, built, sizeof built);

    ak_row_add(p, AK_ROW_HEADER, R_H_SYS, "SYSTEM");
    r = ak_row_add(p, AK_ROW_INFO, R_DEVICE, "Device");
    switch (cz_platform()) {
    case CZ_PLATFORM_HW: ak_row_value(r, "M5Stack Cardputer Zero"); break;
    case CZ_PLATFORM_EMU: ak_row_value(r, "CardputerZero emulator"); break;
    case CZ_PLATFORM_QEMU: ak_row_value(r, "QEMU (headless)"); break;
    default: ak_row_value(r, "unknown"); break;
    }
    r = ak_row_add(p, AK_ROW_INFO, R_VERSION, "CardputerOS");
    ak_row_value(r, "%s", ver);
    if (built[0]) {
        r = ak_row_add(p, AK_ROW_INFO, R_BUILD, "Built");
        ak_row_value(r, "%s", built);
    }
    if (AK_HAVE(cz_build_id)) {
        r = ak_row_add(p, AK_ROW_INFO, R_BUILDID, "Build ID");
        ak_row_value(r, "%s", cz_build_id());
    }
    r = ak_row_add(p, AK_ROW_INFO, R_UPTIME, "Uptime");
    ak_fmt_uptime(r->value, sizeof r->value, cz_time_ms() / 1000);

    ak_row_add(p, AK_ROW_HEADER, R_H_HW, "HARDWARE");
    int mhz = ak_cpu_mhz();
    r = ak_row_add(p, AK_ROW_INFO, R_CPU, "CPU");
    if (mhz > 0)
        ak_row_value(r, "Cortex-A53 @ %d MHz", mhz);
    else
        ak_row_value(r, "Cortex-A53 (RP3A0)");
    int mc = ak_cpu_temp_mc();
    if (mc != INT_MIN) {
        r = ak_row_add(p, AK_ROW_INFO, R_TEMP, "Temperature");
        ak_row_value(r, "%d.%d C", mc / 1000, (mc % 1000) / 100);
    }
    cz_heap_stats_t hs;
    memset(&hs, 0, sizeof hs);
    cz_heap_stats(&hs);
    if (hs.total) {
        char u[16], t[16];
        ak_fmt_size(u, sizeof u, hs.used);
        ak_fmt_size(t, sizeof t, hs.total);
        r = ak_row_add(p, AK_ROW_METER, R_MEM, "Memory");
        r->pct = (i16)((u64)hs.used * 100 / hs.total);
        ak_row_value(r, "%s / %s", u, t);
    }
    cz_thread_info_t ti[32];
    int nt = cz_thread_list(ti, 32);
    if (nt > 0) {
        r = ak_row_add(p, AK_ROW_INFO, R_THREADS, "Threads");
        ak_row_value(r, "%d", nt);
    }
    u32 rev;
    if (AK_HAVE(cz_mbox_get_board_revision) && cz_mbox_get_board_revision(&rev) >= 0 && rev) {
        r = ak_row_add(p, AK_ROW_INFO, R_BOARD, "Board revision");
        ak_row_value(r, "%06x", (unsigned)rev);
    }
    u64 serial;
    if (AK_HAVE(cz_mbox_get_board_serial) && cz_mbox_get_board_serial(&serial) >= 0 && serial) {
        r = ak_row_add(p, AK_ROW_INFO, R_SERIAL, "Serial");
        ak_row_value(r, "%016llx", (unsigned long long)serial);
    }

    ak_row_add(p, AK_ROW_HEADER, R_H_NET, "NETWORK");
    char ip[AK_IP_STR];
    r = ak_row_add(p, AK_ROW_INFO, R_IP, "IP address");
    if (ak_ip_string(ip, sizeof ip))
        ak_row_value(r, "%s", ip);
    else
        ak_row_value(r, "not connected");
    u8 mac[6] = { 0 };
    bool have_mac = false;
    if (AK_HAVE(cz_net_info)) {
        cz_netinfo_t ni;
        memset(&ni, 0, sizeof ni);
        if (cz_net_info(&ni) >= 0) {
            memcpy(mac, ni.mac, 6);
            have_mac = mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5];
        }
    }
    if (!have_mac && AK_HAVE(cz_mbox_get_mac) && cz_mbox_get_mac(mac) >= 0)
        have_mac = mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5];
    if (have_mac) {
        r = ak_row_add(p, AK_ROW_INFO, R_MAC, "WiFi MAC");
        ak_row_value(r, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    u8 bd[6];
    if (AK_HAVE(cz_bt_local_addr) && AK_HAVE(cz_bt_state) && cz_bt_state() != CZ_BT_OFF &&
        cz_bt_local_addr(bd) >= 0) {
        r = ak_row_add(p, AK_ROW_INFO, R_BTADDR, "Bluetooth");
        ak_row_value(r, "%02X:%02X:%02X:%02X:%02X:%02X", bd[5], bd[4], bd[3], bd[2], bd[1], bd[0]);
    }
}
