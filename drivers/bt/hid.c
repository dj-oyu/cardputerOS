/* Bluetooth keyboards and mice (HID host).
 *
 * BR/EDR (HIDP): L2CAP channels on PSM 0x11 (control) and 0x13 (interrupt).
 * The report descriptor comes from the device's SDP record; without one, the
 * boot protocol.  After the first connection the keyboard connects by itself
 * when a key is pressed.  LE (HOGP) devices are found and read by gatt.c and
 * hand their descriptor and reports to the same code.
 *
 * The reports are decoded by the USB HID parser (drivers/usb/usbh/
 * usbh_hidparse.c) and go where USB keyboards' go: drivers/input and
 * gui/ui/pointer.c (US layout; weak references).
 *
 * Who may type: only devices the user paired or connected from this side
 * ("bt.hid" lists them), and only over an encrypted link.  Anything else that
 * opens the HID channels is refused, also while we are discoverable: a
 * stranger must not get a keyboard on this device. */
#include <stdlib.h>
#include <string.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/input_kbd.h>
#include "bt_internal.h"
#include "../usb/usbh/usbh_priv.h"

#define MAX_HID       4
#define DESC_MAX      2048
#define PSM_CTRL      0x0011
#define PSM_INTR      0x0013
#define HIDP_DATA_IN  0xA1
#define HIDP_DATA_OUT 0xA2
#define HIDP_SET_BOOT 0x70

extern __typeof__(cz_pointer_report) cz_pointer_report __attribute__((weak));
extern __typeof__(cz_pointer_attach) cz_pointer_attach __attribute__((weak));
extern __typeof__(cz_keyboard_hid_usage) cz_keyboard_hid_usage __attribute__((weak));
extern __typeof__(cz_keyboard_hid_attach) cz_keyboard_hid_attach __attribute__((weak));
extern __typeof__(cz_keyboard_get_state) cz_keyboard_get_state __attribute__((weak));
extern __typeof__(cz_keyboard_add_state_listener) cz_keyboard_add_state_listener __attribute__((weak));

struct bt_hid {
    bool used;                 /* kept after a disconnect: the parsed descriptor */
    u8   addr[6];
    bool known;                /* keys / map are valid */
    bool boot, kbd, ptr;
    volatile bool up;          /* attached to the input system */
    volatile bool starting;
    usbh_hid_keys_t keys;
    usbh_hid_ptr_t  map;
    usbh_hid_keystate_t kst;
    bt_l2cap_chan_t *ctrl, *intr;             /* BR/EDR */
    void (*led)(bt_hid_t *h, u8 id, const u8 *rep, size_t n);   /* LE */
    u32  reports;
    u8   leds;
};
static bt_hid_t hids[MAX_HID];

/* ---- which devices ---- */
bool bt_hid_is_input(const cz_bt_devinfo_t *i)
{
    return ((i->d.cod >> 8) & 0x1F) == 0x05 || (i->appearance >> 6) == 15;
}

static void addr_hex(const u8 a[6], char out[13])
{
    char s[18];
    cz_bt_addr_str(a, s);
    for (int i = 0; i < 6; i++)
        memcpy(out + 2 * i, s + 3 * i, 2);
    out[12] = 0;
}

static bool allowed(const u8 a[6])
{
    char me[13];
    addr_hex(a, me);
    return strstr(cz_setting_get("bt.hid", ""), me) != NULL;
}

void bt_hid_allow(const u8 a[6], bool on)
{
    char me[13], out[128];
    addr_hex(a, me);
    if (allowed(a) == on)
        return;
    out[0] = 0;
    if (on)
        strcpy(out, me);
    const char *p = cz_setting_get("bt.hid", "");
    while (strlen(p) >= 12) {
        if (strncmp(p, me, 12) && strlen(out) + 14 < sizeof(out)) {
            if (out[0])
                strcat(out, ",");
            strncat(out, p, 12);
        }
        p += p[12] == ',' ? 13 : 12;
    }
    cz_setting_set("bt.hid", out);
}

