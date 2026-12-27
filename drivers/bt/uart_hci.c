/* Hardware HCI transport: H4 over the PL011 (UART0) to the CYW43436 BT core.
 *
 * Wiring on the CM0 / Pi Zero 2 W (Linux bcm2710-rpi-cm0.dts / -zero-2-w.dts):
 *   GPIO30 CTS0, GPIO31 RTS0, GPIO32 TXD0, GPIO33 RXD0  (ALT3, pulls up/none/none/up)
 *   GPIO42 BT_ON  (shutdown-gpios, active high: BT_REG_ON of the combo chip)
 *   GPIO43: WIFI_CLK (GPCLK2 32.768 kHz LPO) on the Zero 2 W, but EMMC_REENABLE_N
 *   on the CM0, whose radio runs on its internal LPO.  Never touched here.
 *   No BT_WAKE / HOST_WAKE lines go to the SoC (so UART sleep mode stays off).
 * (Older Pis put BT_ON on the firmware "expander" GPIO 128+0; the CM0 does not.)
 *
 * Bring-up (as Linux hci_serdev + hci_bcm + btbcm):
 *   BT_ON low->high, 100 ms, UART 115200 8N1 + RTS/CTS, HCI_Reset, Read Local
 *   Version -> patch name from the LMP subversion (btbcm bcm_uart_subver_table),
 *   VSC Update Baud 3 Mbit (0xFC18 {u16 0, u32 baud}), Download Minidriver
 *   (0xFC2E), 50 ms, Write RAM records (0xFC4C) from <name>.hcd, Launch RAM
 *   (0xFC4E), 250 ms, back to 115200 (the patched firmware restarts at the
 *   default rate), HCI_Reset, Update Baud 3 Mbit again, write our BD_ADDR (VSC
 *   0xFC01), optional UART low-power sleep mode (VSC 0xFC27, setting bt.lpm=1).
 *   A failed download power-cycles the controller back to its ROM firmware.
 * close(): BT_ON low (radio fully off: zero battery cost), UART0 + IRQ off, pins to input.
 * HARDWARE ONLY - cannot run in QEMU (QEMU's PL011 is the console there). */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/soc.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include "bt_internal.h"

#define GPIO_BT_ON     42
#define BAUD_INIT      115200
#define BAUD_OPER      3000000

static bt_h4_rx_t rx;
static char fw_loaded[32];

/* ---- raw packet I/O ------------------------------------------------------ */
static int u_send(const u8 *pkt, size_t len)
{
    int r = cz_uart0_write(pkt, len);
    return r < 0 ? r : (int)len;
}

static int u_recv(u8 *buf, size_t max, int timeout_ms)
{
    u64 dl = cz_time_ms() + (u64)(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        u8 tmp[256];
        size_t want = bt_h4_want(&rx);
        u64 now = cz_time_ms();
        int left = now >= dl ? 0 : (int)(dl - now);
        int n = cz_uart0_read(tmp, want < sizeof(tmp) ? want : sizeof(tmp), left);
        if (n < 0)
            return n;
        if (n > 0) {
            size_t used = 0;
            int pl = bt_h4_put(&rx, tmp, (size_t)n, &used);
            if (pl > 0 && (size_t)pl <= max) {
                memcpy(buf, rx.buf, (size_t)pl);
                return pl;
            }
            continue;
        }
        if (cz_time_ms() >= dl)
            return 0;
    }
}

/* Synchronous command used during bring-up (before the HCI core runs). */
static int raw_cmd(u16 op, const u8 *p, u8 plen, u8 *rsp, int rsp_max, int timeout_ms)
{
    u8 pkt[4 + 255];
    pkt[0] = H4_CMD;
    bt_put16(pkt + 1, op);
    pkt[3] = plen;
    if (plen)
        memcpy(pkt + 4, p, plen);
    int r = u_send(pkt, 4u + plen);
    if (r < 0)
        return r;
    u64 dl = cz_time_ms() + (u64)timeout_ms;
    static u8 ev[BT_H4_MAX];
    for (;;) {
        u64 now = cz_time_ms();
        if (now >= dl)
            return -CZ_ETIMEDOUT;
        int n = u_recv(ev, sizeof(ev), (int)(dl - now));
        if (n <= 0)
            continue;
        if (ev[0] != H4_EVT || n < 3)
            continue;
        if (ev[1] == EVT_CMD_COMPLETE && n >= 6 && bt_le16(ev + 4) == op) {
            int rl = n - 6;
            if (rsp && rl > 0)
                memcpy(rsp, ev + 6, (size_t)(rl < rsp_max ? rl : rsp_max));
            return rl > 0 ? ev[6] : 0;    /* HCI status */
        }
        if (ev[1] == EVT_CMD_STATUS && n >= 7 && bt_le16(ev + 5) == op)
            return ev[3];
    }
}

