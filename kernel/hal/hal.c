/* HAL dispatch: backends register ops, the OS calls the cz_* functions.
 * (owner: kernel-core; backends live in the driver modules) */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/board.h>
#include <string.h>

/* ---- display --------------------------------------------------------------- */
static const cz_display_ops_t *disp;
static int backlight = 60;
static bool disp_on = true;

void cz_display_register_backend(const cz_display_ops_t *ops)
{
    disp = ops;
    CZ_LOGI("hal", "display backend: %s", ops->name);
    if (disp->set_backlight)
        disp->set_backlight(backlight);
}
int cz_display_flush(const u16 *fb, const cz_rect_t *r)
{
    if (!disp || !disp->flush)
        return -CZ_ENODEV;
    cz_rect_t full = { 0, 0, CZ_LCD_WIDTH, CZ_LCD_HEIGHT };
    return disp->flush(fb, r ? r : &full);
}
int cz_display_show(const u16 *px) { return disp && disp->show ? disp->show(px) : -CZ_ENOSYS; }
void cz_display_wait_idle(void) { if (disp && disp->wait_idle) disp->wait_idle(); }

/* Panic screen (IRQs masked, scheduler stopped).  Only uses ops that are
 * guaranteed not to sleep: flush_polled, or the emulator's PV backend whose
 * ops are plain stores into the shared window. */
int cz__display_panic_flush(const u16 *fb)
{
    if (!disp)
        return -CZ_ENODEV;
    cz_rect_t full = { 0, 0, CZ_LCD_WIDTH, CZ_LCD_HEIGHT };
    if (disp->flush_polled)
        return disp->flush_polled(fb, &full);
    if (cz_platform() != CZ_PLATFORM_HW && disp->flush) {
        if (disp->set_power)
            disp->set_power(true);
        if (disp->set_backlight)
            disp->set_backlight(backlight > 20 ? backlight : 60);
        return disp->flush(fb, &full);
    }
    return -CZ_ENOSYS;
}
void cz_display_set_backlight(int percent)
{
    backlight = CZ_CLAMP(percent, 0, 100);
    if (disp && disp->set_backlight)
        disp->set_backlight(backlight);
}
int  cz_display_get_backlight(void) { return backlight; }
void cz_display_set_power(bool on)
{
    disp_on = on;
    if (disp && disp->set_power)
        disp->set_power(on);
}
bool cz_display_is_on(void) { return disp_on; }

/* ---- input queue ------------------------------------------------------------- */
#define INPUT_Q 64
static cz_key_event_t input_q[INPUT_Q];
static volatile u32 iq_head, iq_tail;
static cz_waitq_t input_wq;
static u64 last_activity_ms;
#define MAX_HOOKS 8
static cz_input_hook_t hooks[MAX_HOOKS];
static int nhooks;

void cz_input_add_hook(cz_input_hook_t hook)
{
    if (nhooks < MAX_HOOKS)
        hooks[nhooks++] = hook;
}

void cz_input_push(const cz_key_event_t *ev)
{
    cz_irqflags_t f = cz_irq_save();
    if (iq_head - iq_tail < INPUT_Q) {
        input_q[iq_head % INPUT_Q] = *ev;
        iq_head++;
    }
    last_activity_ms = cz_time_ms();
    cz_irq_restore(f);
    cz_waitq_wake_all(&input_wq);
}

int cz_input_get(cz_key_event_t *ev, int timeout_ms)
{
    u64 deadline = timeout_ms < 0 ? ~0ULL : cz_time_us() + (u64)timeout_ms * 1000;
    for (;;) {
        cz_irqflags_t f = cz_irq_save();
        if (iq_head != iq_tail) {
            *ev = input_q[iq_tail % INPUT_Q];
            iq_tail++;
            cz_irq_restore(f);
            bool consumed = false;
            for (int i = 0; i < nhooks && !consumed; i++)
                consumed = hooks[i](ev);
            if (consumed)
                continue;
            return 1;
        }
        if (timeout_ms >= 0 && (timeout_ms == 0 || cz_time_us() >= deadline)) {
            cz_irq_restore(f);
            return 0;
        }
        cz_waitq_wait_until(&input_wq, deadline);   /* IRQs masked: no lost wakeup */
        cz_irq_restore(f);
    }
}

