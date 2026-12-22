/* Internal interface between the audio core (core.c) and its backends
 * (pv_audio.c, null_audio.c, hw_audio.c).  Not a public header.
 *
 * The core registers the single cz_audio_ops_t with the HAL and handles
 * everything that is backend independent: format conversion (resampling,
 * mono->stereo), UI beeps (mixed into a running stream or played on a short
 * internal stream), stream ownership and statistics.  Backends only move
 * frames in a format they declared native.                                 */
#pragma once
#include <cz/types.h>
#include <cz/audio_drv.h>

typedef struct audio_backend {
    const char *name;
    /* Map a requested format to what the backend runs (may be identical). */
    void   (*choose)(u32 rate, int ch, u32 *out_rate, int *out_ch);
    /* Start a stream / switch format (the core drained the old one first). */
    int    (*open)(u32 rate, int ch);
    /* Queue frames in the opened format; blocks while full. Returns frames
     * accepted (== n unless error) or -CZ_E*. */
    int    (*write)(const i16 *frames, size_t n);
    size_t (*queued)(void);
    /* drop all queued frames now; copy those not yet played (oldest first, up
     * to cap frames in the backend format) to save when save != NULL.
     * Returns frames saved.  NULL: the core closes and reopens instead. */
    size_t (*flush)(i16 *save, size_t cap);
    void   (*drain)(void);          /* wait until queued audio has been played  */
    void   (*close)(void);          /* stream finished (power down may be lazy) */
    void   (*set_volume)(int percent);
    bool   (*headphones)(void);
    void   (*status)(cz_audio_status_t *st);   /* fill power/output/underruns/buffer */
} audio_backend_t;

void audio_core_register(const audio_backend_t *be);

/* The codec's microphones (mic.c is the only caller, one stream at a time). */
typedef struct audio_mic {
    bool (*available)(int source);                       /* CZ_MIC_BUILTIN / HEADSET */
    int  (*start)(int source, u32 rate, int gain_db);    /* returns the rate it runs at, or -CZ_E* */
    int  (*read)(i16 *mono, size_t n, int timeout_ms);   /* waits for some; 0 on timeout */
    u32  (*rate)(void);                                  /* now (playback may change it) */
    void (*stop)(void);
    void (*set_gain)(int db);
    u32  (*overruns)(void);
} audio_mic_t;
void audio_mic_register(const audio_mic_t *be);

/* backends' init hooks (called by core init in platform order) */
int  audio_pv_init(void);
int  audio_null_init(void);
int  audio_hw_init(void);

/* mix a pending UI beep into frames about to be queued (core, thread ctx) */
void audio_core_mix_beep(i16 *frames, size_t n, int ch);

#define AUDIO_TAG "audio"

/* hardware backend bring-up helpers (shell `audio codec|reg|bclk`) */
typedef struct {
    int  state;                     /* 0 off, 1 standby, 2 on */
    bool codec_ok, amp, hp, hp_raw, hp_irq;
    u32  bclk_fs;
} audio_hw_info_t;
bool audio_hw_present(void);        /* es8389 answered on I2C (hw backend active) */
void audio_hw_get_info(audio_hw_info_t *in);
int  audio_hw_set_bclk_fs(u32 fs);  /* 32 or 64, applied at the next power up */
int  audio_hw_codec_reg(u8 reg, int val, u8 *out);   /* val < 0: read only */

/* debug: force the backend rate (0 = automatic); used by `audio force` */
void audio_core_force_rate(u32 rate);
u32  audio_core_forced_rate(void);
