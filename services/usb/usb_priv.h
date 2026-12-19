/* services/usb internals: gadget core <-> function (mass storage).
 * Portable: compiled into the kernel and into tests/host/usb.             */
#pragma once
#include <cz/types.h>
#include <cz/usb_udc.h>

/* pid.codes open source VID + its test PID (https://pid.codes/1209/0001/) */
#define USBG_VID            0x1209
#define USBG_PID            0x0001
#define USBG_MANUFACTURER   "CardputerOS"
#define USBG_PRODUCT        "Cardputer Zero"
#define USBG_EP_IN          0x81
#define USBG_EP_OUT         0x01
#define USBG_EP0_MPS        64
#define USBG_MAX_POWER_MA   100

/* USB 2.0 chapter 9 */
enum {
    USB_REQ_GET_STATUS = 0x00, USB_REQ_CLEAR_FEATURE = 0x01, USB_REQ_SET_FEATURE = 0x03,
    USB_REQ_SET_ADDRESS = 0x05, USB_REQ_GET_DESCRIPTOR = 0x06, USB_REQ_SET_DESCRIPTOR = 0x07,
    USB_REQ_GET_CONFIGURATION = 0x08, USB_REQ_SET_CONFIGURATION = 0x09,
    USB_REQ_GET_INTERFACE = 0x0A, USB_REQ_SET_INTERFACE = 0x0B, USB_REQ_SYNCH_FRAME = 0x0C,
};
enum {
    USB_DT_DEVICE = 1, USB_DT_CONFIG = 2, USB_DT_STRING = 3, USB_DT_INTERFACE = 4,
    USB_DT_ENDPOINT = 5, USB_DT_DEVICE_QUALIFIER = 6, USB_DT_OTHER_SPEED_CONFIG = 7,
};
#define USB_DIR_IN          0x80
#define USB_TYPE_MASK       0x60
#define USB_TYPE_STANDARD   0x00
#define USB_TYPE_CLASS      0x20
#define USB_RECIP_MASK      0x1F
#define USB_RECIP_DEVICE    0x00
#define USB_RECIP_INTERFACE 0x01
#define USB_RECIP_ENDPOINT  0x02
#define USB_FEAT_ENDPOINT_HALT  0
#define USB_FEAT_REMOTE_WAKEUP  1
#define USB_FEAT_TEST_MODE      2

/* The single function of the gadget.  Default shape: one interface with a
 * bulk IN (USBG_EP_IN) and a bulk OUT (USBG_EP_OUT) endpoint.  A function
 * with more interfaces (CDC ACM: communication + data interface) supplies
 * its interface/endpoint descriptors through ifdesc() and may add one
 * interrupt IN endpoint; the bulk pair stays USBG_EP_IN / USBG_EP_OUT. */
enum { USBG_EV_RESET, USBG_EV_DISCONNECT, USBG_EV_SUSPEND, USBG_EV_RESUME };
typedef struct usbg_func {
    u8   cls, subcls, proto;          /* interface class triple               */
    /* SET_CONFIGURATION(1) / SET_INTERFACE(0): endpoints are enabled.        */
    void (*enable)(int speed, u16 maxpacket);
    /* Endpoints were disabled (their requests complete with -CZ_ESHUTDOWN).
     * host_released: SET_CONFIGURATION(0) by the host (not a reset).        */
    void (*disable)(bool host_released);
    /* Class requests addressed to interface 0 (see cz_usb_gadget_ops_t.setup). */
    int  (*setup)(const cz_usb_setup_t *s);
    /* CLEAR_FEATURE(ENDPOINT_HALT) allowed?  false while wedged (BOT). */
    bool (*may_clear_halt)(u8 ep);
    void (*event)(int ev, int speed);  /* USBG_EV_*                          */
    /* optional (zero = default shape) */
    u8   dev_cls, dev_subcls, dev_proto;   /* device descriptor class triple   */
    u8   n_ifaces;                          /* 0 = 1                            */
    /* Interface + endpoint descriptors that follow the configuration header
     * at bus speed `speed` (bulk maxpacket 512 at high, 64 at full speed).
     * Returns their length. */
    int  (*ifdesc)(u8 *p, int max, int speed);
    u8   intr_ep;                           /* extra interrupt IN endpoint, 0 none */
    u16  intr_mps;
} usbg_func_t;

/* Gadget core (gadget.c) */
int  usbg_start(const usbg_func_t *f, const char *serial);   /* cz_udc_start */
void usbg_stop(void);
int  usbg_ep0_reply(const void *data, u32 len, u16 wLength);  /* IN data stage */
/* Descriptor of `type`/`index` as sent at bus speed `speed` (also used by
 * the host tests).  Returns its length or -1. */
int  usbg_descriptor(u8 type, u8 index, int speed, u8 *buf, int max);

/* Mass storage (msc.c) */
extern const usbg_func_t usb_msc_func;
/* CDC ACM serial console (acm.c) */
extern const usbg_func_t usb_acm_func;
/* Set by the serial console (acm.c): msc.c calls it with true before it takes
 * the port and false after giving it back.  Single port, one function. */
extern void (*usbg_port_hook)(bool taken);
#define USBG_EP_NOTIFY      0x82
