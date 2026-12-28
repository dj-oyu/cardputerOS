/* System services: audio player, power manager, settings, board helpers. */
#pragma once
#include <cz/types.h>

/* ============ settings (owner: services/settings in fs/ module) ============
 * Persistent key/value store at /sd/system/settings.ini ("key=value" lines).
 * Kept in RAM, written back (debounced) on change.  Keys are dotted:
 *   display.brightness=60  power.dim_s=20  power.sleep_s=60  wifi.autoconnect=1
 *   ssh.enabled=1 ssh.password=cardputer  audio.volume=50  bt.name=Cardputer  */
const char *cz_setting_get(const char *key, const char *def);
int  cz_setting_get_int(const char *key, int def);
int  cz_setting_set(const char *key, const char *value);
int  cz_setting_set_int(const char *key, int value);
int  cz_settings_save(void);

/* ============ audio player (owner: services/player) ======================== */
enum { CZ_PLAYER_STOPPED = 0, CZ_PLAYER_PLAYING = 1, CZ_PLAYER_PAUSED = 2 };
typedef struct {
    int  state;
    char path[256];
    char title[96], artist[64], album[64];
    u32  position_ms, duration_ms;
    u32  sample_rate;
    int  channels;
    int  index, count;      /* position in queue */
    bool shuffle, repeat;
} cz_player_status_t;
int  cz_player_play_file(const char *path);
int  cz_player_queue_dir(const char *dir, bool recursive);   /* replaces queue, returns count */
int  cz_player_queue_add(const char *path);
void cz_player_clear(void);
int  cz_player_play_index(int idx);
void cz_player_toggle(void);
void cz_player_stop(void);
void cz_player_next(void);
void cz_player_prev(void);
void cz_player_seek_ms(u32 ms);
void cz_player_set_shuffle(bool on);
void cz_player_set_repeat(bool on);
void cz_player_status(cz_player_status_t *st);
const char *cz_player_queue_item(int idx);
/* Spectrum/level meter for visualisation: 16 bands 0..255 */
void cz_player_levels(u8 bands[16]);

/* Audio decoder interface (owner: lib/codecs) */
typedef struct cz_decoder cz_decoder_t;
typedef struct {
    u32 sample_rate;
    int channels;
    u64 total_frames;      /* 0 unknown */
    char title[96], artist[64], album[64];
} cz_decoder_info_t;
/* Opens by extension/content sniffing: .wav .mp3 .flac (and .ogg if available) */
int  cz_decoder_open(const char *path, cz_decoder_t **out, cz_decoder_info_t *info);
/* Decode up to max_frames interleaved S16 frames. Returns frames, 0 at EOF, <0 error. */
int  cz_decoder_read(cz_decoder_t *d, i16 *out, int max_frames);
int  cz_decoder_seek(cz_decoder_t *d, u64 frame);
void cz_decoder_close(cz_decoder_t *d);
bool cz_decoder_supported(const char *path);

/* ============ power manager (owner: services/power) ======================== */
enum { CZ_PM_ACTIVE = 0, CZ_PM_DIM = 1, CZ_PM_SLEEP = 2 };
int  cz_pm_state(void);
void cz_pm_activity(void);                  /* user activity: wake / reset timers */
void cz_pm_set_timeouts(int dim_s, int sleep_s);
/* Keep the system awake (e.g. while playing music the CPU must run but the
 * display may sleep). Reference counted.
 * WAIT: the user waits for something: a key on the dimmed screen only lights it. */
enum { CZ_PM_HOLD_CPU = 1, CZ_PM_HOLD_DISPLAY = 2, CZ_PM_HOLD_WAIT = 4 };
void cz_pm_hold(int what);
void cz_pm_release(int what);
/* CPU frequency control. */
int  cz_pm_cpu_mhz(void);
void cz_pm_set_cpu_policy(int policy);     /* 0 powersave, 1 ondemand, 2 performance */
void cz_pm_request_boost(int ms);          /* temporarily raise clock (e.g. decoding) */
enum { CZ_PM_POLICY_POWERSAVE = 0, CZ_PM_POLICY_ONDEMAND = 1, CZ_PM_POLICY_PERFORMANCE = 2 };
/* More (info, listeners, shutdown hooks, sleep/wake/power button): cz/power_pm.h */

/* ============ board helpers (owner: drivers/board) ========================= */
/* M5Stack IO expander "m5ioe1" @0x4f: 16 GPIO + PWM channels */
int  cz_ioe_gpio_dir(int pin, bool output);
int  cz_ioe_gpio_write(int pin, bool v);
int  cz_ioe_gpio_read(int pin, bool *v);
int  cz_ioe_pwm_set(int ch, int duty_permille);   /* 0..1000 */
/* Pins = 0-based offsets as in the Linux DT, raw levels (LEDs are active low).
 * PWM ch 3 = backlight (20 kHz).  Extras (pulls, state dump): cz/board_ioe.h;
 * fuel gauge details / RTC status: cz/board_power.h */
