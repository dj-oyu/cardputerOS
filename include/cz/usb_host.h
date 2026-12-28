/* USB host stack (drivers/usb): DWC2 host mode + enumeration + class drivers.
 *
 * On the Cardputer Zero the Host/Slave switch routes the CM0's USB port either
 * to the right USB-C port (Slave: device mode, services/usb) or to the internal
 * GL852G hub (Host).  The hub's ports: 1 = SR9900A USB Ethernet, 2 = USB-A,
 * 3 = left USB-C, 4 = HAT.  The switch also pulls the OTG ID pin low in Host,
 * which is how the stack follows it (docs/modules/usb-host.md).
 *
 * Layers:
 *   - drivers/usb/dwc2_host.c  the controller (cz_hcd_*, cz_usbh_submit/cancel)
 *                              and the Host/Slave role manager;
 *   - drivers/usb/usbh/        enumeration, hub driver, class drivers
 *                              (SR9900 + CDC ECM Ethernet), shell commands.
 *
 * Threading: transfer completions run on the controller's worker thread
 * ("usbh-hc"), never in IRQ context.  They must not block; they may submit.
 * Driver probe/disconnect run on the enumeration thread ("usbh"), which may
 * block (synchronous control transfers).
 */
#pragma once
#include <cz/types.h>
#include <cz/usb_udc.h>     /* cz_usb_setup_t, CZ_USB_SPEED_*, CZ_USB_EP_*, CZ_ESHUTDOWN */

#ifndef CZ_EPIPE
#define CZ_EPIPE       32           /* endpoint stalled                         */
#endif
#ifndef CZ_EOVERFLOW
#define CZ_EOVERFLOW   75           /* babble / more data than the buffer      */
#endif

/* ---- standard descriptors ------------------------------------------------- */
enum {
    CZ_USB_DT_DEVICE = 1, CZ_USB_DT_CONFIG = 2, CZ_USB_DT_STRING = 3, CZ_USB_DT_INTERFACE = 4,
    CZ_USB_DT_ENDPOINT = 5, CZ_USB_DT_CS_INTERFACE = 0x24, CZ_USB_DT_HUB = 0x29,
};
typedef struct __attribute__((packed)) {
    u8  bLength, bDescriptorType;
    u16 bcdUSB;
    u8  bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    u16 idVendor, idProduct, bcdDevice;
    u8  iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
} cz_usb_device_desc_t;
typedef struct __attribute__((packed)) {
    u8  bLength, bDescriptorType;
    u16 wTotalLength;
    u8  bNumInterfaces, bConfigurationValue, iConfiguration, bmAttributes, bMaxPower;
} cz_usb_config_desc_t;
typedef struct __attribute__((packed)) {
    u8  bLength, bDescriptorType, bInterfaceNumber, bAlternateSetting, bNumEndpoints;
    u8  bInterfaceClass, bInterfaceSubClass, bInterfaceProtocol, iInterface;
} cz_usb_intf_desc_t;
typedef struct __attribute__((packed)) {
    u8  bLength, bDescriptorType, bEndpointAddress, bmAttributes;
    u16 wMaxPacketSize;
    u8  bInterval;
} cz_usb_ep_desc_t;

/* ---- devices ---------------------------------------------------------------- */
#define CZ_USBH_MAX_INTF 8
typedef struct cz_usbh_dev cz_usbh_dev_t;
struct cz_usbh_dev {
    /* read-only for class drivers */
    u8   addr;                      /* 1..127                                   */
    u8   speed;                     /* CZ_USB_SPEED_*                           */
    u8   depth;                     /* 0 = on the root port                     */
    u8   port;                      /* port of the parent hub (1-based), 0 root  */
    cz_usbh_dev_t *parent;          /* hub, NULL on the root port               */
    cz_usb_device_desc_t desc;
    u8  *config;                    /* active configuration, wTotalLength bytes */
    u16  config_len;
    u8   config_value;
    char manufacturer[32], product[48], serial[32];
    bool gone;                      /* unplugged: transfers fail -CZ_ESHUTDOWN  */
    /* private to the stack */
    u8   toggle[2][16];             /* [in][ep] next PID: 0 = DATA0, 1 = DATA1  */
    u8   ep_mps0;
    u32  gen;
    struct {
        const struct cz_usbh_driver *drv;
        void *priv;
    } bound[CZ_USBH_MAX_INTF];
    cz_usbh_dev_t *next;            /* list of all devices                      */
};