static int reset_at(u32 baud, int tries)
{
    cz_uart0_set_baud(baud);
    for (int i = 0; i < tries; i++) {
        bt_h4_reset(&rx);
        if (raw_cmd(HCI_RESET, NULL, 0, NULL, 0, 1000) == 0)
            return 0;
    }
    return -CZ_ETIMEDOUT;
}

static int set_baud(u32 baud)
{
    u8 p[6] = { 0, 0 };
    bt_put32(p + 2, baud);
    int r = raw_cmd(HCI_BCM_UPDATE_BAUD, p, 6, NULL, 0, 1000);
    if (r != 0)
        return r < 0 ? r : -CZ_EIO;
    cz_uart0_set_baud(baud);
    cz_sleep_ms(20);
    bt_h4_reset(&rx);
    return 0;
}

/* ---- firmware patch ------------------------------------------------------ */
/* ROM LMP subversion -> patch file(s), best first.  Names: Linux btbcm.c
 * bcm_uart_subver_table; btbcm tries "<name>.<board>.hcd" then "<name>.hcd".
 * RPi-Distro/bluez-firmware debian/bluez-firmware.links:
 *   BCM4343A2.raspberrypi,0-compute-module.hcd -> BCM4343A2.hcd (CYW43439, CM0)
 *   BCM43430A1: no CM0 link, so Raspberry Pi OS loads the generic
 *     BCM43430A1.hcd on a CM0 with a CYW43436s (same ROM, subver 0x2209, as
 *     the CYW43438); the Zero 2 W links synaptics/SYN43430A1.hcd instead
 *   BCM43430B0.raspberrypi,model-zero-2-w.hcd -> synaptics/SYN43430B0.hcd
 *     (byte-identical to broadcom/BCM43430B0.hcd, CYW43436)
 * A patch for another chip can wedge the controller, so an unknown subversion
 * runs the ROM firmware (bt.firmware forces a file). */
static const struct { u16 subver; const char *names[2]; } fw_table[] = {
    { 0x2310, { "BCM4343A2-0071", "BCM4343A2" } },   /* 001.003.016 CYW43439 (CM0 variant); hfp.c needs 0071 */
    { 0x410C, { "BCM43430B0", "SYN43430B0" } },      /* 002.001.012 CYW43436 */
    { 0x2209, { "BCM43430A1", "SYN43430A1" } },      /* 001.002.009 CYW43436s (CM0) / CYW43438 */
    { 0x2122, { "BCM4343A0", NULL } },
    { 0x6119, { "BCM4345C0", NULL } },
    { 0x6606, { "BCM4345C5", NULL } },
    { 0x4106, { "BCM4335A0", NULL } },
};

static int load_file(const char *name, char **data, size_t *len)
{
    static const char *const dirs[] = { "/sd/firmware/brcm/", "/sd/firmware/", "/sd/" };
    char path[96];
    for (size_t i = 0; i < CZ_ARRAY_SIZE(dirs); i++) {
        snprintf(path, sizeof(path), "%s%s.hcd", dirs[i], name);
        if (cz_read_file(path, data, len) == 0) {
            CZ_LOGI(BT_TAG, "patch %s (%u bytes)", path, (unsigned)*len);
            return 0;
        }
    }
    return -CZ_ENOENT;
}

/* Returns 0 patched, -CZ_ENOENT nothing loaded (controller untouched, still at
 * 115200 on its ROM firmware), -CZ_EIO the download went wrong (controller
 * state unknown: the caller power-cycles it). */
