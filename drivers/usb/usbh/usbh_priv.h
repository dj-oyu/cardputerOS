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