/* ---- transfers ------------------------------------------------------------- */
typedef struct cz_usbh_xfer cz_usbh_xfer_t;
struct cz_usbh_xfer {
    /* set by the caller */
    cz_usbh_dev_t *dev;
    u8    ep;               /* endpoint address, bit 7 = IN; 0 = control        */
    u8    type;             /* CZ_USB_EP_CONTROL / BULK / INTR                  */
    u16   mps;              /* wMaxPacketSize (control: 0 = the device's ep0)   */
    cz_usb_setup_t setup;   /* control only; the data stage direction is
                               bmRequestType bit 7, its length setup.wLength    */
    void *buf;              /* any alignment (the controller bounces)           */
    u32   length;           /* bytes to send / buffer size                      */
    bool  zero;             /* OUT: add a ZLP when length is a multiple of mps  */
    void (*complete)(cz_usbh_xfer_t *x);
    void *ctx;
    /* Interrupt IN through a hub's transaction translator (a full/low-speed
     * device behind the high-speed hub): the controller asks again this many
     * ms after a NAK (0 = 8), slowing down to interval_max_ms (0 = no
     * slowing) while the device keeps NAKing.  Without a translator the
     * hardware retries by itself and these are not used. */
    u16   interval_ms, interval_max_ms;
    /* set before complete() */
    u32   actual;           /* bytes transferred; IN completes on a short packet */
    int   status;           /* 0, -CZ_EPIPE (stall), -CZ_EIO, -CZ_EOVERFLOW,
                               -CZ_ESHUTDOWN (device gone / host stopped),
                               -CZ_ECANCELED, -CZ_ETIMEDOUT (sync helpers)      */
    /* private to the controller */
    cz_usbh_xfer_t *hc_next;
    uintptr_t hc_priv[4];
    u64   hc_since_ms, hc_due_ms;   /* split IN: polling since, next poll (0 = now) */
};

/* Queue a transfer (any thread, not IRQ).  IN transfers on bulk/interrupt
 * endpoints may stay pending as long as the device has nothing to send (the
 * controller retries NAKs in hardware: no CPU wakeups).  0 or <0 (then
 * complete() is not called). */
int  cz_usbh_submit(cz_usbh_xfer_t *x);
/* Abort a queued transfer; complete() runs later with -CZ_ECANCELED (or its
 * real status if it finished first).  0, or -CZ_ENOENT if not queued. */
int  cz_usbh_cancel(cz_usbh_xfer_t *x);

/* Synchronous helpers (thread context, never from a completion). */
int  cz_usbh_control(cz_usbh_dev_t *dev, u8 bmRequestType, u8 bRequest, u16 wValue, u16 wIndex,
                     void *data, u16 wLength, int timeout_ms);       /* bytes or <0 */
int  cz_usbh_bulk(cz_usbh_dev_t *dev, u8 ep, void *buf, u32 len, int timeout_ms); /* bytes or <0 */
int  cz_usbh_clear_halt(cz_usbh_dev_t *dev, u8 ep);
int  cz_usbh_set_interface(cz_usbh_dev_t *dev, u8 intf, u8 alt);
/* String descriptor as ASCII (non-ASCII -> '?'). Length or <0. */
int  cz_usbh_get_string(cz_usbh_dev_t *dev, u8 index, char *out, size_t n);

