/* Level app: bubble level, compass and raw motion data from the IMU.
 *
 * Views (Tab / Left / Right): Level (pitch and roll, Enter sets the zero),
 * Compass (tilt compensated heading; Enter calibrates the magnetometer, not C:
 * C is the right arrow here), Data
 * (accelerometer, gyroscope, magnetometer, temperature and a graph).  The
 * launcher hides the app when there is no IMU (Cardputer Zero Lite).
 * Sampling follows the UI tick (20 Hz), which stops while the display is off;
 * the IMU driver powers the sensor down then.  Docs: docs/modules/imu.md. */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/imu.h>
#include <cz/services.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "appkit.h"

#define TICK_MS  50
#define CX       80                      /* dial / bubble circle */
#define CY       (CZ_UI_APP_Y + 73)
#define R        66
#define PX       166                     /* right panel */
#define PW       (CZ_LCD_WIDTH - PX - 4)
#define GRAPH_N  150
#define DEG2RAD  0.01745329252f

enum { V_LEVEL = 0, V_COMPASS, V_DATA, V_COUNT };

static struct {
    bool open;
    int  err;
    int  view;
    cz_imu_sample_t s;           /* newest sample                      */
    float fx, fy, fz;            /* low-pass filtered acceleration     */
    float hdg;                   /* smoothed heading, -1 none          */
    float zero_p, zero_r;        /* Enter: current tilt becomes zero   */
    bool have;                   /* s is valid                         */
    char key[96];                /* last drawn state (skip redraws)    */
    float hist[3][GRAPH_N];      /* Data view: acceleration history    */
    int  hn;
} st;

static const cz_theme_t *T(void) { return cz_theme(); }

static bool imu_available(void)
{
    return AK_HAVE(cz_imu_present) && cz_imu_present();
}

static const char *view_hint(int v)
{
    switch (v) {
    case V_LEVEL:   return "Enter zero  R reset  Tab view  Esc back";
    case V_COMPASS: return "Enter calibrate  Tab view  Esc back";
    default:        return "Tab view  Esc back";
    }
}

static const char *view_title(int v)
{
    return v == V_LEVEL ? "Level" : v == V_COMPASS ? "Compass" : "Motion data";
}

static void tilt(float *p, float *r)
{
    cz_imu_sample_t f = st.s;
    f.ax = st.fx;
    f.ay = st.fy;
    f.az = st.fz;
    cz_imu_tilt(&f, p, r);
    *p -= st.zero_p;
    *r -= st.zero_r;
}

/* ---- screens -------------------------------------------------------------------- */
static void message(const char *title, const char *l1, const char *l2)
{
    const cz_theme_t *t = T();
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
    cz_gfx_text_center(CZ_UI_APP_Y + 40, title, &cz_font_8x16, t->fg, t->bg);
    if (l1)
        cz_gfx_text_center(CZ_UI_APP_Y + 66, l1, &cz_font_6x8, t->dim, t->bg);
    if (l2)
        cz_gfx_text_center(CZ_UI_APP_Y + 80, l2, &cz_font_6x8, t->dim, t->bg);
    ak_draw_footer("Esc back");
    cz_gfx_present();
}

static void deg_text(char *out, size_t n, float v)
{
    snprintf(out, n, "%+.1f\xc2\xb0", (double)v);       /* degree sign */
}

