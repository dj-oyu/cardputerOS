/* USB device controller (UDC) interface.
 *
 * Contract between three modules (do not change without updating all):
 *   - services/usb   : owns the dispatcher (cz_udc_* below), the gadget core
 *                      (ep0 standard requests, descriptors) and the mass
 *                      storage function.  The only user of this API.
 *   - drivers/usb    : DWC2 (BCM2837 DWC_otg core at 0x7E980000) in device
 *                      mode.  Real hardware.  Registers with
 *                      cz_udc_register_driver() on CZ_PLATFORM_HW (and on
 *                      plain QEMU, where it must fail cleanly).
 *   - drivers/pv     : paravirtual UDC (emulator, CZPV_F_USB).  Registers on
 *                      CZ_PLATFORM_EMU.
 * Exactly one driver is registered at a time (the first one wins).
 *
 * Threading: every callback (gadget ops, request completions) runs in thread
 * context on the UDC driver's own worker thread, never in IRQ context and
 * never nested inside a cz_udc_* call made by the gadget.  Gadget code may call
 * any cz_udc_* function from a callback.
 *
 * Endpoint addresses use USB notation: bit 7 = IN (device->host), bits 3..0 =
 * number.  0x00 is the control endpoint.
 */
#pragma once
#include <cz/types.h>

/* Request status codes used below (not in cz/types.h; same values as errno.h). */
#ifndef CZ_ESHUTDOWN
#define CZ_ESHUTDOWN   108
#endif
#ifndef CZ_ECANCELED
#define CZ_ECANCELED   125
#endif

enum { CZ_USB_SPEED_UNKNOWN = 0, CZ_USB_SPEED_LOW = 1, CZ_USB_SPEED_FULL = 2, CZ_USB_SPEED_HIGH = 3 };
enum { CZ_USB_EP_CONTROL = 0, CZ_USB_EP_ISOC = 1, CZ_USB_EP_BULK = 2, CZ_USB_EP_INTR = 3 };

typedef struct __attribute__((packed)) cz_usb_setup {
    u8  bmRequestType;      /* bit 7: 1 = device-to-host data stage */
    u8  bRequest;
    u16 wValue, wIndex, wLength;
} cz_usb_setup_t;

typedef struct cz_usb_req cz_usb_req_t;
struct cz_usb_req {
    /* set by the gadget */
    void  *buf;             /* any alignment: the UDC copies / bounces as needed  */
    u32    length;          /* IN: bytes to send.  OUT: buffer size               */
    bool   zero;            /* IN: add a zero-length packet when length is a
                               non-zero multiple of maxpacket                     */
    void (*complete)(cz_usb_req_t *r);
    void  *ctx;             /* for the gadget                                     */
    /* set by the UDC before complete() */
    u32    actual;          /* bytes transferred.  OUT completes when the buffer
                               is full or on a short packet                       */
    int    status;          /* 0, -CZ_ESHUTDOWN (disconnect / bus reset / ep
                               disabled), -CZ_ECANCELED (dequeued), -CZ_EIO       */
    /* private to the UDC */
    cz_usb_req_t *udc_next;
    uintptr_t     udc_priv[4];
};

/* Events from the UDC to the gadget. */
typedef struct cz_usb_gadget_ops {
    /* Bus reset finished: device address 0, unconfigured, every non-zero
     * endpoint disabled (their requests completed with -CZ_ESHUTDOWN first).
     * speed = CZ_USB_SPEED_*. */
    void (*reset)(void *ctx, int speed);
    /* Host gone (VBUS / session lost or soft-disconnect).  Same cleanup as
     * reset.  A later reset() means a host is back. */
    void (*disconnect)(void *ctx);
    void (*suspend)(void *ctx);          /* optional (may be NULL) */
    void (*resume)(void *ctx);           /* optional (may be NULL) */
    /* A SETUP packet arrived on ep0.  SET_ADDRESS is handled inside the UDC
     * and never passed here.  The gadget must, before returning:
     *   - data stage (wLength > 0): queue exactly one request on ep 0x00
     *     (IN data if bmRequestType bit 7, else an OUT buffer); the UDC runs
     *     the status stage itself after that request completes;
     *   - no data stage: just return 0, the UDC sends the status ZLP;
     *   - reject: return < 0, the UDC stalls ep0 for this request.
     * IN data shorter than wLength ends with a short packet / ZLP as USB
     * requires (the UDC takes care of it). */
    int  (*setup)(void *ctx, const cz_usb_setup_t *s);
} cz_usb_gadget_ops_t;

/* ---- driver side (drivers/usb, drivers/pv) ------------------------------- */
struct cz_udc_info;
typedef struct cz_udc_driver {
    const char *name;                         /* "dwc2", "pv"                  */
    int  (*start)(const cz_usb_gadget_ops_t *ops, void *ctx);
                                              /* power up + soft-connect       */
    void (*stop)(void);                       /* soft-disconnect + power down;
                                                 completes all requests with
                                                 -CZ_ESHUTDOWN before returning */
    int  (*ep_enable)(u8 addr, int type, u16 maxpacket);
    int  (*ep_disable)(u8 addr);
    int  (*ep_queue)(u8 addr, cz_usb_req_t *r);
    int  (*ep_dequeue)(u8 addr, cz_usb_req_t *r);
    int  (*ep_set_halt)(u8 addr, bool halt);  /* clear also resets the toggle  */
    bool (*ep_is_halted)(u8 addr);
    void (*set_configured)(bool configured);  /* info only (status, LEDs)      */
    void (*info)(struct cz_udc_info *out);    /* fill the driver part          */
} cz_udc_driver_t;
int  cz_udc_register_driver(const cz_udc_driver_t *drv);   /* 0, -CZ_EBUSY */

/* ---- gadget side (services/usb implements these wrappers) ---------------- */
typedef struct cz_udc_info {
    const char *driver;     /* NULL: no UDC on this platform                      */
    bool started;           /* controller powered and soft-connected             */
    bool connected;         /* a host reset the bus and has not gone away        */
    bool configured;        /* SET_CONFIGURATION != 0                            */
    bool suspended;
    int  speed;             /* CZ_USB_SPEED_*                                    */
    u8   address;
    u32  resets, setups, irqs, errors;
    u64  in_bytes, out_bytes;
} cz_udc_info_t;

bool cz_udc_present(void);
int  cz_udc_start(const cz_usb_gadget_ops_t *ops, void *ctx);   /* -CZ_ENODEV, -CZ_EBUSY */
void cz_udc_stop(void);
int  cz_udc_ep_enable(u8 addr, int type, u16 maxpacket);
int  cz_udc_ep_disable(u8 addr);
int  cz_udc_ep_queue(u8 addr, cz_usb_req_t *r);    /* addr 0x00: ep0 data stage */
int  cz_udc_ep_dequeue(u8 addr, cz_usb_req_t *r);
int  cz_udc_ep_set_halt(u8 addr, bool halt);
bool cz_udc_ep_is_halted(u8 addr);
int  cz_udc_info(cz_udc_info_t *out);
/* Addition (services/usb): forwards to the driver's set_configured (info). */
void cz_udc_set_configured(bool configured);