static int patchram(u16 subver)
{
    if (!cz_is_mounted("/sd")) {
        CZ_LOGW(BT_TAG, "no SD card: running the ROM firmware (no patch)");
        return -CZ_ENOENT;
    }
    const char *cands[4];
    int nc = 0;
    const char *ovr = cz_setting_get("bt.firmware", "");
    if (*ovr)
        cands[nc++] = ovr;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(fw_table); i++)
        if (fw_table[i].subver == subver)
            for (int k = 0; k < 2 && fw_table[i].names[k]; k++)
                cands[nc++] = fw_table[i].names[k];
    if (!nc) {
        CZ_LOGW(BT_TAG, "unknown controller (LMP subversion %04x): ROM firmware, no patch "
                "(set bt.firmware to force one)", subver);
        return -CZ_ENOENT;
    }
    char *fw = NULL;
    size_t len = 0;
    const char *used = NULL;
    for (int i = 0; i < nc && !used; i++)
        if (load_file(cands[i], &fw, &len) == 0)
            used = cands[i];
    if (!used) {
        CZ_LOGW(BT_TAG, "no %s.hcd in /sd/firmware/brcm (subver %04x): ROM firmware", cands[0], subver);
        return -CZ_ENOENT;
    }
    /* fast download at the operational rate (Linux hci_serdev sets the
     * operational speed before hci_bcm/btbcm download the patch) */
    bool fast = set_baud(BAUD_OPER) == 0;
    int r = raw_cmd(HCI_BCM_DOWNLOAD_MINIDRV, NULL, 0, NULL, 0, 2000);
    if (r != 0) {
        CZ_LOGE(BT_TAG, "download minidriver failed: %d", r);
        free(fw);
        return -CZ_EIO;
    }
    cz_sleep_ms(50);                  /* btbcm: 50 ms after Download Minidriver */
    const u8 *p = (const u8 *)fw;
    size_t off = 0;
    int recs = 0;
    bool launched = false;
    while (off + 3 <= len) {
        u16 op = bt_le16(p + off);
        u8 pl = p[off + 2];
        if (off + 3 + pl > len) {
            CZ_LOGE(BT_TAG, "patch %s is truncated at %u", used, (unsigned)off);
            r = -CZ_EINVAL;
            break;
        }
        r = raw_cmd(op, p + off + 3, pl, NULL, 0, 2000);
        if (r != 0) {
            CZ_LOGE(BT_TAG, "patch record %d (op %04x) failed: %d", recs, op, r);
            break;
        }
        if (op == HCI_BCM_LAUNCH_RAM)
            launched = true;
        off += 3u + pl;
        recs++;
        if ((recs & 63) == 0)
            cz_yield();
    }
    free(fw);
    if (r != 0)
        return -CZ_EIO;
    cz_sleep_ms(250);                 /* btbcm: 250 ms after Launch RAM */
    CZ_LOGI(BT_TAG, "patch %s: %d records%s%s", used, recs, fast ? " @3M" : "",
            launched ? "" : " (no Launch RAM record?)");
    /* patched firmware restarts at 115200 */
    if (reset_at(BAUD_INIT, 3) < 0 && (!fast || reset_at(BAUD_OPER, 2) < 0)) {
        CZ_LOGE(BT_TAG, "controller silent after patch");
        return -CZ_EIO;
    }
    strncpy(fw_loaded, used, sizeof(fw_loaded) - 1);
    bt_hci_set_firmware(fw_loaded);
    return 0;
}

static void derive_bdaddr(u8 a[6])
{
    /* Raspberry Pi convention (btuart): b8:27:eb:xx:xx:xx with the serial's low
     * 24 bits xor 0xaa; prefer the OTP MAC if the firmware reports one. */
    u8 mac[6];
    if (cz_mbox_get_mac(mac) == 0 && (mac[0] | mac[1] | mac[2])) {
        memcpy(a, mac, 6);
        a[3] ^= 0xAA; a[4] ^= 0xAA; a[5] ^= 0xAA;
        return;
    }
    u64 serial = 0;
    cz_mbox_get_board_serial(&serial);
    a[0] = 0xB8; a[1] = 0x27; a[2] = 0xEB;
    a[3] = (u8)(((serial >> 16) & 0xFF) ^ 0xAA);
    a[4] = (u8)(((serial >> 8) & 0xFF) ^ 0xAA);
    a[5] = (u8)((serial & 0xFF) ^ 0xAA);
}

static void pins(bool on)
{
    if (on) {
        cz_gpio_fsel(30, CZ_GPIO_ALT3); cz_gpio_pull(30, CZ_PULL_UP);    /* CTS */
        cz_gpio_fsel(31, CZ_GPIO_ALT3); cz_gpio_pull(31, CZ_PULL_NONE);  /* RTS */
        cz_gpio_fsel(32, CZ_GPIO_ALT3); cz_gpio_pull(32, CZ_PULL_NONE);  /* TXD */
        cz_gpio_fsel(33, CZ_GPIO_ALT3); cz_gpio_pull(33, CZ_PULL_UP);    /* RXD */
    } else {
        for (unsigned p = 30; p <= 33; p++) {   /* don't back-power the radio */
            cz_gpio_fsel(p, CZ_GPIO_IN);
            cz_gpio_pull(p, CZ_PULL_NONE);
        }
    }
}

