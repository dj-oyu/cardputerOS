/* `bt` shell command. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include "bt_internal.h"

static const char *kind_str(const cz_bt_device_t *d, u16 appearance)
{
    if (d->cod) {
        switch ((d->cod >> 8) & 0x1F) {
        case 1: return "computer";
        case 2: return "phone";
        case 3: return "network";
        case 4: return "audio";
        case 5: {
            u32 minor = (d->cod >> 6) & 3;
            return minor == 1 ? "keyboard" : minor == 2 ? "mouse" : minor == 3 ? "kbd+mouse" : "input";
        }
        case 6: return "imaging";
        case 7: return "wearable";
        case 8: return "toy";
        case 9: return "health";
        default: break;
        }
    }
    switch (appearance >> 6) {
    case 1: return "phone";
    case 2: return "computer";
    case 3: return "watch";
    case 15: return appearance == 0x03C1 ? "keyboard" : appearance == 0x03C2 ? "mouse" : "input";
    case 0x21: return "speaker";
    case 0x25: return "headphones";
    default: return appearance ? "le" : "-";
    }
}

static void print_dev(cz_tty_t *t, const cz_bt_device_t *d)
{
    char a[18];
    cz_bt_devinfo_t di;
    u16 app = 0;
    bool bredr = !d->le;
    if (cz_bt_device_info(d->addr, &di) == 0) {
        app = di.appearance;
        bredr = di.bredr;
    }
    cz_bt_addr_str(d->addr, a);
    char rssi[16] = "   -    ";              /* not seen in a scan */
    if (d->rssi > -127)
        snprintf(rssi, sizeof(rssi), "%4d dBm", d->rssi);
    cz_tty_printf(t, "  %s %s %-6s %-10s %s%s%s\n", a, rssi,
                  bredr && d->le ? "dual" : d->le ? "LE" : "BR/EDR", kind_str(d, app),
                  d->name[0] ? d->name : "(unknown)", d->paired ? " [paired]" : "",
                  cz_bt_is_input_active(d->addr) ? " [input]" : d->connected ? " [connected]" : "");
}

static int resolve(cz_tty_t *t, int argc, char **argv, u8 addr[6])
{
    char q[80] = "";
    for (int i = 2; i < argc; i++) {
        if (i > 2)
            strncat(q, " ", sizeof(q) - strlen(q) - 1);
        strncat(q, argv[i], sizeof(q) - strlen(q) - 1);
    }
    if (!q[0]) {
        cz_tty_printf(t, "bt %s: need <address|name>\n", argv[1]);
        return -CZ_EINVAL;
    }
    if (cz_bt_find(q, addr) < 0) {
        cz_tty_printf(t, "bt: unknown device '%s' (run 'bt scan' first)\n", q);
        return -CZ_ENOENT;
    }
    return 0;
}

static int report(cz_tty_t *t, const char *what, int r)
{
    if (r >= 0) {
        cz_tty_printf(t, "%s: ok\n", what);
        return 0;
    }
    if (r == -CZ_EAGAIN)
        cz_tty_printf(t, "%s: bluetooth is off (bt on)\n", what);
    else if (cz_bt_last_hci_status())
        cz_tty_printf(t, "%s: failed (%d, hci 0x%02x %s)\n", what, r, cz_bt_last_hci_status(),
                      cz_bt_hci_status_str(cz_bt_last_hci_status()));
    else
        cz_tty_printf(t, "%s: failed (%d)\n", what, r);
    return 1;
}

static void status(cz_tty_t *t)
{
    static const char *const st[] = { "off", "on", "scanning" };
    cz_bt_info_t in;
    cz_bt_info(&in);
    char name[64], a[18] = "-";
    cz_bt_get_name(name, sizeof(name));
    u8 addr[6];
    if (cz_bt_local_addr(addr) == 0)
        cz_bt_addr_str(addr, a);
    int s = cz_bt_state();
    cz_tty_printf(t, "bluetooth: %s  transport: %s  addr: %s  name: %s%s\n",
                  s >= 0 && s <= 2 ? st[s] : "?", in.transport ? in.transport : "none", a, name,
                  cz_bt_is_discoverable() ? "  [discoverable]" : "");
    cz_bt_device_t devs[16];
    int n = cz_bt_devices(devs, 16), paired = 0, conn = 0;
    for (int i = 0; i < n; i++) {
        paired += devs[i].paired;
        conn += devs[i].connected;
    }
    cz_tty_printf(t, "devices: %d known, %d paired, %d connected%s\n", n, paired, conn,
                  cz_bt_audio_active() ? ", audio streaming" : "");
    char fmt[64];
    if (cz_bt_audio_format(fmt, sizeof(fmt)) == 0)
        cz_tty_printf(t, "audio: %s\n", fmt);
}

