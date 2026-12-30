/* Display driver extras (owner: drivers/display).
 *
 * The normal way to use the screen is the display HAL in <cz/hal.h>
 * (cz_display_flush / wait_idle / set_backlight / set_power).  This header
 * adds a few driver-level helpers: the boot splash renderer, the backlight
 * curve and transfer statistics (for `lcd` / power tuning).               */
#pragma once
#include <cz/types.h>

/* Render the CardputerOS boot splash into a CZ_LCD_WIDTH x CZ_LCD_HEIGHT
 * RGB565 buffer (native little-endian u16, stride = width).  `status` is an
 * optional one-line text shown near the bottom (NULL = "booting...").
 * Self-contained (own 5x8 font), does not depend on gui/.               */
void cz_display_splash_render(u16 *fb, const char *status);

/* Backlight curve: percent (0..100, perceptual / CIE 1931 lightness) ->
 * PWM duty in permille (0..1000).  0 % -> 0 (off), 100 % -> 1000.        */
int  cz_display_bl_permille(int percent);

/* Transfer statistics of the active display backend. */
typedef struct {
    const char *backend;     /* "st7789" / "pv-display" / NULL           */
    u32  flushes;            /* cz_display_flush calls                   */
    u32  flushes_skipped;    /* nothing changed -> nothing sent          */
    u32  rects_sent;         /* changed areas sent (each may be many strips) */
    u64  pixels_sent;        /* pixels pushed to the panel               */
    u32  dma_chunks;         /* DMA transfers started                    */
    u32  errors;             /* DMA timeouts / SPI errors                */
    u64  busy_us;            /* total time the panel link was busy       */
    u32  sleeps, wakes;      /* panel sleep-in / sleep-out cycles        */
    int  state;              /* 0 init, 1 on, 2 off (sleeping)           */
    int  backlight_permille; /* last duty written to the PWM (-1 n/a)    */
} cz_display_stats_t;
void cz_display_get_stats(cz_display_stats_t *st);
int  cz_st7789_recover(void); /* restore controller and shadow on next active display */
u32  cz_st7789_shows(void);  /* pictures of cz_display_show()            */

/* ST7789 raw mode, for a DMA chain that sends whole frames on its own
 * (drivers/vc/v3d_dma_chain.c).  begin waits for the driver to go idle,
 * keeps it off the bus, sets a full-screen window and sends RAMWR; the
 * chain then sends RAMWR + 320x170 big-endian RGB565 pixels per frame.
 * end gives the bus back and redraws the panel from the driver's copy.
 * Flushes made meanwhile only reach the driver's copy.  -CZ_EAGAIN when
 * the panel is off.                                                    */
#include <cz/soc.h>
int  cz_st7789_raw_begin(void);
void cz_st7789_raw_end(void);
void cz_st7789_raw_spi(cz_spi_cfg_t *data, u32 *cmd_hz);   /* its SPI settings */

/* Limit of the pixel clock until the next boot, 10 to 62.5 MHz (ST7789V: 16 ns
 * per write); 0 only asks.  Returns the real clock.                     */
u32  cz_st7789_set_hz(u32 hz);

/* Width of the upright strips a tall change is sent in, until the next boot: > 0
 * from the right (the way the panel refreshes), < 0 from the left, 0 row by row. */
#define CZ_ST7789_STRIPS_ASK 0x7FFF
int  cz_st7789_set_strips(int px);
