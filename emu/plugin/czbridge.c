#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* libczbridge — CardputerOS plugin for the CardputerZero emulator
 * (https://github.com/CardputerZero/emulator).
 *
 * The emulator dlopen()s this library (argv[1]) and calls
 *   hal_paths_init(resdir)       optional
 *   lv_sdl_keyboard_create()     we return NULL (no LVGL keypad needed)
 *   ui_init()                    builds the UI; called again on "Reset"
 *   lv_sdl_keyboard_handler(ev)  for every SDL key/text event, including the
 *                                keys the emulator injects for skin clicks
 * LVGL and SDL symbols resolve from the emulator executable at load time.
 *
 * ui_init() puts a full-screen 320x170 RGB565 canvas on the LVGL screen, fed
 * from the guest's PV frame buffer, and starts QEMU + all PV services through
 * emu/core (czemu).  See docs/modules/emu.md for the environment variables. */
#define _DARWIN_C_SOURCE 1
#include "lvgl/lvgl.h"
#include <SDL2/SDL.h>

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include "czemu.h"
#include "cz/keys.h"
#include "keymap.h"

#define EXPORT __attribute__((visibility("default")))
#define LCD_W 320
#define LCD_H 170
#define SKIN_W 1280
#define SKIN_H 840

#define RD32(p)    __atomic_load_n((volatile uint32_t *)(p), __ATOMIC_ACQUIRE)

/* ------------------------------------------------------------------------ */
/* state                                                                     */

static czemu_t *g_emu;
static int g_inited;
static lv_obj_t *g_canvas, *g_label;
static lv_timer_t *g_timer;
static uint16_t g_fb[LCD_W * LCD_H];        /* canvas buffer (RGB565) */
static uint32_t g_last_seq = 0xffffffffu, g_last_pw = 0xffffffffu;
static int g_last_bl = -1, g_bl_seen, g_first_frame;
static unsigned g_last_boot;
static unsigned long g_frames_in, g_frames_drawn, g_lv_refr;
static int g_last_status = -1;
static char g_label_text[600];

static char g_root[PATH_MAX], g_plugin_dir[PATH_MAX], g_resdir[PATH_MAX];
static char g_kernel[PATH_MAX], g_sd[PATH_MAX], g_serial_log[PATH_MAX], g_fw_tool[PATH_MAX];
static int g_skin_matrix = 1, g_host_repeat, g_exit_on_poweroff = 1, g_quit_sent;
static int g_audio_on = 1, g_serial_echo = 1;

/* audio */
static SDL_AudioDeviceID g_adev;
static int g_arate, g_ach, g_vol_seen;
static uint64_t g_audio_active_ms;
static volatile int g_audio_primed;

/* keys */
static pthread_mutex_t g_key_lock = PTHREAD_MUTEX_INITIALIZER;
enum { M_SYM, M_AA, M_FN, M_CTRL, M_ALT, M_COUNT };
static int g_skin_mod[M_COUNT];
static const struct { int x, y, w, h, row, col; const char *name; } g_mod_keys[M_COUNT] = {
    {49, 558, 71, 42, CZB_MX_SYM_R, CZB_MX_SYM_C, "sym"},
    {49, 655, 70, 41, CZB_MX_AA_R, CZB_MX_AA_C, "aa"},
    {49, 752, 70, 41, CZB_MX_FN_R, CZB_MX_FN_C, "fn"},
    {160, 752, 71, 41, CZB_MX_CTRL_R, CZB_MX_CTRL_C, "ctrl"},
    {272, 752, 71, 41, CZB_MX_ALT_R, CZB_MX_ALT_C, "alt"},
};
static struct {
    int active;
    uint16_t code;
    uint8_t mods;
    uint32_t fallback;
    uint64_t t;
} g_pend;
static unsigned long g_keys_sent;

/* serial capture for scripted tests */
static pthread_mutex_t g_ser_lock = PTHREAD_MUTEX_INITIALIZER;
static char *g_ser;
static size_t g_ser_len, g_ser_cap;

/* ------------------------------------------------------------------------ */
static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void blog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void blog(const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fprintf(stderr, "[czbridge] %s\n", line);
    fflush(stderr);
}

static void core_log(void *opaque, const char *line)
{
    (void)opaque;
    fprintf(stderr, "[czemu] %s\n", line);
    fflush(stderr);
}

static void serial_out(void *opaque, const char *data, size_t len)
{
    (void)opaque;
    if (g_serial_echo) {
        fwrite(data, 1, len, stdout);
        fflush(stdout);
    }
    pthread_mutex_lock(&g_ser_lock);
    if (g_ser_len + len + 1 > g_ser_cap && g_ser_cap < (8u << 20)) {
        size_t nc = g_ser_cap ? g_ser_cap * 2 : 65536;
        while (nc < g_ser_len + len + 1)
            nc *= 2;
        char *n = realloc(g_ser, nc);
        if (n) {
            g_ser = n;
            g_ser_cap = nc;
        }
    }
    if (g_ser && g_ser_len + len + 1 <= g_ser_cap) {
        for (size_t i = 0; i < len; i++)
            if (data[i] != '\r' && data[i] != 0)
                g_ser[g_ser_len++] = data[i];
        g_ser[g_ser_len] = 0;
    }
    pthread_mutex_unlock(&g_ser_lock);
}

static int file_exists(const char *p)
{
    struct stat st;
    return p && *p && stat(p, &st) == 0;
}

/* relative env paths are relative to the shell's cwd ($PWD): the emulator
 * chdir()s to its resource directory before loading us */
static void abs_path(char *out, size_t cap, const char *p)
{
    if (p[0] == '/') {
        snprintf(out, cap, "%s", p);
        return;
    }
    const char *pwd = getenv("PWD");
    snprintf(out, cap, "%s/%s", pwd && *pwd ? pwd : g_root, p);
}

static void dir_of(char *path)
{
    char *s = strrchr(path, '/');
    if (s)
        *s = 0;
}

static void resolve_config(void)
{
    Dl_info info;
    if (dladdr((void *)resolve_config, &info) && info.dli_fname) {
        char real[PATH_MAX];
        if (!realpath(info.dli_fname, real))
            snprintf(real, sizeof(real), "%s", info.dli_fname);
        dir_of(real);
        snprintf(g_plugin_dir, sizeof(g_plugin_dir), "%s", real);
    }
    const char *root = getenv("CZ_ROOT");
    if (root && *root) {
        abs_path(g_root, sizeof(g_root), root);
    } else {
        /* <root>/emu/build/libczbridge.dylib (or <root>/emu/build/<cfg>/...) */
        char p[PATH_MAX], chk[PATH_MAX + 32];
        snprintf(p, sizeof(p), "%s", g_plugin_dir);
        g_root[0] = 0;
        for (int i = 0; i < 4 && strchr(p, '/'); i++) {
            dir_of(p);
            snprintf(chk, sizeof(chk), "%s/include/cz/pv.h", p);
            if (file_exists(chk)) {
                snprintf(g_root, sizeof(g_root), "%s", p);
                break;
            }
        }
        if (!g_root[0]) {
            const char *pwd = getenv("PWD");
            snprintf(g_root, sizeof(g_root), "%s", pwd ? pwd : ".");
        }
    }
    const char *k = getenv("CZ_KERNEL"), *sd = getenv("CZ_SD");
    if (k && *k)
        abs_path(g_kernel, sizeof(g_kernel), k);
    else {
        snprintf(g_kernel, sizeof(g_kernel), "%s/build/default/kernel8.img", g_root);
        if (!file_exists(g_kernel)) {   /* bundle: kernel next to the plugin */
            char alt[PATH_MAX + 16];
            snprintf(alt, sizeof(alt), "%s/kernel8.img", g_plugin_dir);
            if (file_exists(alt))
                snprintf(g_kernel, sizeof(g_kernel), "%s", alt);
        }
    }
    if (sd) {
        if (*sd && strcmp(sd, "none"))
            abs_path(g_sd, sizeof(g_sd), sd);
    } else {
        snprintf(g_sd, sizeof(g_sd), "%s/build/default/sd.img", g_root);
        if (!file_exists(g_sd)) {
            snprintf(g_sd, sizeof(g_sd), "%s/sd.img", g_plugin_dir);
            if (!file_exists(g_sd))
                g_sd[0] = 0;
        }
    }
    const char *sl = getenv("CZ_SERIAL_LOG");
    if (sl && *sl)
        abs_path(g_serial_log, sizeof(g_serial_log), sl);
    const char *v;
    if ((v = getenv("CZ_SKIN_KEYS")) && !strcmp(v, "key"))
        g_skin_matrix = 0;
    if ((v = getenv("CZ_HOST_REPEAT")) && *v == '1')
        g_host_repeat = 1;
    if ((v = getenv("CZ_POWEROFF")) && !strcmp(v, "stay"))
        g_exit_on_poweroff = 0;
    if ((v = getenv("CZ_AUDIO")) && *v == '0')
        g_audio_on = 0;
    if ((v = getenv("CZ_SERIAL_ECHO")) && *v == '0')
        g_serial_echo = 0;
    snprintf(g_fw_tool, sizeof(g_fw_tool), "%s/tools/emu/czfw.py", g_root);
}

/* ------------------------------------------------------------------------ */
/* display                                                                   */

static void set_label(const char *text)
{
    if (!g_label)
        return;
    if (!text) {
        lv_obj_add_flag(g_label, LV_OBJ_FLAG_HIDDEN);
        g_label_text[0] = 0;
        return;
    }
    if (strcmp(text, g_label_text)) {
        snprintf(g_label_text, sizeof(g_label_text), "%s", text);
        lv_label_set_text(g_label, g_label_text);
    }
    lv_obj_remove_flag(g_label, LV_OBJ_FLAG_HIDDEN);
}

static void copy_frame(volatile uint8_t *pv, int bl, int on)
{
    if (!on || bl <= 0) {
        memset(g_fb, 0, sizeof(g_fb));
        return;
    }
    const uint16_t *src = (const uint16_t *)(pv + CZPV_OFF_FB);
    if (bl >= 100) {
        memcpy(g_fb, src, sizeof(g_fb));
        return;
    }
    uint16_t lr[32], lg[64], lb[32];
    for (int i = 0; i < 32; i++) {
        lr[i] = (uint16_t)(((i * bl + 50) / 100) << 11);
        lb[i] = (uint16_t)((i * bl + 50) / 100);
    }
    for (int i = 0; i < 64; i++)
        lg[i] = (uint16_t)(((i * bl + 50) / 100) << 5);
    for (int i = 0; i < LCD_W * LCD_H; i++) {
        uint16_t c = src[i];
        g_fb[i] = lr[c >> 11] | lg[(c >> 5) & 63] | lb[c & 31];
    }
}

static void resend_skin_mods(void);

static void refresh_display(void)
{
    volatile uint8_t *pv = czemu_pv(g_emu);
    if (!pv)
        return;
    volatile struct czpv_display *d = (volatile struct czpv_display *)(pv + CZPV_OFF_DISPLAY);
    volatile struct czpv_header *h = (volatile struct czpv_header *)(pv + CZPV_OFF_HEADER);
    unsigned boot = czemu_boot_count(g_emu);
    int force = 0;
    if (boot != g_last_boot) {
        g_last_boot = boot;
        g_bl_seen = 0;
        g_vol_seen = 0;
        g_first_frame = 0;
        force = 1;
        set_label("Booting CardputerOS...");
        resend_skin_mods();
    }
    int status = czemu_status(g_emu);
    uint32_t seq = RD32(&d->frame_seq), pw = RD32(&d->power);
    int bl = (int)RD32(&d->backlight);
    if (bl)
        g_bl_seen = 1;
    if (!g_bl_seen)
        bl = 100;            /* guest never set a backlight level: full */
    if (bl > 100)
        bl = 100;
    if (status != CZEMU_RUNNING)
        pw = 0;
    if (RD32(&h->guest_magic) != CZPV_GUEST_MAGIC && !seq)
        pw = 0;
    if (seq == g_last_seq && bl == g_last_bl && pw == g_last_pw && !force)
        return;
    if (seq != g_last_seq)
        g_frames_in++;
    g_last_seq = seq;
    g_last_bl = bl;
    g_last_pw = pw;
    copy_frame(pv, bl, (int)pw);
    if (seq && !g_first_frame && status == CZEMU_RUNNING) {
        g_first_frame = 1;
        set_label(NULL);
        blog("first frame from guest (frame_seq %u) -> rendering", seq);
    }
    lv_obj_invalidate(g_canvas);
    g_frames_drawn++;
}

static void refr_ready_cb(lv_event_t *e)
{
    (void)e;
    g_lv_refr++;
}

/* ------------------------------------------------------------------------ */
/* audio                                                                     */

static void audio_cb(void *ud, Uint8 *stream, int len)
{
    (void)ud;
    size_t n = g_emu ? czemu_audio_read(g_emu, stream, (size_t)len) : 0;
    if (n) {
        volatile struct czpv_audio *a = (volatile struct czpv_audio *)(czemu_pv(g_emu) + CZPV_OFF_AUDIO);
        int vol = (int)RD32(&a->volume);
        if (vol)
            g_vol_seen = 1;
        if (!g_vol_seen)
            vol = 100;
        if (vol < 100) {
            int16_t *s = (int16_t *)stream;
            for (size_t i = 0; i < n / 2; i++)
                s[i] = (int16_t)(s[i] * vol / 100);
        }
        g_audio_primed = 1;
    }
    if (n < (size_t)len) {
        memset(stream + n, 0, (size_t)len - n);
        if (g_audio_primed && g_emu) {
            volatile struct czpv_audio *a = (volatile struct czpv_audio *)(czemu_pv(g_emu) + CZPV_OFF_AUDIO);
            if (RD32(&a->enabled))
                czemu_audio_underrun(g_emu);
            else
                g_audio_primed = 0;
        }
    }
}

/* Bluetooth: audio the guest streams over A2DP to the simulated "CZ Headphones"
 * (decoded by emu/sim/bt) is played on a second host audio device. */
static SDL_AudioDeviceID g_btdev;
static int g_btrate;
static uint64_t g_bt_active_ms;

static void bt_audio_cb(void *ud, Uint8 *stream, int len)
{
    (void)ud;
    size_t want = (size_t)len / 4;
    size_t n = g_emu ? czemu_bt_audio_read(g_emu, (int16_t *)stream, want) : 0;
    if (n < want)
        memset(stream + n * 4, 0, (want - n) * 4);
}

static void audio_close(void)
{
    if (g_adev) {
        SDL_CloseAudioDevice(g_adev);
        g_adev = 0;
    }
    if (g_btdev) {
        SDL_CloseAudioDevice(g_btdev);
        g_btdev = 0;
    }
}

static void manage_bt_audio(uint64_t now)
{
    int rate = 0;
    size_t avail = czemu_bt_audio_avail(g_emu, &rate);
    if (avail && rate) {
        g_bt_active_ms = now;
        if (!g_btdev || rate != g_btrate) {
            if (g_btdev)
                SDL_CloseAudioDevice(g_btdev);
            SDL_AudioSpec want, have;
            memset(&want, 0, sizeof(want));
            want.freq = rate;
            want.format = AUDIO_S16LSB;
            want.channels = 2;
            want.samples = 1024;
            want.callback = bt_audio_cb;
            g_btdev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
            g_btrate = rate;
            if (g_btdev) {
                SDL_PauseAudioDevice(g_btdev, 0);
                blog("audio: Bluetooth headphones stream %d Hz", rate);
            }
        }
    } else if (g_btdev && now - g_bt_active_ms > 3000) {
        SDL_CloseAudioDevice(g_btdev);
        g_btdev = 0;
    }
}

static void manage_audio(void)
{
    if (!g_audio_on)
        return;
    czemu_audio_info_t ai;
    czemu_audio_info(g_emu, &ai);
    uint64_t now = now_ms();
    manage_bt_audio(now);
    if (ai.enabled || ai.avail) {
        g_audio_active_ms = now;
        if (!g_adev || ai.rate != g_arate || ai.channels != g_ach) {
            audio_close();
            SDL_AudioSpec want, have;
            memset(&want, 0, sizeof(want));
            want.freq = ai.rate;
            want.format = AUDIO_S16LSB;
            want.channels = (Uint8)ai.channels;
            want.samples = 1024;
            want.callback = audio_cb;
            g_adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
            if (!g_adev) {
                blog("audio: cannot open device (%s); audio disabled", SDL_GetError());
                g_audio_on = 0;
                return;
            }
            g_arate = ai.rate;
            g_ach = ai.channels;
            g_audio_primed = 0;
            SDL_PauseAudioDevice(g_adev, 0);
            blog("audio: playing %d Hz, %d ch", ai.rate, ai.channels);
        }
    } else if (g_adev && now - g_audio_active_ms > 3000) {
        SDL_CloseAudioDevice(g_adev);   /* stream closed: release the host audio device */
        g_adev = 0;
        blog("audio: idle, device closed");
    }
}

/* ------------------------------------------------------------------------ */
/* keyboard                                                                  */

static void send_key(uint16_t code, int pressed, uint8_t mods, uint32_t ch)
{
    if (!g_emu)
        return;
    czemu_key(g_emu, code, pressed, mods, ch);
    g_keys_sent++;
    if (getenv("CZ_KEY_TRACE"))
        blog("key %s code %u mods 0x%x ch %u", pressed ? "down" : "up", code, mods, ch);
}

static void flush_pending(void)
{
    if (g_pend.active) {
        g_pend.active = 0;
        send_key(g_pend.code, 1, g_pend.mods, g_pend.fallback);
    }
}

static uint8_t sdl_mods(Uint16 m)
{
    uint8_t r = 0;
    if (m & KMOD_SHIFT)
        r |= CZ_MOD_SHIFT;
    if (m & KMOD_CTRL)
        r |= CZ_MOD_CTRL;
    if (m & KMOD_ALT)
        r |= CZ_MOD_ALT;
    if (m & KMOD_CAPS)
        r |= CZ_MOD_CAPS;
    return r;
}

static void power_pressed(const char *src)
{
    if (!g_emu)
        return;
    int st = czemu_status(g_emu);
    if (st == CZEMU_POWEROFF || st == CZEMU_FAILED || st == CZEMU_STOPPED) {
        blog("power (%s): booting guest", src);
        czemu_restart(g_emu);
    } else {
        blog("power button (%s)", src);
        czemu_power_button(g_emu);
    }
}

static void physical_key(SDL_Keycode sym, Uint16 kmod, int down)
{
    uint8_t mods = sdl_mods(kmod);
    if (kmod & KMOD_GUI) {           /* host shortcuts, never sent to the guest */
        if (down && (sym == SDLK_p))
            power_pressed("Cmd+P");
        else if (down && sym == SDLK_r) {
            blog("reset (Cmd+R)");
            czemu_restart(g_emu);
        }
        return;
    }
    if (sym == SDLK_POWER) {         /* power button: counter only, no key event */
        if (down)
            power_pressed("power key");
        return;
    }
    int code = czb_sdl_to_cz(sym);
    if (!code)
        return;
    if (g_pend.active && (g_pend.code != code || down))
        flush_pending();
    if (!down) {
        if (g_pend.active)
            flush_pending();
        send_key((uint16_t)code, 0, mods, 0);
        return;
    }
    int shift = (mods & CZ_MOD_SHIFT) != 0;
    if (czb_is_letter(code) && (mods & CZ_MOD_CAPS))
        shift = !shift;
    uint32_t us = czb_us_char(code, shift);
    if (czb_is_modifier(code)) {
        send_key((uint16_t)code, 1, mods, 0);
    } else if (mods & (CZ_MOD_CTRL | CZ_MOD_ALT)) {
        send_key((uint16_t)code, 1, mods, us);   /* no TEXTINPUT follows */
    } else if (us >= 0x20) {
        /* printable: wait for SDL_TEXTINPUT (host layout, dead keys) */
        g_pend.active = 1;
        g_pend.code = (uint16_t)code;
        g_pend.mods = mods;
        g_pend.fallback = us;
        g_pend.t = now_ms();
    } else {
        send_key((uint16_t)code, 1, mods, us);
    }
}

static void text_input(const char *text)
{
    uint32_t cp;
    int n;
    while ((n = czb_utf8_decode(text, &cp)) > 0) {
        text += n;
        if (g_pend.active) {
            g_pend.active = 0;
            send_key(g_pend.code, 1, g_pend.mods, cp);
        } else {                     /* IME / composed text without a key */
            send_key(0, 1, 0, cp);
            send_key(0, 0, 0, 0);
        }
    }
}

/* keys the emulator injects for clicks on the skin */
static void skin_key(SDL_Keycode sym, int down)
{
    if (sym == SDLK_HOME || sym == SDLK_F3) {      /* HOME / TALK side buttons */
        czemu_button(g_emu, sym == SDLK_HOME ? CZ_KEY_HOME : CZ_KEY_F3, down);
        g_keys_sent++;
        return;
    }
    if (g_skin_matrix) {
        int r, c;
        if (czb_skin_matrix(sym, &r, &c)) {
            czemu_matrix(g_emu, r, c, down);
            g_keys_sent++;
            if (getenv("CZ_KEY_TRACE"))
                blog("skin matrix (%d,%d) %s", r, c, down ? "down" : "up");
        }
        return;
    }
    int code = czb_sdl_to_cz(sym);
    if (!code)
        return;
    pthread_mutex_lock(&g_key_lock);
    uint8_t mods = (uint8_t)((g_skin_mod[M_AA] ? CZ_MOD_SHIFT : 0) | (g_skin_mod[M_CTRL] ? CZ_MOD_CTRL : 0) |
                             (g_skin_mod[M_ALT] ? CZ_MOD_ALT : 0) | (g_skin_mod[M_FN] ? CZ_MOD_FN : 0) |
                             (g_skin_mod[M_SYM] ? CZ_MOD_SYM : 0));
    pthread_mutex_unlock(&g_key_lock);
    uint32_t ch = 0;
    if (mods & CZ_MOD_FN)
        code = czb_fn_layer(code);
    else if (!(mods & CZ_MOD_SYM))
        ch = czb_us_char(code, (mods & CZ_MOD_SHIFT) && !(mods & CZ_MOD_CTRL));
    send_key((uint16_t)code, down, mods, down ? ch : 0);
}

EXPORT lv_indev_t *lv_sdl_keyboard_create(void)
{
    return NULL;   /* the guest has its own input stack; LVGL needs none */
}

EXPORT void lv_sdl_keyboard_handler(SDL_Event *ev)
{
    if (!g_emu || !ev)
        return;
    if (ev->type == SDL_TEXTINPUT) {
        if (ev->text.timestamp != 0)  /* 0 = emulator-injected (skin click) */
            text_input(ev->text.text);
        return;
    }
    if (ev->type != SDL_KEYDOWN && ev->type != SDL_KEYUP)
        return;
    int down = ev->type == SDL_KEYDOWN;
    if (ev->key.timestamp == 0) {
        skin_key(ev->key.keysym.sym, down);
        return;
    }
    if (down && ev->key.repeat && !g_host_repeat)
        return;             /* the guest does its own key repeat */
    physical_key(ev->key.keysym.sym, ev->key.keysym.mod, down);
}

/* Mirror the emulator's sticky skin modifiers (it toggles them locally and
 * never forwards them) and catch POWER clicks. */
static int hit(int sx, int sy, int x, int y, int w, int h) { return sx >= x && sx < x + w && sy >= y && sy < y + h; }

static int event_watch(void *ud, SDL_Event *ev)
{
    (void)ud;
    if (ev->type != SDL_MOUSEBUTTONDOWN || !g_emu)
        return 1;
    SDL_Window *win = SDL_GetWindowFromID(ev->button.windowID);
    int ww = 0, wh = 0;
    if (win)
        SDL_GetWindowSize(win, &ww, &wh);
    if (ww <= 0 || wh <= 0)
        return 1;
    int sx = ev->button.x * SKIN_W / ww, sy = ev->button.y * SKIN_H / wh;
    if (hit(sx, sy, 1080, 40, 100, 60)) {
        power_pressed("skin");
        return 1;
    }
    for (int i = 0; i < M_COUNT; i++) {
        if (hit(sx, sy, g_mod_keys[i].x, g_mod_keys[i].y, g_mod_keys[i].w, g_mod_keys[i].h)) {
            pthread_mutex_lock(&g_key_lock);
            g_skin_mod[i] = !g_skin_mod[i];
            int on = g_skin_mod[i];
            pthread_mutex_unlock(&g_key_lock);
            if (g_skin_matrix)   /* toggled on = key held, like on the device */
                czemu_matrix(g_emu, g_mod_keys[i].row, g_mod_keys[i].col, on);
            if (getenv("CZ_KEY_TRACE"))
                blog("skin modifier %s %s", g_mod_keys[i].name, on ? "on" : "off");
            break;
        }
    }
    return 1;
}

static void resend_skin_mods(void)
{
    if (!g_skin_matrix || !g_emu)
        return;
    pthread_mutex_lock(&g_key_lock);
    for (int i = 0; i < M_COUNT; i++)
        if (g_skin_mod[i])
            czemu_matrix(g_emu, g_mod_keys[i].row, g_mod_keys[i].col, 1);
    pthread_mutex_unlock(&g_key_lock);
}

/* ------------------------------------------------------------------------ */
/* periodic work (LVGL timer, main thread)                                   */

static void timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!g_emu)
        return;
    if (g_pend.active && now_ms() - g_pend.t > 40)
        flush_pending();
    refresh_display();
    manage_audio();
    int st = czemu_status(g_emu);
    if (st != g_last_status) {
        g_last_status = st;
        if (st == CZEMU_FAILED) {
            char msg[600];
            snprintf(msg, sizeof(msg), "CardputerOS failed to start:\n%s", czemu_error(g_emu));
            set_label(msg);
        } else if (st == CZEMU_POWEROFF || st == CZEMU_STOPPED) {
            if (g_exit_on_poweroff && st == CZEMU_POWEROFF && !g_quit_sent) {
                blog("guest powered off -> closing the emulator (CZ_POWEROFF=stay keeps it open)");
                SDL_Event q;
                memset(&q, 0, sizeof(q));
                q.type = SDL_QUIT;
                SDL_PushEvent(&q);
                g_quit_sent = 1;
            }
            set_label("Powered off.\nClick POWER (or Cmd+P) to boot.");
        }
    }
}

