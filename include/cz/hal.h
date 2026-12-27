/* Hardware abstraction layer used by the OS above the drivers.
 *
 * Each HAL has two backends:
 *   - hardware (real Cardputer Zero): ST7789V, TCA8418, ES8389, SD, CYW43...
 *   - paravirtual (CZ_PLATFORM_EMU): shared memory window, see cz/pv.h
 * The backend registers itself with cz_*_register_backend() at init time;
 * users only call the functions below.
 */
#pragma once
#include <cz/types.h>
#include <cz/keys.h>

/* ======================= display ========================================= */
typedef struct {
    int x0, y0, x1, y1;   /* inclusive-exclusive: [x0,x1) x [y0,y1) */
} cz_rect_t;

typedef struct cz_display_ops {
    const char *name;
    /* Push a rectangle of a full-screen RGB565 frame buffer (stride = width).
     * May be asynchronous (DMA); must copy or finish before the next call. */
    int  (*flush)(const u16 *fb, const cz_rect_t *r);
    void (*wait_idle)(void);
    void (*set_backlight)(int percent);     /* 0..100 */
    void (*set_power)(bool on);             /* panel sleep in/out */
    /* Optional: synchronous full-frame flush usable with IRQs masked and
     * the scheduler stopped (kernel panic screen).  Must busy-poll (no
     * sleeping, no IRQs), abort/reset any DMA in flight, wake the panel and
     * turn the backlight on if needed.  If NULL the panic screen is only
     * drawn on the emulator (PV flush is a plain memory copy). */
    int  (*flush_polled)(const u16 *fb, const cz_rect_t *r);
    /* Optional: cz_display_show(). */
    int  (*show)(const u16 *px);
} cz_display_ops_t;
void cz_display_register_backend(const cz_display_ops_t *ops);
int  cz_display_flush(const u16 *fb, const cz_rect_t *r);
/* A whole picture, sent from where it is: no copy and no comparison with the
 * last one.  px is from cz_dma_alloc() and stays as it is until the next show or flush has returned, or
 * cz_display_wait_idle().  Waits for the transfer before it.  -CZ_ENOSYS when
 * the backend cannot, -CZ_EAGAIN when the panel is off or lent: use flush.
 * The next flush sends the whole of its picture, whatever rectangle it names:
 * it must be a complete one.  Applications use cz_gfx_direct(). */
int  cz_display_show(const u16 *px);
void cz_display_wait_idle(void);
void cz_display_set_backlight(int percent);
int  cz_display_get_backlight(void);
void cz_display_set_power(bool on);
bool cz_display_is_on(void);

/* ======================= input =========================================== */
/* Keyboard driver (or PV backend) pushes events; consumers (UI) pop them.  */
void cz_input_push(const cz_key_event_t *ev);       /* [IRQ-safe] */
/* Pop next event; timeout ms (-1 forever, 0 poll). Returns 1 if got event, 0 timeout. */
int  cz_input_get(cz_key_event_t *ev, int timeout_ms);
u64  cz_input_last_activity_ms(void);               /* for power management */
/* Optional listener called for every event (thread context, before queueing).
 * Return true to consume the event (e.g. global hotkeys, wake from sleep). */
typedef bool (*cz_input_hook_t)(const cz_key_event_t *ev);
void cz_input_add_hook(cz_input_hook_t hook);
/* Matrix -> key translation shared by TCA8418 and the PV "matrix" events. */
void cz_keyboard_matrix_event(int row, int col, bool pressed);
void cz_keyboard_set_leds(bool sym, bool caps, bool fn);

/* ======================= audio output ==================================== */
typedef struct cz_audio_ops {
    const char *name;
    int  (*open)(u32 sample_rate, int channels);    /* S16LE interleaved */
    /* Queue frames; may block until space is available. Returns frames queued. */
    int  (*write)(const i16 *frames, size_t nframes);
    size_t (*queued)(void);              /* frames still buffered (latency) */
    void (*close)(void);                 /* drain + power down codec/amp */
    void (*set_volume)(int percent);     /* 0..100, hardware volume if possible */
    bool (*headphones)(void);
    /* optional (NULL -> -CZ_ENOSYS): */
    int  (*flush)(void);                 /* drop all queued frames now */
    int  (*pause)(bool pause);           /* hold / resume output, keep queued frames */
    u32  (*underruns)(void);             /* times the output ran dry, since boot */
} cz_audio_ops_t;
void cz_audio_register_backend(const cz_audio_ops_t *ops);
/* One stream per calling thread; several are mixed (more control: cz/audio_stream.h).
 * Opening again with another format changes it without a gap. */
int  cz_audio_open(u32 sample_rate, int channels);
int  cz_audio_write(const i16 *frames, size_t nframes);
size_t cz_audio_queued(void);
void cz_audio_close(void);
void cz_audio_set_volume(int percent);
int  cz_audio_get_volume(void);
bool cz_audio_headphones(void);
/* Drop everything queued (seek / skip / stop without the ~150 ms tail).
 * Returns 0, or -CZ_ENOSYS if the backend cannot.  The stream stays open. */
int  cz_audio_flush(void);
/* Pause: output goes silent at once; the queued frames are kept and play
 * first on resume.  While paused cz_audio_write() returns -CZ_EAGAIN and
 * cz_audio_queued() still counts the held frames.  cz_audio_flush() drops
 * them; cz_audio_open()/close() end the pause.  Returns 0, -CZ_EINVAL (no
 * stream open) or -CZ_ENOSYS. */
int  cz_audio_pause(bool pause);

/* ======================= block devices =================================== */
typedef struct cz_blockdev {
    const char *name;               /* "sd0" */
    u32  block_size;                /* 512 */
    u64  num_blocks;
    int  (*read)(struct cz_blockdev *d, u64 lba, u32 count, void *buf);
    int  (*write)(struct cz_blockdev *d, u64 lba, u32 count, const void *buf);
    int  (*sync)(struct cz_blockdev *d);
    void *priv;
} cz_blockdev_t;
int  cz_blockdev_register(cz_blockdev_t *d);
cz_blockdev_t *cz_blockdev_find(const char *name);
int  cz_blockdev_unregister(cz_blockdev_t *d);   /* 0 or -CZ_ENOENT */

/* ======================= battery / power sensing ========================== */
typedef struct {
    int  percent;      /* 0..100, -1 unknown */
    int  millivolts;   /* -1 unknown */
    bool charging;
    bool external_power;
} cz_battery_t;
int  cz_battery_get(cz_battery_t *b);
typedef struct cz_battery_ops { int (*get)(cz_battery_t *b); } cz_battery_ops_t;
void cz_battery_register_backend(const cz_battery_ops_t *ops);

/* ======================= RTC ============================================== */
typedef struct cz_rtc_ops {
    int (*get)(i64 *unix_seconds);
    int (*set)(i64 unix_seconds);
} cz_rtc_ops_t;
void cz_rtc_register_backend(const cz_rtc_ops_t *ops);
int  cz_rtc_get(i64 *unix_seconds);
int  cz_rtc_set(i64 unix_seconds);
