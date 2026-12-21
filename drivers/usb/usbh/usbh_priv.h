/* drivers/usb/usbh: USB host stack internals (enumeration, hub, class drivers). */
#pragma once
#include <cz/types.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/usb_host.h>

#define USBH_TAG "usbh"

/* chapter 9 */
#define USB_REQ_GET_STATUS        0
#define USB_REQ_CLEAR_FEATURE     1
#define USB_REQ_SET_FEATURE       3
#define USB_REQ_SET_ADDRESS       5
#define USB_REQ_GET_DESCRIPTOR    6
#define USB_REQ_SET_CONFIGURATION 9
#define USB_REQ_SET_INTERFACE     11
#define USB_RT_DEV_IN     0x80u
#define USB_RT_DEV_OUT    0x00u
#define USB_RT_INTF_OUT   0x01u
#define USB_RT_EP_OUT     0x02u
#define USB_RT_CLASS_DEV_IN    0xA0u
#define USB_RT_CLASS_INTF_OUT  0x21u
#define USB_RT_CLASS_PORT_IN   0xA3u
#define USB_RT_CLASS_PORT_OUT  0x23u
#define USB_CLASS_HUB     0x09u
#define USB_CTRL_TIMEOUT_MS 2000

/* ---- enumeration thread events -------------------------------------------- */
enum { USBH_EV_ROOT_CONN = 1, USBH_EV_ROOT_GONE, USBH_EV_HUB, USBH_EV_STOP };
/* Post an event (any thread, also the controller worker).  `dev` is checked
 * against `gen` before use: a device unplugged meanwhile is skipped. */
void usbh_post(int type, cz_usbh_dev_t *dev);
bool usbh_dev_valid(const cz_usbh_dev_t *dev, u32 gen);

/* ---- core services for the hub driver (enumeration thread) ----------------- */
cz_usbh_dev_t *usbh_enumerate(cz_usbh_dev_t *parent, u8 port, int speed);
void usbh_remove(cz_usbh_dev_t *dev);                 /* children first, then dev */
cz_usbh_dev_t *usbh_child(const cz_usbh_dev_t *hub, u8 port);

extern cz_usbh_driver_t usbh_hub_driver;
void usbh_ecm_status(cz_tty_t *t);                    /* usbh_ecm.c, for `usbhost` */
void usbh_hub_event(cz_usbh_dev_t *hub);              /* USBH_EV_HUB on the thread */

/* ---- portable helpers (host unit tests: tests/host/usb_host) --------------- */
/* Walk a configuration descriptor blob. */
const cz_usb_intf_desc_t *usbh_cfg_find_intf(const u8 *cfg, u16 len, int num, int alt);
const cz_usb_ep_desc_t *usbh_cfg_find_ep(const u8 *cfg, u16 len, const cz_usb_intf_desc_t *intf,
                                         int type, bool in);
const u8 *usbh_cfg_next_desc(const u8 *cfg, u16 len, const void *from, int type);
/* Endpoint descriptor with this address in any interface / alternate. */
const cz_usb_ep_desc_t *usbh_cfg_find_ep_addr(const u8 *cfg, u16 len, u8 addr);
/* Sanity check: every descriptor has a length >= 2 and fits. */
bool usbh_cfg_valid(const u8 *cfg, u16 len);
/* UTF-16LE string descriptor -> ASCII.  Returns the length. */
int  usbh_string_to_ascii(const u8 *desc, int len, char *out, size_t n);
/* CDC ECM iMACAddress string ("0A1B2C3D4E5F") -> 6 bytes.  0 or -CZ_EINVAL
 * (bad format, all zero or multicast). */
int  usbh_parse_mac(const char *s, u8 mac[6]);
/* Hub port status speed bits -> CZ_USB_SPEED_*. */
int  usbh_hub_port_speed(u16 wPortStatus);
const char *usbh_speed_name(int speed);