/* ------------------------------------------------------------------------ */
/* scripted control (tests): CZ_SCRIPT="sleep 3; type ls\n; skinkey a; ..." */

static const struct { const char *name; int x, y, w, h; } g_skin_keys[] = {
    {"1", 49, 461, 70, 41}, {"2", 160, 461, 71, 42}, {"3", 272, 461, 71, 41}, {"4", 384, 461, 71, 41},
    {"5", 495, 461, 71, 41}, {"6", 608, 461, 69, 41}, {"7", 718, 461, 71, 42}, {"8", 830, 461, 71, 42},
    {"9", 942, 461, 70, 42}, {"0", 1054, 461, 71, 41}, {"del", 1166, 461, 70, 42},
    {"sym", 49, 558, 71, 42}, {"q", 160, 558, 71, 42}, {"w", 272, 558, 71, 42}, {"e", 384, 558, 70, 42},
    {"r", 495, 558, 71, 42}, {"t", 608, 558, 69, 42}, {"y", 718, 558, 71, 42}, {"u", 830, 558, 71, 42},
    {"i", 942, 558, 70, 42}, {"o", 1054, 558, 71, 42}, {"p", 1166, 558, 70, 42},
    {"aa", 49, 655, 70, 41}, {"a", 160, 655, 71, 41}, {"s", 272, 655, 71, 41}, {"d", 384, 655, 70, 41},
    {"f", 495, 655, 71, 41}, {"g", 608, 655, 69, 41}, {"h", 718, 655, 71, 41}, {"j", 830, 655, 71, 41},
    {"k", 942, 655, 70, 41}, {"l", 1054, 655, 71, 42}, {"enter", 1166, 655, 70, 41},
    {"fn", 49, 752, 70, 41}, {"ctrl", 160, 752, 71, 41}, {"alt", 272, 752, 71, 41},
    {"z", 384, 752, 70, 41}, {"x", 495, 752, 71, 41}, {"c", 608, 752, 69, 41}, {"v", 718, 752, 71, 41},
    {"b", 830, 752, 71, 41}, {"n", 942, 752, 70, 41}, {"m", 1054, 752, 71, 41}, {"space", 1166, 752, 70, 41},
    {"esc", 49, 365, 75, 45}, {"home", 158, 365, 75, 45}, {"talk", 1058, 365, 75, 45},
    {"next", 1166, 365, 75, 45}, {"power", 1080, 40, 100, 60},
};

