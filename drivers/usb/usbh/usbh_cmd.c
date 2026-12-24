/* Shell commands of the USB host stack: lsusb, usbhost. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include "usbh_priv.h"

static const char *type_name(int t)
{
    static const char *const n[] = { "control", "isoc", "bulk", "interrupt" };
    return n[t & 3];
}

static void print_config(cz_tty_t *t, const cz_usbh_dev_t *d)
{
    for (const u8 *p = cz_usbh_next_desc(d, NULL, CZ_USB_DT_INTERFACE); p;
         p = cz_usbh_next_desc(d, p, CZ_USB_DT_INTERFACE)) {
        const cz_usb_intf_desc_t *i = (const cz_usb_intf_desc_t *)p;
        const char *drv = "";
        if (i->bInterfaceNumber < CZ_USBH_MAX_INTF && d->bound[i->bInterfaceNumber].drv &&
            !i->bAlternateSetting)
            drv = d->bound[i->bInterfaceNumber].drv->name;
        cz_tty_printf(t, "    interface %u alt %u: class %02x/%02x/%02x, %u endpoints%s%s\n",
                      i->bInterfaceNumber, i->bAlternateSetting, i->bInterfaceClass,
                      i->bInterfaceSubClass, i->bInterfaceProtocol, i->bNumEndpoints,
                      drv[0] ? " -> " : "", drv);
        for (const u8 *e = cz_usbh_next_desc(d, i, CZ_USB_DT_ENDPOINT); e;
             e = cz_usbh_next_desc(d, e, CZ_USB_DT_ENDPOINT)) {
            const cz_usb_ep_desc_t *ep = (const cz_usb_ep_desc_t *)e;
            cz_tty_printf(t, "      ep %02x %-9s %4u bytes, interval %u\n", ep->bEndpointAddress,
                          type_name(ep->bmAttributes), ep->wMaxPacketSize & 0x7FFu, ep->bInterval);
        }
    }
}

static int cmd_lsusb(cz_tty_t *t, int argc, char **argv)
{
    bool verbose = argc > 1 && !strcmp(argv[1], "-v");
    cz_usbh_info_t info;
    cz_usbh_info(&info);
    if (!info.running) {
        cz_tty_printf(t, "USB host mode is off%s\n",
                      info.switch_pos == 0 ? " (USB switch on Slave)" : "");
        return 1;
    }
    if (!info.devices) {
        cz_tty_printf(t, "no USB devices\n");
        return 0;
    }
    for (cz_usbh_dev_t *d = cz_usbh_next_dev(NULL); d; d = cz_usbh_next_dev(d)) {
        char where[16] = "root";
        if (d->parent)
            snprintf(where, sizeof(where), "%u.%u", d->parent->addr, d->port);
        cz_tty_printf(t, "%-3u %04x:%04x %-5s %-6s %s%s%s\n", d->addr, d->desc.idVendor,
                      d->desc.idProduct, usbh_speed_name(d->speed), where, d->manufacturer,
                      d->manufacturer[0] ? " " : "", d->product);
        if (verbose && d->config) {
            cz_tty_printf(t, "    class %02x/%02x/%02x, USB %x.%02x, ep0 %u bytes, config %u of %u%s%s\n",
                          d->desc.bDeviceClass, d->desc.bDeviceSubClass, d->desc.bDeviceProtocol,
                          d->desc.bcdUSB >> 8, d->desc.bcdUSB & 0xFF, d->ep_mps0, d->config_value,
                          d->desc.bNumConfigurations, d->serial[0] ? ", serial " : "", d->serial);
            print_config(t, d);
        }
    }
    return 0;
}
CZ_SHELL_CMD(lsusb, "lsusb [-v] - list USB devices (host mode: USB switch on Host)", cmd_lsusb);

static int cmd_usbhost(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    if (!strcmp(sub, "start")) {
        int r = cz_usbh_start();
        cz_tty_printf(t, r ? "host mode failed: %d\n" : "host mode on\n", r);
        return r ? 1 : 0;
    }
    if (!strcmp(sub, "stop")) {
        cz_usbh_stop();
        cz_tty_printf(t, "host mode off\n");
        return 0;
    }
    if (!strcmp(sub, "check")) {
        int pos = cz_usbh_check_switch();
        cz_tty_printf(t, "USB switch: %s\n", pos == 1 ? "Host" : pos == 0 ? "Slave" : "unknown");
        return pos < 0 ? 1 : 0;
    }
    if (!strcmp(sub, "regs")) {
        cz_usbh_dump_regs(t);
        return 0;
    }
    if (!strcmp(sub, "trace")) {
        if (argc > 2 && !strcmp(argv[2], "off"))
            cz_usbh_trace(-1);
        else if (argc > 2 && strcmp(argv[2], "show"))
            cz_usbh_trace(atoi(argv[2]));
        else if (argc == 2)
            cz_usbh_trace(0);
        cz_usbh_trace_show(t);
        return 0;
    }
    if (strcmp(sub, "status")) {
        cz_tty_printf(t, "usage: usbhost [status|start|stop|check|regs|trace [ADDR|show|off]]\n");
        return 2;
    }
    cz_usbh_info_t i;
    cz_usbh_info(&i);
    static const char *const roles[] = { "none", "device (PC port)", "host (hub)" };
    cz_tty_printf(t, "USB switch: %s, controller: %s\n",
                  i.switch_pos == 1 ? "Host" : i.switch_pos == 0 ? "Slave" : "unknown",
                  roles[i.role < 0 || i.role > 2 ? 0 : i.role]);
    cz_tty_printf(t, "host mode: %s", i.running ? "on" : "off");
    if (i.running)
        cz_tty_printf(t, ", root port %s%s%s, %u channels, %d devices", i.port_connected ? "connected" : "empty",
                      i.root_speed ? " " : "", i.root_speed ? usbh_speed_name(i.root_speed) : "",
                      i.channels, i.devices);
    cz_tty_printf(t, "\nirqs %u, transfers %u, errors %u, stalls %u, retries %u%s%s\n", i.irqs, i.xfers,
                  i.errors, i.stalls, i.retries, i.last_error ? ", last error: " : "",
                  i.last_error ? i.last_error : "");
    usbh_ecm_status(t);
    return 0;
}
CZ_SHELL_CMD(usbhost, "usbhost [status|start|stop|check|regs|trace] - USB host mode (hub, wired LAN, USB-A)",
             cmd_usbhost);