/* HID report descriptors (usbh_hidparse.c): the fields of a mouse / tablet */
#include <cz/pointer.h>
typedef struct {
    u16  bit;                /* offset in the report, after the report ID byte */
    u8   size;               /* bits */
    bool valid, rel, sign;
    i32  lmin, lmax;         /* logical range (absolute axes) */
} usbh_hid_field_t;
typedef struct {
    usbh_hid_field_t btn[8], x, y, wheel, pan;
    bool absolute;           /* X / Y absolute: a tablet or touch screen */
    bool uses_ids;           /* reports start with an ID byte */
    u8   report_id;          /* the pointer's report */
    u16  report_bits;        /* its size without the ID byte */
    u16  max_report_bits;    /* the largest input report of the interface (any ID) */
} usbh_hid_ptr_t;
/* 0, or -CZ_ENOENT (no Mouse / Pointer collection with X and Y), -CZ_EINVAL */
int  usbh_hid_parse_pointer(const u8 *desc, int len, usbh_hid_ptr_t *out);
void usbh_hid_boot_mouse(usbh_hid_ptr_t *out);   /* boot protocol layout */
/* false: not the pointer's report (another report ID) */
bool usbh_hid_decode_pointer(const usbh_hid_ptr_t *m, const u8 *rep, int len, cz_pointer_report_t *out);

/* HID report descriptors (usbh_hidparse.c): the keys of a keyboard, a keypad
 * or a consumer control (media keys).  A field is an array (each element
 * holds the usage of a pressed key, like a boot keyboard's 6 keys) or a run
 * of variables (one bit per key: modifiers, n-key rollover bitmaps, media
 * key bits). */
#define USBH_HID_KEY_FIELDS 24
typedef struct {
    u8   report_id;
    bool array;
    u8   size;               /* bits per element */
    u16  bit;                /* offset after the report ID byte */
    u16  count;
    u32  usage;              /* page << 16 | id: element 0 (variable), or the
                                usage of logical value lmin (array) */
    i32  lmin, lmax;         /* array: valid values */
} usbh_hid_keyfield_t;
typedef struct {
    usbh_hid_keyfield_t f[USBH_HID_KEY_FIELDS];
    u8   n;
    bool uses_ids;
    bool keyboard;           /* has keyboard page keys (else only media keys) */
    u16  max_report_bits;    /* the largest input report of the interface (any ID) */
    /* lock LEDs: an output report with LED page usages 1..3 */
    bool leds;
    u8   led_id;
    u16  led_bit[3];         /* Num, Caps, Scroll: bit offset after the ID byte, 0xFFFF none */
    u16  led_report_bits;
} usbh_hid_keys_t;
/* 0, or -CZ_ENOENT (no Keyboard, Keypad or Consumer Control keys), -CZ_EINVAL */
int  usbh_hid_parse_keys(const u8 *desc, int len, usbh_hid_keys_t *out);
void usbh_hid_boot_keyboard(usbh_hid_keys_t *out);   /* boot protocol layout */
/* Keys held now, per report ID, to turn reports into transitions. */
#define USBH_HID_KEYS_DOWN 32
typedef struct {
    u8  n;
    u8  id[USBH_HID_KEYS_DOWN];
    u32 usage[USBH_HID_KEYS_DOWN];
} usbh_hid_keystate_t;
typedef void (*usbh_hid_key_cb)(u32 usage, bool pressed, void *arg);
/* One input report: cb() for every key that changed, in this order: the
 * releases, then the modifiers pressed, then the other keys pressed.  A
 * keyboard's "too many keys" report (ErrorRollOver) changes nothing.
 * Returns false if the report holds no keys (another report ID). */
bool usbh_hid_keys_report(const usbh_hid_keys_t *k, usbh_hid_keystate_t *st, const u8 *rep, int len,
                          usbh_hid_key_cb cb, void *arg);
/* Release everything still held (unplug). */
void usbh_hid_keys_release_all(usbh_hid_keystate_t *st, usbh_hid_key_cb cb, void *arg);
/* LED output report for `leds` (bit 0 Num, 1 Caps, 2 Scroll): the bytes to
 * send with SET_REPORT, the ID byte first when the device uses IDs.  Length,
 * 0 if the keyboard has no LEDs. */
int  usbh_hid_led_report(const usbh_hid_keys_t *k, u8 leds, u8 *out, int max);