static SDL_Window *find_window(void)
{
    for (Uint32 id = 1; id < 32; id++) {
        SDL_Window *w = SDL_GetWindowFromID(id);
        if (w)
            return w;
    }
    return NULL;
}

static void push_click(int sx, int sy)
{
    SDL_Window *w = find_window();
    if (!w) {
        blog("script: no window for click");
        return;
    }
    int ww, wh;
    SDL_GetWindowSize(w, &ww, &wh);
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEBUTTONDOWN;
    ev.button.windowID = SDL_GetWindowID(w);
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.state = SDL_PRESSED;
    ev.button.clicks = 1;
    ev.button.x = sx * ww / SKIN_W;
    ev.button.y = sy * wh / SKIN_H;
    SDL_PushEvent(&ev);
    usleep(80000);
    ev.type = SDL_MOUSEBUTTONUP;
    ev.button.state = SDL_RELEASED;
    SDL_PushEvent(&ev);
    usleep(60000);
}

static void push_key(SDL_Keycode sym, Uint16 mod, const char *text)
{
    SDL_Window *w = find_window();
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_KEYDOWN;
    ev.key.timestamp = SDL_GetTicks() | 1;
    ev.key.windowID = w ? SDL_GetWindowID(w) : 0;
    ev.key.state = SDL_PRESSED;
    ev.key.keysym.sym = sym;
    ev.key.keysym.scancode = SDL_GetScancodeFromKey(sym);
    ev.key.keysym.mod = mod;
    SDL_PushEvent(&ev);
    /* No synthetic SDL_TEXTINPUT for `text`: pushing one crashes inside
     * sdl2-compat (SDL3 SDL_PushEvent, NULL dereference).  The printable key
     * is pending and, as no TEXTINPUT follows, is sent with its US character
     * at the key-up below (physical_key / flush_pending): same result. */
    (void)text;
    usleep(30000);
    ev.type = SDL_KEYUP;
    ev.key.state = SDL_RELEASED;
    ev.key.timestamp = SDL_GetTicks() | 1;
    SDL_PushEvent(&ev);
    usleep(30000);
}

