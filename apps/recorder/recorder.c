/* Recorder app: records a microphone and plays the recordings.
 *
 * The list: "New recording", the microphone and its gain, then the files of
 * /sd/recordings, newest first.  Enter on a file plays it through the player
 * service (Music shows it too), D deletes it.  The recording screen shows the
 * time and the level; leaving it, or the app (HOME), finishes the file: the
 * microphone never stays on behind the user's back. */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include <cz/audio_in.h>
#include <cz/recorder.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "appkit.h"

#define TICK_MS  100
#define MAX_FILES 40
#define HIST     150
enum { R_NEW = 1, R_SOURCE, R_GAIN, R_FILES, R_FILE0 = 100 };

static struct {
    char name[MAX_FILES][64];
    u64  size[MAX_FILES];
    int  n;
    u8   hist[HIST];
    int  hn;
} A;

static int by_name_desc(const void *a, const void *b) { return strcmp(b, a); }

static void scan(void)
{
    A.n = 0;
    cz_dir_t *d;
    cz_dirent_t *e = malloc(sizeof(*e));
    if (!e || cz_opendir(CZ_REC_DIR, &d) < 0) {
        free(e);
        return;
    }
    /* the names carry the date: keep the newest MAX_FILES */
    while (cz_readdir(d, e) == 1) {
        if (e->is_dir || strcasecmp(ak_ext(e->name), "wav") || strlen(e->name) >= sizeof(A.name[0]))
            continue;
        if (A.n == MAX_FILES) {
            if (strcmp(e->name, A.name[MAX_FILES - 1]) <= 0)
                continue;
            A.n--;
        }
        strlcpy(A.name[A.n++], e->name, sizeof(A.name[0]));
        qsort(A.name, (size_t)A.n, sizeof(A.name[0]), by_name_desc);
    }
    cz_closedir(d);
    free(e);
    char p[128];
    for (int i = 0; i < A.n; i++) {
        cz_stat_t s;
        snprintf(p, sizeof(p), CZ_REC_DIR "/%s", A.name[i]);
        A.size[i] = cz_stat(p, &s) == 0 ? s.size : 0;
    }
}

static int source(void) { return CZ_CLAMP(cz_setting_get_int("recorder.source", CZ_MIC_AUTO), CZ_MIC_AUTO, CZ_MIC_BLUETOOTH); }

static const char *source_label(int s)
{
    static const char *const n[] = { "Automatic", "Built-in", "Headset", "Bluetooth" };
    return n[s];
}

static void build(ak_page_t *p)
{
    ak_page_clear(p);
    cz_player_status_t ps;
    cz_player_status(&ps);
    ak_row_t *r = ak_row_add(p, AK_ROW_ACTION, R_NEW, "New recording");
    r->icon = AK_IC_PLUS;
    r->disabled = !cz_mic_available(source());
    r = ak_row_add(p, AK_ROW_CHOICE, R_SOURCE, "Microphone");
    r->icon = AK_IC_SOUND;
    cz_mic_status_t ms;
    cz_mic_status(&ms);
    if (source() == CZ_MIC_AUTO)
        ak_row_value(r, "Automatic (%s)", cz_mic_source_name(ms.source));
    else
        ak_row_value(r, "%s%s", source_label(source()), cz_mic_available(source()) ? "" : ": not connected");
    if (source() != CZ_MIC_BLUETOOTH && !(source() == CZ_MIC_AUTO && ms.source == CZ_MIC_BLUETOOTH)) {
        r = ak_row_add(p, AK_ROW_RANGE, R_GAIN, "Gain");
        r->icon = AK_IC_SOUND;
        r->pct = (i16)(cz_mic_get_gain(source()) * 100 / 42);
        ak_row_value(r, "%d dB", cz_mic_get_gain(source()));
    }
    ak_row_add(p, AK_ROW_HEADER, R_FILES, A.n ? "Recordings" : "No recordings yet");
    for (int i = 0; i < A.n; i++) {
        r = ak_row_add(p, AK_ROW_ACTION, R_FILE0 + i, "");
        if (!r)
            break;
        /* REC_20261222_184512.wav -> 2026-12-22 18:45:12 */
        const char *n = A.name[i];
        if (strlen(n) == 23 && !strncmp(n, "REC_", 4))
            snprintf(r->label, sizeof(r->label), "%.4s-%.2s-%.2s %.2s:%.2s:%.2s", n + 4, n + 8, n + 10, n + 13, n + 15,
                     n + 17);
        else
            ak_fit(r->label, sizeof(r->label), n, 30);
        r->icon = AK_IC_AUDIO;
        r->on = ps.state == CZ_PLAYER_PLAYING && !strcmp(ak_basename(ps.path), n) && ak_path_inside(ps.path, CZ_REC_DIR);
        u32 s = (u32)((A.size[i] > 44 ? A.size[i] - 44 : 0) / 96000);
        ak_row_value(r, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
    }
}

static void draw_recording(const cz_rec_status_t *s, bool full)
{
    const cz_theme_t *t = cz_theme();
    int y = CZ_UI_APP_Y;
    char b[64];
    if (full) {
        cz_ui_set_title("Recording");
        cz_gfx_fill_rect(0, y, CZ_LCD_WIDTH, CZ_UI_APP_H, t->bg);
        ak_draw_footer("Enter / Esc stop and save");
    }
    cz_gfx_fill_rect(0, y + 8, CZ_LCD_WIDTH, 40, t->bg);
    if (s->ms / 500 % 2 == 0)
        cz_gfx_circle(92, y + 21, 6, t->warn, true);
    snprintf(b, sizeof(b), "%02u:%02u.%u", (unsigned)(s->ms / 60000), (unsigned)(s->ms / 1000 % 60),
             (unsigned)(s->ms / 100 % 10));
    cz_gfx_text(110, y + 13, b, &cz_font_8x16, t->fg, t->bg);
    char sz[16];
    ak_fmt_size(sz, sizeof(sz), s->bytes);
    snprintf(b, sizeof(b), "%s microphone, %s", cz_mic_source_name(s->source), sz);
    cz_gfx_text_center(y + 36, b, &cz_font_6x8, t->dim, t->bg);
    /* the last 15 s, newest on the right; -60..0 dBFS from the middle out */
    int gy = y + 54, gh = 80, mid = gy + gh / 2;
    cz_gfx_fill_rect(10, gy, 300, gh, t->panel);
    for (int i = 0; i < HIST && i < A.hn; i++) {
        int h = A.hist[(A.hn - 1 - i) % HIST] * (gh / 2 - 2) / 255;
        cz_gfx_fill_rect(308 - 2 * i, mid - h, 1, 2 * h + 1, h >= gh / 2 - 3 ? t->warn : t->accent);
    }
    cz_gfx_present();
}

/* peak -> 0..255 over 60 dB: 20*log10 by halvings, 6 dB each with a linear rest */
static u8 level(int peak)
{
    int db10 = 0, v = CZ_MAX(peak, 1);
    while (v < 16384 && db10 > -600) {
        v *= 2;
        db10 -= 60;
    }
    db10 -= (32768 - v) * 60 / 16384;
    return (u8)CZ_CLAMP((600 + db10) * 255 / 600, 0, 255);
}

static int record(void)
{
    cz_player_stop();                          /* not into the recording */
    A.hn = 0;
    int r = cz_rec_start(NULL, 48000, source());
    if (r < 0) {
        ak_message("Recorder", r == -CZ_ENODEV ? "This microphone is not connected."
                             : r == -CZ_EBUSY ? "The microphone is in use." : strerror(-r));
        return cz_ui_should_quit() ? AK_QUIT : AK_REBUILD;
    }
    cz_rec_status_t s;
    cz_rec_status(&s);
    draw_recording(&s, true);
    cz_ui_set_tick(TICK_MS);
    int res = AK_REBUILD;
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT) {
            res = AK_QUIT;
            break;
        }
        if (type == CZ_UI_EV_TICK || type == CZ_UI_EV_REDRAW) {
            cz_rec_status(&s);
            if (!s.active)
                break;
            if (type == CZ_UI_EV_TICK)
                A.hist[A.hn++ % HIST] = level(s.peak);
            draw_recording(&s, type == CZ_UI_EV_REDRAW);
        } else if (ak_key_down(&ev) && ev.key.action == CZ_KEY_PRESSED &&
                   (ak_key_is_back(&ev.key) || ak_key_is_enter(&ev.key))) {
            break;
        }
    }
    cz_ui_set_tick(0);
    r = cz_rec_stop();
    if (res != AK_QUIT) {
        if (r < 0)
            ak_message("Recording ended", strerror(-r));
        else
            ak_toast("Saved");
    }
    scan();
    cz_ui_set_title("Recorder");
    return res;
}

