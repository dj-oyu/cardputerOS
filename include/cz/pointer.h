/* Pointing devices: mice, trackballs, tablets (owner: gui/ui).
 *
 * Drivers (drivers/usb/usbh/usbh_hid.c, ...) report what the device sent;
 * the UI moves the cursor and routes clicks: on the HDMI desktop to the
 * window manager (title bars, taskbar, menu) and to the window under the
 * cursor, on the LCD to the foreground app (docs/modules/gui.md, "Mouse").
 * Apps see CZ_UI_EV_POINTER events (cz/ui.h) once they ask for them.
 *
 * A build without gui/ui links: drivers reference these weakly.
 */
#pragma once
#include <cz/types.h>

/* buttons (bit set = held) */
#define CZ_PTR_LEFT    0x01u
#define CZ_PTR_RIGHT   0x02u
#define CZ_PTR_MIDDLE  0x04u
#define CZ_PTR_BACK    0x08u
#define CZ_PTR_FORWARD 0x10u

#define CZ_PTR_ABS_MAX 32767      /* absolute axes are scaled to 0..this */

typedef struct {
    i16  dx, dy;          /* relative motion in device counts, +x right, +y down */
    i8   wheel;           /* detents, + = scroll up (away from the user) */
    i8   pan;             /* horizontal wheel / tilt, + = right */
    u8   buttons;         /* CZ_PTR_* held now */
    bool absolute;        /* tablets, touch screens: x, y are valid */
    u16  x, y;            /* 0..CZ_PTR_ABS_MAX across the screen */
} cz_pointer_report_t;

/* One report from a device.  Thread context (USB completions included),
 * never an IRQ; does not block.  Motion is coalesced, button changes are
 * kept in order. */
void cz_pointer_report(const cz_pointer_report_t *r);
/* A device came (true) or went (false).  The cursor hides when the last
 * one goes. */
void cz_pointer_attach(bool on);

typedef struct {
    int  devices;         /* attached pointing devices */
    u32  reports;         /* reports since boot */
    u32  clicks;          /* button presses since boot */
    bool desktop;         /* the cursor is on the HDMI desktop (else the LCD) */
    bool visible;
    int  x, y;            /* cursor: LCD logical pixels, or desktop logical pixels */
} cz_pointer_info_t;
int  cz_pointer_info(cz_pointer_info_t *out);