static int write_png(const char *path, const uint16_t *fb, int w, int h)
{
    size_t rowlen = (size_t)w * 3 + 1, rawlen = rowlen * (size_t)h;
    unsigned char *raw = malloc(rawlen);
    for (int y = 0; y < h; y++) {
        unsigned char *r = raw + (size_t)y * rowlen;
        r[0] = 0;
        for (int x = 0; x < w; x++) {
            uint16_t c = fb[y * w + x];
            int R = (c >> 11) & 31, G = (c >> 5) & 63, B = c & 31;
            r[1 + x * 3] = (unsigned char)(R << 3 | R >> 2);
            r[2 + x * 3] = (unsigned char)(G << 2 | G >> 4);
            r[3 + x * 3] = (unsigned char)(B << 3 | B >> 2);
        }
    }
    uLongf zl = compressBound((uLong)rawlen);
    unsigned char *z = malloc(zl);
    compress2(z, &zl, raw, (uLong)rawlen, 6);
    FILE *f = fopen(path, "wb");
    if (!f) {
        free(raw);
        free(z);
        return -1;
    }
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    fwrite(sig, 1, 8, f);
    unsigned char ihdr[13] = {(unsigned char)(w >> 24), (unsigned char)(w >> 16), (unsigned char)(w >> 8),
                              (unsigned char)w, (unsigned char)(h >> 24), (unsigned char)(h >> 16),
                              (unsigned char)(h >> 8), (unsigned char)h, 8, 2, 0, 0, 0};
    const struct { const char *t; const unsigned char *d; uLong n; } ch[3] = {
        {"IHDR", ihdr, 13}, {"IDAT", z, (uLong)zl}, {"IEND", NULL, 0}};
    for (int i = 0; i < 3; i++) {
        unsigned char b[4] = {(unsigned char)(ch[i].n >> 24), (unsigned char)(ch[i].n >> 16),
                              (unsigned char)(ch[i].n >> 8), (unsigned char)ch[i].n};
        fwrite(b, 1, 4, f);
        fwrite(ch[i].t, 1, 4, f);
        if (ch[i].n)
            fwrite(ch[i].d, 1, ch[i].n, f);
        uLong crc = crc32(0, (const Bytef *)ch[i].t, 4);
        if (ch[i].n)
            crc = crc32(crc, ch[i].d, (uInt)ch[i].n);
        unsigned char c[4] = {(unsigned char)(crc >> 24), (unsigned char)(crc >> 16), (unsigned char)(crc >> 8),
                              (unsigned char)crc};
        fwrite(c, 1, 4, f);
    }
    fclose(f);
    free(raw);
    free(z);
    return 0;
}

