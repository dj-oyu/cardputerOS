/* Settings > Sound: volume, key click, output, test tone. */
#include "settings.h"
#include <stdio.h>
#include <string.h>

enum { R_VOL = 1, R_CLICK, R_OUT, R_TEST, R_VOICE };

static int volume(void)
{
    return CZ_CLAMP(cz_setting_get_int("audio.volume", cz_audio_get_volume()), 0, 100);
}

static bool player_busy(void)
{
    if (!AK_HAVE(cz_player_status))
        return false;
    cz_player_status_t s;
    memset(&s, 0, sizeof s);
    cz_player_status(&s);
    return s.state == CZ_PLAYER_PLAYING;
}

static void build(ak_page_t *p)
{
    ak_page_clear(p);
    ak_row_t *r = ak_row_add(p, AK_ROW_RANGE, R_VOL, "Volume");
    r->pct = (i16)volume();
    ak_row_value(r, r->pct ? "%d%%" : "Mute", r->pct);
    r = ak_row_add(p, AK_ROW_TOGGLE, R_CLICK, "Key click");
    r->on = cz_setting_get_int("audio.keyclick", 0) != 0;
    r = ak_row_add(p, AK_ROW_NAV, R_OUT, "Output");
    st_audio_output_name(r->value, sizeof r->value);
    r = ak_row_add(p, AK_ROW_ACTION, R_TEST, "Play test sound");
#ifdef CZ_ZCLAW
    st_voice_row(p, R_VOICE);
#endif
}

static void adjust(ak_page_t *p, ak_row_t *r, int dir)
{
#ifdef CZ_ZCLAW
    if (r->id == R_VOICE) st_voice_adjust(dir);
#endif
    if (r->id == R_VOL) {
        int v = CZ_CLAMP(volume() + (dir ? dir : 1) * 5, 0, 100) / 5 * 5;
        st_set_int("audio.volume", v);
        cz_audio_set_volume(v);
    } else if (r->id == R_CLICK) {
        bool on = dir == 0 ? !r->on : dir > 0;
        st_set_int("audio.keyclick", on);
    }
}

/* Two-note chime, 48 kHz stereo, generated with a sine oscillator. */
static int play_chime(void *arg)
{
    (void)arg;
    int r = cz_audio_open(48000, 2);
    if (r < 0)
        return r;
    /* 880 Hz and 1318.5 Hz: cos/sin(2*pi*f/48000) for the recurrence
     * y[n] = 2c*y[n-1] - y[n-2] */
    static const float coefs[2] = { 0.99337277f, 0.98514307f };
    static const float sins[2] = { 0.11493715f, 0.17173567f };
    i16 buf[256 * 2];
    for (int note = 0; note < 2; note++) {
        float y1 = 0.0f, y2 = -sins[note], c2 = 2.0f * coefs[note];
        float env = 0.55f;
        int frames = 48000 * (note ? 260 : 140) / 1000;
        while (frames > 0) {
            int n = frames > 256 ? 256 : frames;
            for (int i = 0; i < n; i++) {
                float y = c2 * y1 - y2;
                y2 = y1;
                y1 = y;
                i16 s = (i16)(y * env * 32767.0f);
                buf[2 * i] = buf[2 * i + 1] = s;
                env *= note ? 0.99985f : 0.99992f;
            }
            if (cz_audio_write(buf, (size_t)n) < 0)
                break;
            frames -= n;
        }
    }
    /* let the tail play out before powering the codec down */
    for (int i = 0; i < 50 && cz_audio_queued() > 0; i++)
        cz_sleep_ms(10);
    cz_audio_close();
    return 0;
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    if (r->id == R_OUT)
        return st_audio_output_pick();
#ifdef CZ_ZCLAW
    if (r->id == R_VOICE) return st_voice_menu();
#endif
    if (r->id != R_TEST)
        return AK_STAY;
    if (player_busy()) {
        ak_toast("Music is playing");
        return AK_STAY;
    }
    int res = ak_job_run("Sound", "Playing test sound...", play_chime, NULL, 400);
    if (res < 0)
        ak_message("Sound", "No audio output available.");
    return AK_STAY;
}

static ak_page_t page = {
    .title = "Sound",
    .hint = ST_HINT_LIST,
    .tick_ms = 2000,                   /* headphone plug state */
    .build = build,
    .on_adjust = adjust,
    .on_enter = enter,
};

int st_sound_run(void)
{
    return ak_page_run(&page);
}

void st_sound_summary(char *out, size_t n)
{
    int v = volume();
    if (v)
        snprintf(out, n, "%d%%", v);
    else
        snprintf(out, n, "Mute");
}
