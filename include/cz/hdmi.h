/* HDMI output (owner: drivers/hdmi).
 *
 * The Raspberry Pi firmware owns the HDMI encoder, the PHY and the pixel
 * clocks: it reads the EDID and picks the mode (config.txt hdmi_group /
 * hdmi_mode override it).  CardputerOS only supplies pixels:
 *
 *  * Hardware: "firmware KMS" planes (mailbox SET_PLANE, as Linux'
 *    vc4-fkms does).  The scan-out buffers live in ARM RAM; the HVS reads
 *    them over the bus and scales them to the screen, so a buffer smaller
 *    than the mode costs less memory bandwidth.  Up to CZ_HDMI_PLANES layers
 *    (the window manager uses one, for the desktop).
 *  * QEMU / emulator: the classic mailbox frame buffer (ALLOCATE_BUFFER),
 *    which QEMU's bcm2835_fb shows; one layer, no scaling.
 *
 * Nothing scans out and the output is powered down (SET_DISPLAY_POWER)
 * while no buffer is shown, while no sink is connected (HPD, GPIO28, edge
 * interrupt: no polling) and while cz_hdmi_set_power(false).
 */
#pragma once
#include <cz/types.h>

#define CZ_HDMI_PLANES 4

typedef struct {
    bool connected;        /* a sink is plugged in (HPD) */
    bool active;           /* the firmware drives the output (timing known) */
    bool on;               /* output powered (not blanked by us) */
    int  width, height;    /* active mode */
    int  refresh_hz;
    u32  pixel_khz;        /* 0 = unknown (the cut-down firmware does not tell) */
    int  mm_w, mm_h;       /* screen size from the EDID, 0 = unknown */
    char monitor[14];      /* EDID monitor name, "" = unknown */
    int  display_id;       /* firmware display number (2 = HDMI0) */
    const char *method;    /* "plane", "fb" or "none" */
    u32  planes_set;       /* SET_PLANE calls */
    u32  hotplugs;         /* HPD edges seen */
} cz_hdmi_info_t;

/* Pixel formats of a layer. */
enum { CZ_HDMI_RGB565 = 16, CZ_HDMI_XRGB8888 = 32, CZ_HDMI_ARGB8888 = 33 };

typedef struct {
    void *pixels;          /* ARM address of the first pixel */
    int   width, height;   /* source size in pixels */
    int   pitch;           /* bytes per row */
    int   format;          /* CZ_HDMI_* */
    int   dst_x, dst_y;    /* position on the screen */
    int   dst_w, dst_h;    /* size on the screen (0 = source size); the HVS scales */
    int   layer;           /* stacking order, higher = in front */
    u8    alpha;           /* 255 = opaque (ARGB8888 also uses per-pixel alpha,
                              premultiplied: colour channels already scaled by it) */
} cz_hdmi_layer_t;

/* State of the output.  Cheap (cached; the EDID is read once per plug). */
void cz_hdmi_info(cz_hdmi_info_t *out);
bool cz_hdmi_connected(void);

/* Allocate a scan-out buffer for w x h pixels of the given format: ARM RAM
 * (cacheable; call cz_hdmi_flush for what you drew) on hardware, the
 * firmware frame buffer in QEMU (then w x h must equal the mode, and only
 * one buffer exists).  Returns the pixels and the pitch, NULL on failure. */
void *cz_hdmi_alloc(int w, int h, int format, int *pitch);
void  cz_hdmi_free(void *pixels);

/* Show (or move / rescale) layer n (0 .. CZ_HDMI_PLANES-1).  NULL hides it.
 * Showing the first layer powers the output up, hiding the last one powers
 * it down. */
int  cz_hdmi_set_layer(int n, const cz_hdmi_layer_t *l);
/* Make rows y0..y1 (exclusive) of a buffer visible after drawing into it:
 * writes the CPU cache back (hardware path; nothing in QEMU). */
void cz_hdmi_flush(const void *pixels, int pitch, int y0, int y1);

/* Blank (false) or unblank the output without forgetting the layers. */
void cz_hdmi_set_power(bool on);

/* Hot-plug notifications (thread context, from the hdmi worker). */
typedef void (*cz_hdmi_listener_t)(bool connected, void *arg);
void cz_hdmi_add_listener(cz_hdmi_listener_t fn, void *arg);

/* Raw EDID (128-byte blocks), cached.  Returns the bytes copied. */
int  cz_hdmi_edid(u8 *buf, int len);
