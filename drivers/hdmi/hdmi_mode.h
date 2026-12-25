/* Display timings, and the choice of one from a monitor's EDID (portable). */
#ifndef CZ_HDMI_MODE_H
#define CZ_HDMI_MODE_H
#include <cz/types.h>
#include <stddef.h>

/* GET/SET_DISPLAY_TIMING payload (vc4_firmware_kms.c struct set_timings), 36 bytes. */
typedef struct CZ_PACKED {
    u8  display, pad;
    u16 vic;
    u32 clock_khz;
    u16 hdisplay, hsync_start, hsync_end, htotal, hskew;
    u16 vdisplay, vsync_start, vsync_end, vtotal, vscan;
    u16 vrefresh, pad2;
    u32 flags;
} timings_t;
_Static_assert(sizeof(timings_t) == 36, "timings layout");

#define HDMI_T_HSYNC_POS   0x001u
#define HDMI_T_VSYNC_POS   0x002u
#define HDMI_T_ASPECT_4_3  0x010u
#define HDMI_T_ASPECT_16_9 0x020u
#define HDMI_T_RGB_LIMITED 0x100u
#define HDMI_T_DVI         0x200u

/* The monitor's preferred mode if it is progressive, at most 1920x1200 and
 * max_khz; else the best other mode it lists; else 640x480, which every
 * monitor takes.  Always fills t (display is left 0). */
void hdmi_pick_mode(const u8 *edid, int len, u32 max_khz, timings_t *t);
#endif