/* Descriptor walking over dev->config. */
const cz_usb_intf_desc_t *cz_usbh_find_intf(const cz_usbh_dev_t *dev, int num, int alt);
/* First endpoint of `intf` with this transfer type and direction, or NULL. */
const cz_usb_ep_desc_t *cz_usbh_find_ep(const cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf,
                                        int type, bool in);
/* Next descriptor of `type` after `from` (NULL = start) that still belongs to
 * the same interface (stops at the next interface descriptor).            */
const u8 *cz_usbh_next_desc(const cz_usbh_dev_t *dev, const void *from, int type);

/* ---- class drivers ------------------------------------------------------------ */
typedef struct cz_usbh_driver {
    const char *name;
    /* Pure check (no I/O): would this driver bind `intf` (alternate 0)?  The
     * stack also uses it to choose among several configurations. */
    bool (*match)(const cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf);
    /* Bind (enumeration thread, may block).  0 = bound (*priv kept), <0 = no. */
    int  (*probe)(cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf, void **priv);
    /* Unplug / host stop (enumeration thread).  Every transfer of the device
     * has completed (-CZ_ESHUTDOWN) before this runs; free everything. */
    void (*disconnect)(cz_usbh_dev_t *dev, void *priv);
    struct cz_usbh_driver *next;
} cz_usbh_driver_t;
int  cz_usbh_register_driver(cz_usbh_driver_t *drv);
/* Mark another interface of `dev` as taken by `drv` (e.g. the CDC data
 * interface), so no driver is offered it. */
void cz_usbh_claim_intf(cz_usbh_dev_t *dev, u8 intf, const cz_usbh_driver_t *drv);

/* ---- status --------------------------------------------------------------------- */
enum { CZ_USBH_ROLE_NONE = 0, CZ_USBH_ROLE_DEVICE, CZ_USBH_ROLE_HOST };
typedef struct {
    bool running;           /* host mode is on                                  */
    bool port_connected;    /* something on the root port                       */
    int  role;              /* CZ_USBH_ROLE_*                                   */
    int  switch_pos;        /* 1 = Host, 0 = Slave, -1 = unknown                */
    int  root_speed;        /* CZ_USB_SPEED_*                                   */
    u32  channels, irqs, xfers, errors, stalls, retries;
    int  devices;
    const char *last_error;
} cz_usbh_info_t;
int  cz_usbh_info(cz_usbh_info_t *out);
/* Iterate the attached devices (enumeration order); NULL starts / ends. */
cz_usbh_dev_t *cz_usbh_next_dev(cz_usbh_dev_t *prev);
/* Start / stop host mode by hand (shell `usbhost`).  Normally the switch
 * decides (see docs/modules/usb-host.md). */
int  cz_usbh_start(void);
void cz_usbh_stop(void);

/* ---- controller <-> stack (drivers/usb internal) -------------------------------- */
/* Implemented by the controller (dwc2_host.c): */
bool cz_hcd_running(void);
bool cz_hcd_port_connected(void);
int  cz_hcd_port_reset(int *speed);         /* 50 ms root reset; speed CZ_USB_SPEED_* */
/* Complete every transfer of dev (-CZ_ESHUTDOWN); the completions run before
 * this returns, on the calling thread. */
void cz_hcd_abort_dev(cz_usbh_dev_t *dev);
bool cz_hcd_needs_split(const cz_usbh_dev_t *dev);
int  cz_usbh_hc_info(cz_usbh_info_t *out);  /* controller part of cz_usbh_info  */
int  cz_usbh_check_switch(void);            /* re-read the switch: 1 Host, 0 Slave */
struct cz_tty;
void cz_usbh_dump_regs(struct cz_tty *t);
/* `usbhost trace`: record the next channel interrupts of device addr (0 =
 * any device, < 0 = stop), and print them. */
void cz_usbh_trace(int addr);
void cz_usbh_trace_show(struct cz_tty *t);
/* Implemented by the stack (usbh/usbh_core.c), called on the worker thread: */
void cz_usbh_root_event(bool connected);
void cz_usbh_host_stopped(void);            /* controller off: forget every device  */