bt_hid_t *bt_hid_slot(const u8 a[6])
{
    bt_hid_t *h = NULL;
    for (int i = 0; i < MAX_HID; i++)
        if (hids[i].used && !memcmp(hids[i].addr, a, 6))
            return &hids[i];
    for (int i = 0; i < MAX_HID && !h; i++)
        if (!hids[i].used)
            h = &hids[i];
    for (int i = 0; i < MAX_HID && !h; i++)
        if (!hids[i].up && !hids[i].starting && !hids[i].ctrl && !hids[i].intr)
            h = &hids[i];
    if (h) {
        memset(h, 0, sizeof(*h));
        h->used = true;
        memcpy(h->addr, a, 6);
    }
    return h;
}

bool bt_hid_known(const bt_hid_t *h) { return h->known; }

bool cz_bt_is_input_active(const u8 a[6])
{
    for (int i = 0; i < MAX_HID; i++)
        if (hids[i].used && hids[i].up && !memcmp(hids[i].addr, a, 6))
            return true;
    return false;
}

/* ---- reports ---- */
static void key_cb(u32 usage, bool pressed, void *arg)
{
    if (cz_keyboard_hid_usage)
        cz_keyboard_hid_usage(usage, pressed);
}

/* rep: with the report ID first when the descriptor uses IDs */
void bt_hid_input(bt_hid_t *h, const u8 *rep, int len)
{
    if (!h->up || len < 1)
        return;
    h->reports++;
    if (h->kbd)
        usbh_hid_keys_report(&h->keys, &h->kst, rep, len, key_cb, h);
    cz_pointer_report_t r;
    if (h->ptr && usbh_hid_decode_pointer(&h->map, rep, len, &r) && cz_pointer_report)
        cz_pointer_report(&r);
}

bool bt_hid_uses_ids(const bt_hid_t *h) { return h->kbd ? h->keys.uses_ids : h->map.uses_ids; }

/* The descriptor, or NULL: the boot protocol, whose reports have IDs over
 * Bluetooth (1 keyboard, 2 mouse). */
int bt_hid_describe(bt_hid_t *h, const u8 *desc, int len)
{
    h->kbd = desc && usbh_hid_parse_keys(desc, len, &h->keys) == 0;
    h->ptr = desc && usbh_hid_parse_pointer(desc, len, &h->map) == 0;
    h->boot = !desc;
    if (!desc) {
        usbh_hid_boot_keyboard(&h->keys);
        for (int i = 0; i < h->keys.n; i++)
            h->keys.f[i].report_id = 1;
        h->keys.uses_ids = true;
        h->keys.led_id = 1;
        usbh_hid_boot_mouse(&h->map);
        h->map.uses_ids = true;
        h->map.report_id = 2;
        h->kbd = h->ptr = true;
    }
    h->known = h->kbd || h->ptr;
    return h->known ? 0 : -CZ_ENOENT;
}

static void leds_send(bt_hid_t *h, u8 leds)
{
    u8 b[17];
    if (!h->up || !h->kbd || !h->keys.leds || h->leds == leds)
        return;
    int n = usbh_hid_led_report(&h->keys, leds, b + 1, sizeof(b) - 1);
    if (n <= 0)
        return;
    h->leds = leds;
    if (h->led) {
        int skip = h->keys.uses_ids;
        h->led(h, skip ? h->keys.led_id : 0, b + 1 + skip, (size_t)(n - skip));
    } else if (h->intr) {
        b[0] = HIDP_DATA_OUT;
        bt_l2cap_send(h->intr, b, (size_t)n + 1);
    }
}

static void kbd_state_cb(const cz_kbd_state_t *st, void *arg)
{
    for (int i = 0; i < MAX_HID; i++)
        if (hids[i].used)
            leds_send(&hids[i], st->ext_leds);
}