static int cmd_bt(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    u8 addr[6];
    int r;
    if (!strcmp(sub, "status")) {
        status(t);
        return 0;
    }
    if (!strcmp(sub, "on")) {
        cz_tty_printf(t, "bt: powering on...\n");
        return report(t, "bt on", cz_bt_power(true));
    }
    if (!strcmp(sub, "off"))
        return report(t, "bt off", cz_bt_power(false));
    if (!strcmp(sub, "scan")) {
        int secs = argc > 2 ? atoi(argv[2]) : 8;
        if (secs <= 0 || secs > 60)
            secs = 8;
        cz_bt_device_t devs[24];
        cz_tty_printf(t, "scanning %d s...\n", secs);
        r = cz_bt_scan(devs, 24, secs * 1000);
        if (r < 0)
            return report(t, "bt scan", r);
        cz_tty_printf(t, "found %d device%s:\n", r, r == 1 ? "" : "s");
        for (int i = 0; i < r; i++)
            print_dev(t, &devs[i]);
        return 0;
    }
    if (!strcmp(sub, "devices") || !strcmp(sub, "list")) {
        cz_bt_device_t devs[32];
        int n = cz_bt_devices(devs, 32);
        if (!n)
            cz_tty_printf(t, "no devices (bt scan)\n");
        for (int i = 0; i < n; i++)
            print_dev(t, &devs[i]);
        return 0;
    }
    if (!strcmp(sub, "pair")) {
        if (resolve(t, argc, argv, addr))
            return 1;
        cz_tty_printf(t, "pairing...\n");
        return report(t, "bt pair", cz_bt_pair(addr, 30000));
    }
    if (!strcmp(sub, "unpair") || !strcmp(sub, "forget")) {
        if (resolve(t, argc, argv, addr))
            return 1;
        return report(t, "bt unpair", cz_bt_unpair(addr));
    }
    if (!strcmp(sub, "connect")) {
        if (resolve(t, argc, argv, addr))
            return 1;
        return report(t, "bt connect", cz_bt_connect(addr, 15000));
    }
    if (!strcmp(sub, "disconnect")) {
        if (resolve(t, argc, argv, addr))
            return 1;
        return report(t, "bt disconnect", cz_bt_disconnect(addr));
    }
    if (!strcmp(sub, "audio")) {
        if (argc > 2 && !strcmp(argv[2], "off"))
            return report(t, "bt audio off", cz_bt_audio_disconnect());
        if (resolve(t, argc, argv, addr))
            return 1;
        cz_tty_printf(t, "connecting audio...\n");
        return report(t, "bt audio", cz_bt_audio_connect(addr));
    }
    if (!strcmp(sub, "name")) {
        if (argc < 3) {
            char n[64];
            cz_bt_get_name(n, sizeof(n));
            cz_tty_printf(t, "%s\n", n);
            return 0;
        }
        char n[64] = "";
        for (int i = 2; i < argc; i++) {
            if (i > 2)
                strncat(n, " ", sizeof(n) - strlen(n) - 1);
            strncat(n, argv[i], sizeof(n) - strlen(n) - 1);
        }
        return report(t, "bt name", cz_bt_set_name(n));
    }
    if (!strcmp(sub, "discoverable")) {
        bool on = argc > 2 && (!strcmp(argv[2], "on") || !strcmp(argv[2], "1"));
        return report(t, on ? "bt discoverable on" : "bt discoverable off", cz_bt_set_discoverable(on));
    }
    if (!strcmp(sub, "info")) {
        cz_bt_info_t in;
        cz_bt_info(&in);
        cz_tty_printf(t, "transport %s, firmware %s\n", in.transport ? in.transport : "none",
                      in.firmware[0] ? in.firmware : "(rom/none)");
        cz_tty_printf(t, "hci %u rev %04x, lmp %u subver %04x, manufacturer %u\n", in.hci_version,
                      in.hci_revision, in.lmp_version, in.lmp_subversion, in.manufacturer);
        cz_tty_printf(t, "features %02x %02x %02x %02x %02x %02x %02x %02x%s%s\n", in.features[0],
                      in.features[1], in.features[2], in.features[3], in.features[4], in.features[5],
                      in.features[6], in.features[7], in.ssp ? " ssp" : "", in.le ? " le" : "");
        cz_tty_printf(t, "acl %u x %u, le %u x %u; cmds %u events %u acl tx %u rx %u errors %u\n",
                      in.acl_pkts, in.acl_mtu, in.le_pkts, in.le_mtu, (unsigned)in.cmds_sent,
                      (unsigned)in.events, (unsigned)in.acl_tx, (unsigned)in.acl_rx, (unsigned)in.errors);
        return 0;
    }
    if (!strcmp(sub, "hci") && argc >= 4) {
        u8 ogf = (u8)strtoul(argv[2], NULL, 16);
        u16 ocf = (u16)strtoul(argv[3], NULL, 16);
        u8 p[64], rsp[64];
        int n = 0;
        for (int i = 4; i < argc && n < 64; i++)
            p[n++] = (u8)strtoul(argv[i], NULL, 16);
        r = cz_bt_hci_command(HCI_OP(ogf, ocf), p, (u8)n, rsp, sizeof(rsp), 2000);
        if (r < 0)
            return report(t, "bt hci", r);
        for (int i = 0; i < r; i++)
            cz_tty_printf(t, "%02x%s", rsp[i], i + 1 == r ? "\n" : " ");
        return 0;
    }
    cz_tty_printf(t, "usage: bt [status|on|off|scan [s]|devices|pair|unpair|connect|disconnect <dev>|\n"
                     "           audio <dev>|audio off|name [n]|discoverable on|off|info|hci ogf ocf ..]\n");
    return 1;
}
CZ_SHELL_CMD(bt, "bt [on|off|scan [s]|devices|pair|connect|disconnect <dev>|name|discoverable] - Bluetooth", cmd_bt);