static int on_enter(ak_page_t *p, ak_row_t *r)
{
    if (r->id == R_NEW) {
        int res = record();
        if (A.n)
            r->id = R_FILE0;                   /* the page keeps the selected id: Enter plays it */
        return res;
    }
    if (r->id >= R_FILE0 && r->id < R_FILE0 + A.n) {
        char path[128];
        snprintf(path, sizeof(path), CZ_REC_DIR "/%s", A.name[r->id - R_FILE0]);
        if (r->on)
            cz_player_stop();
        else if (cz_player_play_file(path) < 0)
            ak_toast("Cannot play this file");
    }
    return AK_REBUILD;
}

static void on_adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    if (r->id == R_SOURCE)
        cz_setting_set_int("recorder.source", (source() + dir + 4) % 4);
    else if (r->id == R_GAIN)
        cz_mic_set_gain(source(), CZ_CLAMP(cz_mic_get_gain(source()) + 3 * dir, 0, 42));
}

static bool on_key(ak_page_t *p, ak_row_t *r, const cz_key_event_t *k, int *res)
{
    if ((k->ch != 'd' && k->ch != 'D') || !r || r->id < R_FILE0 || r->id >= R_FILE0 + A.n)
        return false;
    char path[128];
    snprintf(path, sizeof(path), CZ_REC_DIR "/%s", A.name[r->id - R_FILE0]);
    if (ak_confirm("Delete recording?", r->label)) {
        cz_player_status_t ps;
        cz_player_status(&ps);
        if (!strcmp(ps.path, path))
            cz_player_stop();
        int e = cz_unlink(path);
        for (int i = 0; i < 20 && e == -CZ_EBUSY; i++) {      /* the player closes it in its own thread */
            cz_sleep_ms(50);
            e = cz_unlink(path);
        }
        if (e < 0)
            ak_message("Recorder", strerror(-e));
        scan();
    }
    *res = AK_REBUILD;
    return true;
}

static void recorder_main(void *arg)
{
    (void)arg;
    scan();
    static ak_page_t p;
    memset(&p, 0, sizeof(p));
    p.title = "Recorder";
    p.hint = "Enter record / play  D delete  Esc back";
    p.tick_ms = 1000;
    p.build = build;
    p.on_enter = on_enter;
    p.on_adjust = on_adjust;
    p.on_key = on_key;
    ak_page_run(&p);
}

static bool recorder_available(void) { return AK_HAVE(cz_mic_available) && cz_mic_available(CZ_MIC_AUTO); }

CZ_APP(recorder, .title = "Recorder", .glyph = 'R', .color = CZ_RGB(200, 60, 70), .main = recorder_main, .order = 34,
       .available = recorder_available);