u64 cz_input_last_activity_ms(void) { return last_activity_ms; }

/* ---- audio ------------------------------------------------------------------- */
static const cz_audio_ops_t *aud;
static int volume = 50;

void cz_audio_register_backend(const cz_audio_ops_t *ops)
{
    aud = ops;
    CZ_LOGI("hal", "audio backend: %s", ops->name);
    if (aud->set_volume)
        aud->set_volume(volume);
}
int cz_audio_open(u32 rate, int ch) { return aud && aud->open ? aud->open(rate, ch) : -CZ_ENODEV; }
int cz_audio_write(const i16 *f, size_t n) { return aud && aud->write ? aud->write(f, n) : -CZ_ENODEV; }
size_t cz_audio_queued(void) { return aud && aud->queued ? aud->queued() : 0; }
void cz_audio_close(void) { if (aud && aud->close) aud->close(); }
void cz_audio_set_volume(int p)
{
    volume = CZ_CLAMP(p, 0, 100);
    if (aud && aud->set_volume)
        aud->set_volume(volume);
}
int  cz_audio_get_volume(void) { return volume; }
bool cz_audio_headphones(void) { return aud && aud->headphones ? aud->headphones() : false; }
int  cz_audio_flush(void) { return aud && aud->flush ? aud->flush() : -CZ_ENOSYS; }
int  cz_audio_pause(bool on) { return aud && aud->pause ? aud->pause(on) : -CZ_ENOSYS; }

/* ---- block devices ------------------------------------------------------------- */
#define MAX_BLK 8
static cz_blockdev_t *blkdevs[MAX_BLK];
int cz_blockdev_register(cz_blockdev_t *d)
{
    for (int i = 0; i < MAX_BLK; i++) {
        if (!blkdevs[i]) {
            blkdevs[i] = d;
            CZ_LOGI("hal", "block device %s: %llu blocks", d->name, (unsigned long long)d->num_blocks);
            return 0;
        }
    }
    return -CZ_ENOSPC;
}
int cz_blockdev_unregister(cz_blockdev_t *d)
{
    for (int i = 0; i < MAX_BLK; i++) {
        if (blkdevs[i] == d) {
            blkdevs[i] = NULL;
            return 0;
        }
    }
    return -CZ_ENOENT;
}
cz_blockdev_t *cz_blockdev_find(const char *name)
{
    for (int i = 0; i < MAX_BLK; i++)
        if (blkdevs[i] && (!name || strcmp(blkdevs[i]->name, name) == 0))
            return blkdevs[i];
    return NULL;
}

/* ---- battery / rtc ------------------------------------------------------------- */
static const cz_battery_ops_t *bat;
void cz_battery_register_backend(const cz_battery_ops_t *ops) { bat = ops; }
int cz_battery_get(cz_battery_t *b)
{
    if (bat && bat->get)
        return bat->get(b);
    b->percent = -1; b->millivolts = -1; b->charging = false; b->external_power = false;
    return -CZ_ENODEV;
}

static const cz_rtc_ops_t *rtc;
void cz_rtc_register_backend(const cz_rtc_ops_t *ops)
{
    rtc = ops;
    i64 t;
    if (rtc->get && rtc->get(&t) == 0 && t > 1600000000)
        cz_wallclock_set(t);
}
int cz_rtc_get(i64 *t) { return rtc && rtc->get ? rtc->get(t) : -CZ_ENODEV; }
int cz_rtc_set(i64 t) { return rtc && rtc->set ? rtc->set(t) : -CZ_ENODEV; }