static int serial_matches(const char *re, double timeout_s)
{
    regex_t rx;
    if (regcomp(&rx, re, REG_EXTENDED | REG_NOSUB) != 0) {
        blog("script: bad regex %s", re);
        return 0;
    }
    uint64_t t0 = now_ms();
    int ok = 0;
    while (!ok && now_ms() - t0 < (uint64_t)(timeout_s * 1000)) {
        pthread_mutex_lock(&g_ser_lock);
        ok = g_ser && regexec(&rx, g_ser, 0, NULL, 0) == 0;
        pthread_mutex_unlock(&g_ser_lock);
        if (!ok)
            usleep(50000);
    }
    regfree(&rx);
    return ok;
}

static void decode_escapes(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            *o++ = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p == 'b' ? '\b' : *p == 'e' ? 27 : *p;
        } else {
            *o++ = *p;
        }
    }
    *o = 0;
}

static void type_char(char c)
{
    char t[2] = {c, 0};
    if (c == '\n')
        push_key(SDLK_RETURN, 0, NULL);
    else if (c == '\t')
        push_key(SDLK_TAB, 0, NULL);
    else if (c == '\b')
        push_key(SDLK_BACKSPACE, 0, NULL);
    else if (c == 27)
        push_key(SDLK_ESCAPE, 0, NULL);
    else if (c >= 'A' && c <= 'Z')
        push_key(c + 32, KMOD_LSHIFT, t);
    else
        push_key((SDL_Keycode)c, 0, t);
}