static void draw_level(void)
{
    const cz_theme_t *t = T();
    float p, r;
    tilt(&p, &r);
    /* bubble rises to the high side: top edge up -> up, right side down -> left */
    float k = (float)(R - 12) / 30.0f;                   /* 30 degrees to the rim */
    float dx = -r * k, dy = -p * k;
    float d = sqrtf(dx * dx + dy * dy);
    if (d > (float)(R - 12)) {
        dx *= (float)(R - 12) / d;
        dy *= (float)(R - 12) / d;
    }
    int bx = CX + (int)lroundf(dx), by = CY + (int)lroundf(dy);
    bool level = fabsf(p) < 1.0f && fabsf(r) < 1.0f;
    char pt[16], rt[16], key[sizeof(st.key)];
    deg_text(pt, sizeof(pt), p);
    deg_text(rt, sizeof(rt), r);
    snprintf(key, sizeof(key), "L%d,%d,%d|%s|%s", bx, by, level, pt, rt);
    if (!strcmp(key, st.key))
        return;
    memcpy(st.key, key, sizeof(key));
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, PX - 4, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
    cz_gfx_circle(CX, CY, R, t->panel, true);
    cz_gfx_circle(CX, CY, R, t->border, false);
    cz_gfx_circle(CX, CY, (int)(10 * k) + 10, t->border, false);   /* 10 degrees */
    cz_gfx_hline(CX - R + 4, CY, 2 * R - 8, t->border);
    cz_gfx_vline(CX, CY - R + 4, 2 * R - 8, t->border);
    cz_color_t bc = level ? t->ok : t->accent;
    cz_gfx_circle(bx, by, 10, bc, true);
    cz_gfx_circle(CX, CY, 11, level ? t->ok : t->fg, false);        /* target ring */
    /* panel */
    cz_gfx_fill_rect(PX - 4, CZ_UI_APP_Y, CZ_LCD_WIDTH - PX + 4, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
    int y = CZ_UI_APP_Y + 6;
    cz_gfx_text(PX, y, "Pitch", &cz_font_6x8, t->dim, t->bg);
    cz_gfx_text(PX, y + 10, pt, &cz_font_8x16, t->fg, t->bg);
    y += 34;
    cz_gfx_text(PX, y, "Roll", &cz_font_6x8, t->dim, t->bg);
    cz_gfx_text(PX, y + 10, rt, &cz_font_8x16, t->fg, t->bg);
    y += 38;
    if (level)
        cz_gfx_text(PX, y, "Level", &cz_font_8x16, t->ok, t->bg);
    if (st.zero_p != 0 || st.zero_r != 0)
        cz_gfx_text(PX, y + 22, "zero set (R resets)", &cz_font_6x8, t->dim, t->bg);
}

static const char *cardinal(float h)
{
    static const char *const n[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    return n[(int)((h + 22.5f) / 45.0f) & 7];
}

static void draw_compass(void)
{
    const cz_theme_t *t = T();
    if (!st.s.has_mag) {
        if (strcmp(st.key, "nomag")) {
            strcpy(st.key, "nomag");
            cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
            cz_gfx_text_center(CZ_UI_APP_Y + 50, "No magnetometer", &cz_font_8x16, t->fg, t->bg);
            cz_gfx_text_center(CZ_UI_APP_Y + 74, "This board has no BMM150 compass chip.", &cz_font_6x8, t->dim,
                               t->bg);
        }
        return;
    }
    float h = st.hdg < 0 ? 0 : st.hdg;
    int hi = (int)lroundf(h) % 360;
    float field = sqrtf(st.s.mx * st.s.mx + st.s.my * st.s.my + st.s.mz * st.s.mz);
    char key[sizeof(st.key)], ht[16], ft[24];
    snprintf(ht, sizeof(ht), "%d\xc2\xb0", hi);
    snprintf(ft, sizeof(ft), "field %.0f \xc2\xb5T", (double)field);
    snprintf(key, sizeof(key), "C%d|%s", hi, ft);
    if (!strcmp(key, st.key))
        return;
    memcpy(st.key, key, sizeof(key));
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, PX - 4, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
    cz_gfx_circle(CX, CY, R, t->panel, true);
    cz_gfx_circle(CX, CY, R, t->border, false);
    /* the dial turns: north is at -heading from the top of the screen */
    for (int a = 0; a < 360; a += 30) {
        float ang = ((float)a - h) * DEG2RAD;
        float s = sinf(ang), c = cosf(ang);
        int r0 = a % 90 ? R - 7 : R - 11;
        cz_gfx_line(CX + (int)lroundf(s * (float)r0), CY - (int)lroundf(c * (float)r0),
                    CX + (int)lroundf(s * (float)(R - 2)), CY - (int)lroundf(c * (float)(R - 2)), t->dim);
    }
    static const char *const names[] = { "N", "E", "S", "W" };
    for (int i = 0; i < 4; i++) {
        float ang = ((float)(i * 90) - h) * DEG2RAD;
        int x = CX + (int)lroundf(sinf(ang) * (float)(R - 22)), y = CY - (int)lroundf(cosf(ang) * (float)(R - 22));
        cz_gfx_text(x - 3, y - 8, names[i], &cz_font_8x16, i == 0 ? t->warn : t->fg, t->panel);
    }
    /* fixed index at the top: where the device points */
    cz_gfx_line_w(CX, CY - R + 2, CX, CY - 18, 3, t->accent);
    cz_gfx_circle(CX, CY, 4, t->accent, true);
    cz_gfx_fill_rect(PX - 4, CZ_UI_APP_Y, CZ_LCD_WIDTH - PX + 4, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
    int y = CZ_UI_APP_Y + 6;
    cz_gfx_text(PX, y, "Heading", &cz_font_6x8, t->dim, t->bg);
    cz_gfx_text(PX, y + 10, ht, &cz_font_8x16, t->fg, t->bg);
    cz_gfx_text(PX + 48, y + 10, cardinal(h), &cz_font_8x16, t->accent, t->bg);
    y += 36;
    cz_gfx_text(PX, y, ft, &cz_font_6x8, t->dim, t->bg);
    cz_imu_info_t ii;
    cz_imu_info(&ii);
    bool cal = ii.mag_offset[0] != 0 || ii.mag_offset[1] != 0 || ii.mag_offset[2] != 0;
    cz_gfx_text(PX, y + 12, cal ? "calibrated" : "not calibrated (Enter)", &cz_font_6x8, cal ? t->dim : t->warn,
                t->bg);
    cz_gfx_text_box(&(cz_rect_t){ PX, y + 30, PX + PW, y + 70 }, "Magnetic north. Keep away from magnets and steel.",
                    &cz_font_6x8, t->dim, t->bg, 0, 10, true);
}

static void draw_data(void)
{
    const cz_theme_t *t = T();
    const cz_imu_sample_t *s = &st.s;
    char l[6][40];
    snprintf(l[0], sizeof(l[0]), "accel %+7.2f %+7.2f %+7.2f g", (double)s->ax, (double)s->ay, (double)s->az);
    snprintf(l[1], sizeof(l[1]), "gyro  %+7.1f %+7.1f %+7.1f \xc2\xb0/s", (double)s->gx, (double)s->gy,
             (double)s->gz);
    if (s->has_mag)
        snprintf(l[2], sizeof(l[2]), "mag   %+7.1f %+7.1f %+7.1f \xc2\xb5T", (double)s->mx, (double)s->my,
                 (double)s->mz);
    else
        snprintf(l[2], sizeof(l[2]), "mag  -");
    if (s->temp_c > -999.0f)
        snprintf(l[3], sizeof(l[3]), "temp %.1f C", (double)s->temp_c);
    else
        snprintf(l[3], sizeof(l[3]), "temp -");
    const cz_font_t *f = &cz_font_6x8;
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
    int y = CZ_UI_APP_Y + 3;
    snprintf(l[4], sizeof(l[4]), "%6s%7s %7s %7s", "", "x", "y", "z");
    cz_gfx_text(6, y, l[4], f, t->dim, t->bg);
    y += 10;
    for (int i = 0; i < 4; i++, y += 10)
        cz_gfx_text(6, y, l[i], f, i == 3 ? t->dim : t->fg, t->bg);
    /* graph: acceleration x / y / z over the last GRAPH_N samples, +-2 g */
    int gx = 6, gy = y + 4, gw = GRAPH_N * 2, gh = AK_FOOTER_Y - gy - 4;
    cz_gfx_rect(gx - 1, gy - 1, gw + 2, gh + 2, t->border);
    cz_gfx_hline(gx, gy + gh / 2, gw, ak_blend(t->dim, t->bg, 60));
    static const cz_color_t col[3] = { CZ_RGB(240, 80, 80), CZ_RGB(80, 220, 100), CZ_RGB(90, 150, 255) };
    int n = st.hn < GRAPH_N ? st.hn : GRAPH_N;
    for (int a = 0; a < 3; a++) {
        int px = -1, py = 0;
        for (int i = 0; i < n; i++) {
            float v = st.hist[a][(st.hn - n + i) % GRAPH_N];
            v = v > 2.0f ? 2.0f : v < -2.0f ? -2.0f : v;
            int x = gx + (GRAPH_N - n + i) * 2, yy = gy + gh / 2 - (int)lroundf(v / 2.0f * (float)(gh / 2 - 1));
            if (px >= 0)
                cz_gfx_line(px, py, x, yy, col[a]);
            px = x;
            py = yy;
        }
        cz_gfx_text(gx + gw + 4, gy + 2 + a * 10, a == 0 ? "x" : a == 1 ? "y" : "z", f, col[a], t->bg);
    }
}

static void draw(bool full)
{
    if (full) {
        cz_gfx_clear(T()->bg);
        st.key[0] = 0;
        ak_draw_footer(view_hint(st.view));
        cz_ui_set_title(view_title(st.view));
    }
    if (!st.have) {
        cz_gfx_present();
        return;
    }
    if (st.view == V_LEVEL)
        draw_level();
    else if (st.view == V_COMPASS)
        draw_compass();
    else
        draw_data();
    cz_gfx_present();
}

/* ---- sampling ---------------------------------------------------------------------- */
static void sample(void)
{
    cz_imu_sample_t s;
    int r = cz_imu_read(&s);
    if (r < 0) {
        st.err = r;
        return;
    }
    if (!st.have) {
        st.fx = s.ax;
        st.fy = s.ay;
        st.fz = s.az;
    }
    const float a = 0.35f;                     /* low-pass for a calm bubble */
    st.fx += (s.ax - st.fx) * a;
    st.fy += (s.ay - st.fy) * a;
    st.fz += (s.az - st.fz) * a;
    st.s = s;
    st.have = true;
    float h = cz_imu_heading(&s);
    if (h < 0) {
        st.hdg = -1;
    } else if (st.hdg < 0) {
        st.hdg = h;
    } else {                                    /* smooth on the circle */
        float d = h - st.hdg;
        d -= 360.0f * floorf((d + 180.0f) / 360.0f);
        st.hdg += d * 0.3f;
        st.hdg -= 360.0f * floorf(st.hdg / 360.0f);
    }
    st.hist[0][st.hn % GRAPH_N] = s.ax;
    st.hist[1][st.hn % GRAPH_N] = s.ay;
    st.hist[2][st.hn % GRAPH_N] = s.az;
    st.hn++;
    /* handling the device counts as activity: the screen stays on */
    if (fabsf(s.gx) + fabsf(s.gy) + fabsf(s.gz) > 30.0f)
        cz_pm_activity();
}

/* Compass calibration: the user turns the device in every direction for up
 * to 20 s; the centre of the sphere fitted to the readings is the hard-iron
 * offset (cz_imu_cal_*).  The min / max span per axis only tells when the
 * device has turned far enough.  Returns true when the app must quit (HOME). */
static bool calibrate(void)
{
    const cz_theme_t *t = T();
    cz_imu_info_t ii;
    cz_imu_info(&ii);
    float off[3] = { ii.mag_offset[0], ii.mag_offset[1], ii.mag_offset[2] };
    float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f };
    cz_imu_cal_t cal;
    cz_imu_cal_reset(&cal);
    u64 t0 = cz_time_ms();
    bool done = false, cancel = false, quit = false;
    while (!done && !cancel) {
        cz_imu_sample_t s;
        if (cz_imu_read(&s) == 0 && s.has_mag) {
            float m[3] = { s.mx + off[0], s.my + off[1], s.mz + off[2] };   /* raw field */
            cz_imu_cal_add(&cal, m);
            for (int i = 0; i < 3; i++) {
                lo[i] = m[i] < lo[i] ? m[i] : lo[i];
                hi[i] = m[i] > hi[i] ? m[i] : hi[i];
            }
        }
        u64 el = cz_time_ms() - t0;
        int cover = 100;
        for (int i = 0; i < 3; i++) {
            int c = hi[i] > lo[i] ? (int)((hi[i] - lo[i]) / 60.0f * 100.0f) : 0;   /* ~2 x Earth field */
            cover = c < cover ? c : cover;
        }
        cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, AK_FOOTER_Y - CZ_UI_APP_Y, t->bg);
        cz_gfx_text_center(CZ_UI_APP_Y + 20, "Calibrating compass", &cz_font_8x16, t->fg, t->bg);
        cz_gfx_text_center(CZ_UI_APP_Y + 46, "Turn the device slowly in every direction:", &cz_font_6x8, t->dim,
                           t->bg);
        cz_gfx_text_center(CZ_UI_APP_Y + 58, "face up, face down, on every edge.", &cz_font_6x8, t->dim, t->bg);
        ak_draw_meter(40, CZ_UI_APP_Y + 80, 240, 10, cover > 100 ? 100 : cover, t->accent, t->panel);
        char l[32];
        snprintf(l, sizeof(l), "%u s", (unsigned)((20000 - (el < 20000 ? el : 20000)) / 1000));
        cz_gfx_text_center(CZ_UI_APP_Y + 98, l, &cz_font_6x8, t->dim, t->bg);
        ak_draw_footer("Esc cancel");
        cz_gfx_present();
        if (cover >= 100 && el > 3000)
            done = true;
        if (el >= 20000)
            break;
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, 40);
        if (type == CZ_UI_EV_QUIT)
            cancel = quit = true;
        if (ak_key_down(&ev) && ak_key_is_back(&ev.key))
            cancel = true;
        cz_pm_activity();
    }
    if (cancel)
        return quit;
    if (!done) {
        ak_message("Compass", "Not enough movement: the offset was not changed. Try again and turn the device "
                              "through every direction.");
        return false;
    }
    float n[3], field = 0.0f;
    if (cz_imu_cal_solve(&cal, n, &field) < 0 || field < 15.0f || field > 100.0f) {
        ak_message("Compass", "The readings did not fit together: the offset was not changed. Keep away from "
                              "magnets and steel, and try again.");
        return false;
    }
    cz_imu_set_mag_offset(n, true);
    cz_settings_save();
    ak_toast("Compass calibrated");
    return false;
}

