/* USB host stack: portable descriptor / string helpers (also built by the
 * host unit tests, tests/host/usb_host).  No kernel calls in here. */
#include <string.h>
#include "usbh_priv.h"

bool usbh_cfg_valid(const u8 *cfg, u16 len)
{
    if (!cfg || len < 9 || cfg[1] != CZ_USB_DT_CONFIG || cfg[0] < 9)
        return false;
    for (u32 off = 0; off < len;) {
        u8 l = cfg[off];
        if (l < 2 || off + l > len)
            return false;
        off += l;
    }
    return true;
}

/* Next descriptor after `from` (NULL = the configuration descriptor itself),
 * or NULL at the end. */
static const u8 *next_any(const u8 *cfg, u16 len, const u8 *from)
{
    if (!from)
        return cfg;
    if (from < cfg || from >= cfg + len)
        return NULL;
    const u8 *n = from + from[0];
    if (from[0] < 2 || n + 2 > cfg + len || n + n[0] > cfg + len || n[0] < 2)
        return NULL;
    return n;
}

const cz_usb_intf_desc_t *usbh_cfg_find_intf(const u8 *cfg, u16 len, int num, int alt)
{
    for (const u8 *d = next_any(cfg, len, NULL); d; d = next_any(cfg, len, d)) {
        if (d[1] == CZ_USB_DT_INTERFACE && d[0] >= sizeof(cz_usb_intf_desc_t)) {
            const cz_usb_intf_desc_t *i = (const cz_usb_intf_desc_t *)d;
            if (i->bInterfaceNumber == num && i->bAlternateSetting == alt)
                return i;
        }
    }
    return NULL;
}

const u8 *usbh_cfg_next_desc(const u8 *cfg, u16 len, const void *from, int type)
{
    const u8 *d = from ? next_any(cfg, len, from) : next_any(cfg, len, NULL);
    if (!from && d)
        d = next_any(cfg, len, d);              /* skip the configuration descriptor */
    for (; d; d = next_any(cfg, len, d)) {
        if (d[1] == CZ_USB_DT_INTERFACE && type != CZ_USB_DT_INTERFACE)
            return NULL;                        /* end of this interface */
        if (d[1] == type)
            return d;
    }
    return NULL;
}

const cz_usb_ep_desc_t *usbh_cfg_find_ep(const u8 *cfg, u16 len, const cz_usb_intf_desc_t *intf,
                                         int type, bool in)
{
    if (!intf)
        return NULL;
    for (const u8 *d = usbh_cfg_next_desc(cfg, len, intf, CZ_USB_DT_ENDPOINT); d;
         d = usbh_cfg_next_desc(cfg, len, d, CZ_USB_DT_ENDPOINT)) {
        if (d[0] < 7)
            continue;
        const cz_usb_ep_desc_t *e = (const cz_usb_ep_desc_t *)d;
        if ((e->bmAttributes & 3u) == (unsigned)type && ((e->bEndpointAddress & 0x80u) != 0) == in)
            return e;
    }
    return NULL;
}

const cz_usb_ep_desc_t *usbh_cfg_find_ep_addr(const u8 *cfg, u16 len, u8 addr)
{
    for (const u8 *d = next_any(cfg, len, NULL); d; d = next_any(cfg, len, d))
        if (d[1] == CZ_USB_DT_ENDPOINT && d[0] >= 7 && d[2] == addr)
            return (const cz_usb_ep_desc_t *)d;
    return NULL;
}

int usbh_string_to_ascii(const u8 *desc, int len, char *out, size_t n)
{
    if (!out || !n)
        return -CZ_EINVAL;
    out[0] = 0;
    if (!desc || len < 2 || desc[1] != CZ_USB_DT_STRING)
        return -CZ_EINVAL;
    int l = CZ_MIN(len, (int)desc[0]);
    size_t o = 0;
    for (int i = 2; i + 1 < l && o + 1 < n; i += 2) {
        unsigned c = desc[i] | (unsigned)desc[i + 1] << 8;
        out[o++] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
    }
    out[o] = 0;
    while (o && out[o - 1] == ' ')
        out[--o] = 0;
    return (int)o;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int usbh_parse_mac(const char *s, u8 mac[6])
{
    if (!s || strlen(s) != 12)
        return -CZ_EINVAL;
    u8 m[6];
    for (int i = 0; i < 6; i++) {
        int hi = hexval(s[2 * i]), lo = hexval(s[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return -CZ_EINVAL;
        m[i] = (u8)(hi << 4 | lo);
    }
    static const u8 zero[6];
    if (!memcmp(m, zero, 6) || (m[0] & 1u))
        return -CZ_EINVAL;
    memcpy(mac, m, 6);
    return 0;
}

int usbh_hub_port_speed(u16 st)
{
    if (st & (1u << 9))
        return CZ_USB_SPEED_LOW;
    if (st & (1u << 10))
        return CZ_USB_SPEED_HIGH;
    return CZ_USB_SPEED_FULL;
}

const char *usbh_speed_name(int speed)
{
    switch (speed) {
    case CZ_USB_SPEED_LOW:  return "low";
    case CZ_USB_SPEED_FULL: return "full";
    case CZ_USB_SPEED_HIGH: return "high";
    default:                return "?";
    }
}