void bt_hid_attach(bt_hid_t *h, void (*led)(bt_hid_t *, u8, const u8 *, size_t))
{
    if (h->up)
        return;
    memset(&h->kst, 0, sizeof(h->kst));
    h->led = led;
    h->leds = 0xFF;
    h->up = true;
    CZ_LOGI(BT_TAG, "%s%s%s connected%s", h->kbd ? "keyboard" : "", h->kbd && h->ptr ? " + " : "",
            h->ptr ? "mouse" : "", h->boot ? " (boot protocol)" : "");
    if (h->kbd && cz_keyboard_hid_attach)
        cz_keyboard_hid_attach(true, 0);
    if (h->ptr && cz_pointer_attach)
        cz_pointer_attach(true);
    u8 leds = CZ_KBD_EXT_LED_NUM;
    if (h->kbd && cz_keyboard_get_state) {
        cz_kbd_state_t st;
        cz_keyboard_get_state(&st);
        leds = st.ext_leds;
    }
    leds_send(h, leds);
    bt_notify(CZ_BT_EV_CONNECTED, h->addr);
}

void bt_hid_detach(bt_hid_t *h)
{
    if (!h->up)
        return;
    h->up = false;
    CZ_LOGI(BT_TAG, "%s gone (%u reports)", h->kbd ? "keyboard" : "mouse", (unsigned)h->reports);
    if (h->kbd) {
        usbh_hid_keys_release_all(&h->kst, key_cb, h);        /* nothing stays held */
        if (cz_keyboard_hid_attach)
            cz_keyboard_hid_attach(false, 0);
    }
    if (h->ptr && cz_pointer_attach)
        cz_pointer_attach(false);
}

void bt_hid_forget(const u8 a[6])
{
    bt_hid_allow(a, false);
    for (int i = 0; i < MAX_HID; i++)
        if (hids[i].used && !memcmp(hids[i].addr, a, 6)) {
            hids[i].known = false;
            bt_hogp_forget(&hids[i]);
        }
}

/* ---- BR/EDR: the two channels ---- */
static void intr_recv(bt_l2cap_chan_t *c, const u8 *p, size_t n)
{
    bt_hid_t *h = c->priv;
    if (h && n >= 2 && p[0] == HIDP_DATA_IN && bt_conn_encrypted(c->handle))
        bt_hid_input(h, p + 1, (int)n - 1);
}

static void ctrl_recv(bt_l2cap_chan_t *c, const u8 *p, size_t n)
{
    if (n && p[0] == 0x15)
        CZ_LOGI(BT_TAG, "the keyboard ends the pairing");     /* virtual cable unplug: it drops the link next */
}

static void chan_closed(bt_l2cap_chan_t *c)
{
    bt_hid_t *h = c->priv;
    if (!h)
        return;
    if (h->ctrl == c)
        h->ctrl = NULL;
    if (h->intr == c)
        h->intr = NULL;
    bt_hid_detach(h);
}

static bool is_open(bt_l2cap_chan_t *c) { return c && c->used && c->state == L2CAP_ST_OPEN; }

/* The report descriptor in the SDP record: attribute 0x0206 is a sequence of
 * (type, string) pairs, type 0x22 is the report descriptor. */
static int sdp_descriptor(bt_hid_t *h, u16 handle)
{
    u8 *b = malloc(DESC_MAX);
    if (!b)
        return -CZ_ENOMEM;
    int n = bt_sdp_query(handle, 0x1124, 0x0206, b, DESC_MAX), r = n < 0 ? n : -CZ_ENOENT;
    for (int i = 0; i + 4 < n; i++) {
        if (b[i] != 0x08 || b[i + 1] != 0x22)
            continue;
        int o = i + 2, l = -1;
        if (b[o] == 0x25) {
            l = b[o + 1];
            o += 2;
        } else if (b[o] == 0x26 && o + 3 <= n) {
            l = b[o + 1] << 8 | b[o + 2];
            o += 3;
        }
        if (l > 0 && o + l <= n) {
            r = bt_hid_describe(h, b + o, l);
            break;
        }
    }
    free(b);
    return r;
}