static void *script_thread(void *arg)
{
    char *script = arg;
    double timeout = getenv("CZ_SCRIPT_TIMEOUT") ? atof(getenv("CZ_SCRIPT_TIMEOUT")) : 30.0;
    int fail = 0;
    char *save = NULL;
    for (char *line = strtok_r(script, ";\n", &save); line; line = strtok_r(NULL, ";\n", &save)) {
        while (*line == ' ')
            line++;
        if (!*line || *line == '#')
            continue;
        char *arg1 = strchr(line, ' ');
        if (arg1)
            *arg1++ = 0;
        else
            arg1 = line + strlen(line);
        blog("script: %s %s", line, arg1);
        if (!strcmp(line, "sleep")) {
            usleep((useconds_t)(atof(arg1) * 1e6));
        } else if (!strcmp(line, "wait")) {
            if (!serial_matches(arg1, timeout)) {
                blog("script: TIMEOUT waiting for /%s/", arg1);
                fail = 1;
            }
        } else if (!strcmp(line, "type")) {
            decode_escapes(arg1);
            for (char *p = arg1; *p; p++)
                type_char(*p);
        } else if (!strcmp(line, "key")) {
            Uint16 mod = 0;
            char *plus;
            while ((plus = strrchr(arg1, '+')) && plus != arg1) {
                *plus = 0;
                const char *m = plus + 1;
                mod |= !strcmp(m, "shift") ? KMOD_LSHIFT : !strcmp(m, "ctrl") ? KMOD_LCTRL :
                       !strcmp(m, "alt") ? KMOD_LALT : !strcmp(m, "cmd") ? KMOD_LGUI : 0;
            }
            SDL_Keycode k = SDL_GetKeyFromName(arg1);
            if (k == SDLK_UNKNOWN)
                blog("script: unknown key %s", arg1);
            else
                push_key(k, mod, (strlen(arg1) == 1 && !(mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI))) ? arg1 : NULL);
        } else if (!strcmp(line, "click")) {
            int x = 0, y = 0;
            sscanf(arg1, "%d %d", &x, &y);
            push_click(x, y);
        } else if (!strcmp(line, "skinkey")) {
            int found = 0;
            for (unsigned i = 0; i < sizeof(g_skin_keys) / sizeof(g_skin_keys[0]); i++)
                if (!strcmp(g_skin_keys[i].name, arg1)) {
                    push_click(g_skin_keys[i].x + g_skin_keys[i].w / 2, g_skin_keys[i].y + g_skin_keys[i].h / 2);
                    found = 1;
                }
            if (!found)
                blog("script: unknown skin key %s", arg1);
        } else if (!strcmp(line, "lcdshot")) {
            char p[PATH_MAX];
            abs_path(p, sizeof(p), arg1);
            uint16_t *copy = malloc(sizeof(g_fb));
            memcpy(copy, g_fb, sizeof(g_fb));
            blog("script: lcd screenshot -> %s (%s)", p, write_png(p, copy, LCD_W, LCD_H) ? "failed" : "ok");
            free(copy);
        } else if (!strcmp(line, "serial")) {
            decode_escapes(arg1);
            for (char *p = arg1; *p; p++)
                if (*p == '\n')
                    *p = '\r';
            czemu_serial_write(g_emu, arg1, strlen(arg1));
        } else if (!strcmp(line, "ap_down") || !strcmp(line, "ap_up")) {
            if (czemu_wifi_ap(g_emu, arg1, line[3] == 'u') != 0) {
                blog("script: unknown access point '%s'", arg1);
                fail = 1;
            }
        } else if (!strcmp(line, "power")) {
            power_pressed("script");
        } else if (!strcmp(line, "reset")) {
            czemu_restart(g_emu);
        } else if (!strcmp(line, "battery")) {
            czemu_set_battery(g_emu, atoi(arg1), strstr(arg1, "c") != NULL);
        } else if (!strcmp(line, "stats")) {
            volatile struct czpv_input *in = (volatile struct czpv_input *)(czemu_pv(g_emu) + CZPV_OFF_INPUT);
            volatile struct czpv_display *d = (volatile struct czpv_display *)(czemu_pv(g_emu) + CZPV_OFF_DISPLAY);
            blog("stats: guest frame_seq %u, frames received %lu, canvas updates %lu, lvgl refreshes %lu, "
                 "keys sent %lu, input ring head %u tail %u, qemu pid %d",
                 RD32(&d->frame_seq), g_frames_in, g_frames_drawn, g_lv_refr, g_keys_sent, RD32(&in->head),
                 RD32(&in->tail), czemu_qemu_pid(g_emu));
            volatile struct czpv_audio *au = (volatile struct czpv_audio *)(czemu_pv(g_emu) + CZPV_OFF_AUDIO);
            blog("stats: audio enabled %u rate %u ch %u volume %u, %u bytes played, %u underruns, boot #%u",
                 RD32(&au->enabled), RD32(&au->sample_rate), RD32(&au->channels), RD32(&au->volume),
                 RD32(&au->read_pos), RD32(&au->underruns), czemu_boot_count(g_emu));
        } else if (!strcmp(line, "quit")) {
            SDL_Event q;
            memset(&q, 0, sizeof(q));
            q.type = SDL_QUIT;
            SDL_PushEvent(&q);
            break;
        } else {
            blog("script: unknown command %s", line);
        }
    }
    blog("script: done (%s)", fail ? "FAIL" : "ok");
    free(script);
    return NULL;
}