/* ---- main ---------------------------------------------------------------------------- */
static void level_main(void *arg)
{
    (void)arg;
    memset(&st, 0, sizeof(st));
    st.hdg = -1;
    if (!imu_available()) {
        message("No motion sensor", "This device has no IMU", "(the Cardputer Zero Lite has none).");
        for (;;) {
            cz_ui_event_t ev;
            int type = cz_ui_get_event(&ev, -1);
            if (type == CZ_UI_EV_QUIT || (ak_key_down(&ev) && ak_key_is_back(&ev.key)))
                return;
            if (type == CZ_UI_EV_REDRAW)
                message("No motion sensor", "This device has no IMU", "(the Cardputer Zero Lite has none).");
        }
    }
    draw(true);
    cz_gfx_text_center(CZ_UI_APP_Y + 60, "Starting the motion sensor...", &cz_font_6x8, T()->dim, T()->bg);
    cz_gfx_present();
    int r = cz_imu_open();                      /* hardware: ~1 s the first time after boot */
    if (r < 0) {
        char l[64];
        snprintf(l, sizeof(l), "%s", r == -CZ_ENOENT ? "BMI270 configuration missing on the card"
                                                     : strerror(r));
        message("Motion sensor error", l, r == -CZ_ENOENT ? "(tools/fetch_firmware.py, see docs/USAGE.md)" : NULL);
        for (;;) {
            cz_ui_event_t ev;
            int type = cz_ui_get_event(&ev, -1);
            if (type == CZ_UI_EV_QUIT || (ak_key_down(&ev) && ak_key_is_back(&ev.key)))
                return;
        }
    }
    st.open = true;
    sample();
    draw(true);
    cz_ui_set_tick(TICK_MS);
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT)
            break;
        if (type == CZ_UI_EV_TICK) {
            sample();
            draw(false);
            continue;
        }
        if (type == CZ_UI_EV_REDRAW) {
            draw(true);
            continue;
        }
        if (!ak_key_down(&ev) || cz_key_is_modifier(ev.key.code))
            continue;
        const cz_key_event_t *k = &ev.key;
        if (ak_key_is_back(k))
            break;
        if (k->code == CZ_KEY_TAB || k->code == CZ_KEY_RIGHT) {
            st.view = (st.view + 1) % V_COUNT;
            draw(true);
        } else if (k->code == CZ_KEY_LEFT) {
            st.view = (st.view + V_COUNT - 1) % V_COUNT;
            draw(true);
        } else if (st.view == V_LEVEL && k->code == CZ_KEY_ENTER) {
            float p, rr;
            st.zero_p = st.zero_r = 0;
            tilt(&p, &rr);
            st.zero_p = p;
            st.zero_r = rr;
            ak_toast("Zero set");
            draw(true);
        } else if (st.view == V_LEVEL && (k->ch == 'r' || k->ch == 'R')) {
            st.zero_p = st.zero_r = 0;
            draw(true);
        } else if (st.view == V_COMPASS && k->code == CZ_KEY_ENTER && st.s.has_mag) {
            cz_ui_set_tick(0);
            if (calibrate())
                break;
            cz_ui_set_tick(TICK_MS);
            draw(true);
        }
    }
    cz_ui_set_tick(0);
    cz_imu_close();
    st.open = false;
}

CZ_APP(level, .title = "Level", .glyph = 'L', .color = CZ_RGB(40, 150, 110), .main = level_main, .order = 36,
       .available = imu_available);