static void radio_power(bool on)
{
    cz_gpio_fsel(GPIO_BT_ON, CZ_GPIO_OUT);
    cz_gpio_write(GPIO_BT_ON, on);
}

/* ---- transport ops ------------------------------------------------------- */
/* BT_REG_ON pulse + HCI_Reset at the ROM's 115200 baud.  BT_REG_ON only
 * resets the BT part of the combo chip (WL_REG_ON is separate). */
static int power_up_reset(void)
{
    radio_power(false);
    cz_sleep_ms(20);
    cz_uart0_set_baud(BAUD_INIT);
    radio_power(true);
    cz_sleep_ms(100);                   /* hci_bcm: 100-120 ms REG_ON -> UART ready */
    bt_h4_reset(&rx);
    return reset_at(BAUD_INIT, 3);
}

static int u_open(void)
{
    fw_loaded[0] = 0;
    bt_hci_set_firmware("");
    radio_power(false);
    cz_sleep_ms(20);
    pins(true);
    int r = cz_uart0_init(BAUD_INIT, true);
    if (r < 0) {
        CZ_LOGE(BT_TAG, "uart0 init failed: %d", r);
        return r;
    }
    if (power_up_reset() < 0) {
        CZ_LOGE(BT_TAG, "no answer from the BT controller (HCI_Reset @115200)");
        radio_power(false);
        cz_uart0_close();
        pins(false);
        return -CZ_ENODEV;
    }
    u8 v[16];
    u16 subver = 0;
    if (raw_cmd(HCI_READ_LOCAL_VERSION, NULL, 0, v, sizeof(v), 1000) == 0)
        subver = bt_le16(v + 7);
    CZ_LOGI(BT_TAG, "controller ROM lmp subversion %04x", subver);
    if (patchram(subver) == -CZ_EIO) {
        /* half-loaded patch: restart the controller on its ROM firmware */
        CZ_LOGW(BT_TAG, "patch download failed: restarting the controller without patch");
        fw_loaded[0] = 0;
        bt_hci_set_firmware("");
        if (power_up_reset() < 0) {
            CZ_LOGE(BT_TAG, "controller silent after restart");
            radio_power(false);
            cz_uart0_close();
            pins(false);
            return -CZ_EIO;
        }
    }
    if (set_baud(BAUD_OPER) < 0) {
        /* The VSC may have switched the controller although its Command
         * Complete got lost: find out which rate it listens on. */
        if (reset_at(BAUD_INIT, 2) == 0) {
            CZ_LOGW(BT_TAG, "staying at 115200 baud");
        } else if (reset_at(BAUD_OPER, 2) == 0) {
            CZ_LOGI(BT_TAG, "controller switched to %u baud", BAUD_OPER);
        } else {
            CZ_LOGE(BT_TAG, "controller lost after the baud rate change");
            radio_power(false);
            cz_uart0_close();
            pins(false);
            return -CZ_EIO;
        }
    }
    u8 a[6], w[6];
    derive_bdaddr(a);
    bt_put_addr(w, a);
    raw_cmd(HCI_BCM_WRITE_BDADDR, w, 6, NULL, 0, 1000);
    if (cz_setting_get_int("bt.lpm", 0)) {
        /* UART sleep mode with BT_WAKE/HOST_WAKE handshakes.  Those lines are
         * not wired to the SoC on the CM0 (bcm2710-rpi-cm0.dts names no such
         * GPIO), so the controller may doze off and miss UART traffic: only
         * for experiments. */
        static const u8 sleep[12] = { 1, 2, 2, 1, 0, 1, 1, 0, 0, 0, 0, 1 };
        raw_cmd(HCI_BCM_WRITE_SLEEP_MODE, sleep, sizeof(sleep), NULL, 0, 1000);
    }
    bt_h4_reset(&rx);
    return 0;
}

static void u_close(void)
{
    radio_power(false);
    cz_uart0_close();
    pins(false);
}

static const cz_hci_transport_t uart_transport = {
    .name = "uart-h4",
    .open = u_open,
    .close = u_close,
    .send = u_send,
    .recv = u_recv,
};

void bt_uart_register(void)
{
    /* battery: keep the radio off (BT_ON low) until cz_bt_power(true) */
    radio_power(false);
    pins(false);
    cz_bt_register_transport(&uart_transport);
}