static void *stdin_thread(void *arg)
{
    (void)arg;
    char buf[256];
    for (;;) {
        ssize_t n = read(0, buf, sizeof(buf));
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; i++)
            if (buf[i] == '\n')
                buf[i] = '\r';
        if (g_emu)
            czemu_serial_write(g_emu, buf, (size_t)n);
    }
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* entry points                                                              */

static void cleanup(void)
{
    if (!g_inited)
        return;
    g_inited = 0;
    SDL_DelEventWatch(event_watch, NULL);
    audio_close();
    if (g_timer) {
        lv_timer_delete(g_timer);
        g_timer = NULL;
    }
    if (g_emu) {
        volatile struct czpv_display *d = (volatile struct czpv_display *)(czemu_pv(g_emu) + CZPV_OFF_DISPLAY);
        blog("shutting down (guest frames %u, canvas updates %lu, keys sent %lu)", d ? RD32(&d->frame_seq) : 0,
             g_frames_drawn, g_keys_sent);
        czemu_t *e = g_emu;
        g_emu = NULL;
        czemu_free(e);
    }
}

__attribute__((destructor)) static void on_unload(void) { cleanup(); }

EXPORT void hal_paths_init(const char *base)
{
    if (base)
        snprintf(g_resdir, sizeof(g_resdir), "%s", base);
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);

    memset(g_fb, 0, sizeof(g_fb));
    g_canvas = lv_canvas_create(scr);
    lv_canvas_set_buffer(g_canvas, g_fb, LCD_W, LCD_H, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(g_canvas, 0, 0);
    lv_obj_remove_flag(g_canvas, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    g_label = lv_label_create(scr);
    lv_obj_set_width(g_label, LCD_W - 20);
    lv_label_set_long_mode(g_label, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_color(g_label, lv_color_hex(0xC0C0C0), 0);
    lv_obj_set_style_text_align(g_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(g_label, LV_ALIGN_CENTER, 0, 0);
    set_label("Starting CardputerOS...");

    lv_display_t *disp = lv_display_get_default();
    if (disp)
        lv_display_add_event_cb(disp, refr_ready_cb, LV_EVENT_REFR_READY, NULL);
    g_timer = lv_timer_create(timer_cb, 10, NULL);
}

static int start_emu(void)
{
    czemu_config_t cfg;
    czemu_config_init(&cfg);
    cfg.kernel = g_kernel;
    cfg.sd = g_sd[0] ? g_sd : NULL;
    cfg.qemu = getenv("CZ_QEMU");
    cfg.serial_log = g_serial_log[0] ? g_serial_log : NULL;
    cfg.serial_out = serial_out;
    cfg.log = core_log;
    cfg.hostfwd = getenv("CZ_HOSTFWD");
    const char *v;
    if ((v = getenv("CZ_SSH_PORT")))
        cfg.ssh_fwd_port = atoi(v);
    if ((v = getenv("CZ_BATTERY")) && *v) {
        cfg.battery_pct = atoi(v);
        cfg.charging = strchr(v, 'c') != NULL;
    }
    if ((v = getenv("CZ_HEADPHONES")) && *v == '1')
        cfg.headphones = 1;
    if ((v = getenv("CZ_NET")) && *v == '0')
        cfg.services &= ~(unsigned)(CZEMU_SVC_NET);
    if ((v = getenv("CZ_NET_LINK")) && !strcmp(v, "up"))
        cfg.net_link_up = 1;
    if ((v = getenv("CZ_NET_TRACE")) && *v == '1')
        cfg.trace_net = 1;
    if ((v = getenv("CZ_VERBOSE")) && *v == '1')
        cfg.verbose = 1;
    if ((v = getenv("CZ_CONSOLE_LOG")) && *v == '1')
        cfg.console_log = 1;
    if ((v = getenv("CZ_USB")) && *v == '0')
        cfg.services &= ~(unsigned)(CZEMU_SVC_USB);
    /* CZ_MODEL=lite: the Cardputer Zero Lite (no IMU, no camera) */
    if ((v = getenv("CZ_MODEL")) && !strcasecmp(v, "lite"))
        cfg.lite = 1;
    /* boot firmware emulation: kernel from the SD card, A/B slots, tryboot */
    if ((v = getenv("CZ_FIRMWARE")) && *v == '1') {
        cfg.firmware = 1;
        cfg.fw_tool = g_fw_tool;
        cfg.python = getenv("CZ_PYTHON");
        if ((v = getenv("CZ_FW_NO_TRYBOOT")) && *v == '1')
            cfg.fw_no_tryboot = 1;
        if ((v = getenv("CZ_FW_WDOG")) && atof(v) > 0)
            cfg.fw_wdog_ms = (int)(atof(v) * 1000);
    }
    blog("root %s", g_root);
    if (cfg.firmware && g_sd[0])
        blog("kernel: chosen by the boot firmware emulation from the SD card (config.txt + os.txt / tryboot.txt)");
    else
        blog("kernel %s%s", g_kernel, file_exists(g_kernel) ? "" : " (MISSING: run emu/run.sh or set CZ_KERNEL)");
    blog("sd card %s", g_sd[0] ? g_sd : "(none)");
    g_emu = czemu_new(&cfg);
    if (!g_emu)
        return -1;
    int rc = czemu_start(g_emu);
    if (cfg.lite)
        blog("model: Cardputer Zero Lite (no IMU, no camera)");
    else if (czemu_has_sensors(g_emu)) {
        /* CZ_IMU_TILT=pitch,roll[,heading]: orientation of the simulated IMU */
        double p = 0, r = 0, h = 0;
        if ((v = getenv("CZ_IMU_TILT")) && sscanf(v, "%lf,%lf,%lf", &p, &r, &h) >= 2)
            czemu_imu_tilt(g_emu, p, r, h);
        blog("sensors: simulated IMU (tilt %.0f / %.0f, heading %.0f) and camera", p, r, h);
    }
    const char *f = czemu_forwards(g_emu);
    if (f && *f) {
        char tmp[4096];
        snprintf(tmp, sizeof(tmp), "%s", f);
        for (char *s = NULL, *l = strtok_r(tmp, "\n", &s); l; l = strtok_r(NULL, "\n", &s))
            blog("host forward: %s", l);
        if (czemu_ssh_port(g_emu))
            blog("ssh: ssh -p %d root@127.0.0.1 (once sshd runs in the guest)", czemu_ssh_port(g_emu));
    }
    if (cfg.services & CZEMU_SVC_USB)
        blog("usb: the PC side is tools/emu/usbhost.py (USB app -> Connect to PC, then: python3 "
             "tools/emu/usbhost.py --shm auto copy FILE /FILE); RAM file %s, registered in %s",
             czemu_shm_path(g_emu), czemu_registry_file(g_emu)[0] ? czemu_registry_file(g_emu) : "(not registered)");
    return rc;
}

EXPORT void ui_init(void)
{
    if (g_inited) {
        /* emulator POWER -> "Reset": hard reset of the guest */
        blog("emulator reset -> restarting the guest");
        memset(g_fb, 0, sizeof(g_fb));
        if (g_canvas)
            lv_obj_invalidate(g_canvas);
        if (g_emu)
            czemu_restart(g_emu);
        return;
    }
    g_inited = 1;
    resolve_config();
    build_ui();
    SDL_AddEventWatch(event_watch, NULL);
    if (g_audio_on && !(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        blog("audio: SDL audio init failed (%s); audio disabled", SDL_GetError());
        g_audio_on = 0;
    }
    if (start_emu() != 0)
        blog("guest not started: %s", g_emu ? czemu_error(g_emu) : "out of memory");
    atexit(cleanup);
    pthread_t t;
    const char *script = getenv("CZ_SCRIPT");
    if (script && *script && pthread_create(&t, NULL, script_thread, strdup(script)) == 0)
        pthread_detach(t);
    const char *si = getenv("CZ_SERIAL_STDIN");
    if ((si ? *si == '1' : isatty(0)) && pthread_create(&t, NULL, stdin_thread, NULL) == 0)
        pthread_detach(t);
}