/* The link is up (and encrypted, or gets it here).  Whichever channels the
 * device has not opened itself are opened from here.  Not in the RX thread. */
static int start(bt_hid_t *h, u16 handle, bool ours)
{
    if (h->up)
        return 0;
    if (h->starting)
        return -CZ_EBUSY;
    h->starting = true;
    int r = 0;
    if (!bt_conn_encrypted(handle)) {
        /* the keyboard starts the encryption when it connected to us; else we do */
        if (BT_WAIT(bt_conn_encrypted(handle) || !bt_conn_alive(handle), 1000) < 0)
            cz_bt_connect_link(h->addr, 5000);
        if (!bt_conn_encrypted(handle)) {
            r = -CZ_EAUTH;
            goto out;
        }
    }
    if (!h->known) {
        r = sdp_descriptor(h, handle);
        if (r < 0)
            CZ_LOGI(BT_TAG, "no report descriptor (%d): boot protocol", r);
    }
    if (!ours)
        BT_WAIT((is_open(h->ctrl) && is_open(h->intr)) || !bt_conn_alive(handle), 3000);
    r = 0;
    if (!h->ctrl)
        r = bt_l2cap_open_priv(handle, PSM_CTRL, ctrl_recv, chan_closed, h, &h->ctrl, 5000);
    if (r == 0 && !h->intr)
        r = bt_l2cap_open_priv(handle, PSM_INTR, intr_recv, chan_closed, h, &h->intr, 5000);
    if (r == 0 && BT_WAIT((is_open(h->ctrl) && is_open(h->intr)) || !bt_conn_alive(handle), 3000) < 0)
        r = -CZ_ETIMEDOUT;
    if (r == 0 && (!is_open(h->ctrl) || !is_open(h->intr)))
        r = -CZ_ENOTCONN;
    if (r == 0) {
        if (!h->known) {
            const u8 boot = HIDP_SET_BOOT;
            bt_hid_describe(h, NULL, 0);
            bt_l2cap_send(h->ctrl, &boot, 1);
        }
        bt_hid_attach(h, NULL);
        if (h->boot)
            h->known = false;                      /* ask for the descriptor again next time */
    }
out:
    h->starting = false;
    if (r < 0)
        CZ_LOGW(BT_TAG, "keyboard / mouse not usable: %d", r);
    return r;
}

int bt_hid_connect(const u8 addr[6], u16 handle)
{
    bt_hid_t *h = bt_hid_slot(addr);
    if (!h)
        return -CZ_ENOMEM;
    bt_hid_allow(addr, true);
    return start(h, handle, true);
}

static void incoming_thread(void *arg)
{
    bt_hid_t *h = arg;
    u16 handle = bt_handle_of_addr(h->addr);
    if (handle != 0xFFFF)
        start(h, handle, false);
}

static bool accept(bt_l2cap_chan_t *c)
{
    u8 a[6];
    cz_bt_devinfo_t i;
    if (!bt_addr_of_handle(c->handle, a) || cz_bt_device_info(a, &i) < 0 || !i.d.paired || !allowed(a)) {
        CZ_LOGW(BT_TAG, "a device that was not set up as a keyboard wants to be one: refused");
        return false;
    }
    bt_hid_t *h = bt_hid_slot(a);
    if (!h || (c->psm == PSM_CTRL ? h->ctrl : h->intr))
        return false;
    c->priv = h;
    c->closed = chan_closed;
    if (c->psm == PSM_CTRL) {
        h->ctrl = c;
        c->recv = ctrl_recv;
    } else {
        h->intr = c;
        c->recv = intr_recv;
        if (!h->starting)
            bt_os_thread("bt-hid", incoming_thread, h);
    }
    return true;
}

void bt_hid_init(void)
{
    bt_l2cap_register_psm(PSM_CTRL, accept);
    bt_l2cap_register_psm(PSM_INTR, accept);
    if (cz_keyboard_add_state_listener)
        cz_keyboard_add_state_listener(kbd_state_cb, NULL);
}
