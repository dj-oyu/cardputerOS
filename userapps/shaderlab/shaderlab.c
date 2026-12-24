/* Shader Lab: programmable shaders on the CPU, with ShapoGFX's 3D renderer.
 * The frame is cut into bands and rendered by the worker pool on all cores
 * (Enter: one core, to compare).  Drawing is in lab.cpp.
 *
 * Shell: shaderlab [open | bench [FRAMES] | show SHADER MODEL]              */
#include "lab.h"

#include <cz/gfx.h>
#include <cz/hal.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/pool.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(LAB_W == CZ_LCD_WIDTH && LAB_H == CZ_UI_APP_H, "the renderer draws the whole app area");
_Static_assert(LAB_CTXS == CZ_POOL_CORES, "one render context per core");

#define BANDS     20                    /* units per frame: small enough to balance the load */
#define FRAME_MS  16

static struct {
    lab_scene_t scene;
    int  cores;
    bool paused, hud;
} ui = { .cores = CZ_POOL_CORES, .hud = true };

typedef struct {
    lab_t *lab;
    u16   *pixels;
} job_t;

static void band_unit(void *ctx, int i)
{
    const job_t *j = ctx;
    const int y0 = LAB_H * i / BANDS, y1 = LAB_H * (i + 1) / BANDS;
    lab_render(j->lab, cz_pool_core(), y0, y1 - y0, j->pixels);
}

/* Returns the time in us, or a negative error */
static int render(lab_t *lab, const lab_scene_t *scene, int cores, u16 *pixels, lab_stats_t *st)
{
    job_t job = { lab, pixels };
    const cz_pool_spec_t spec = { .unit = band_unit, .ctx = &job, .n = BANDS, .cores = cores };
    const u64 t0 = cz_time_us();
    lab_begin(lab, scene);
    const int r = cz_pool_run(&spec);
    lab_end(lab, st);
    return r < 0 ? r : (int)(cz_time_us() - t0);
}

static void draw_hud(int us, int fps10)
{
    char line[64];
    const int y = CZ_LCD_HEIGHT - 11;
    snprintf(line, sizeof(line), "%s %s", lab_shader_name(ui.scene.shader), lab_model_name(ui.scene.model));
    const int w = cz_gfx_text_width(line, &cz_font_8x16);
    cz_gfx_fill_rect_alpha(0, CZ_UI_APP_Y, w + 10, 18, CZ_BLACK, 140);
    cz_gfx_text(5, CZ_UI_APP_Y + 1, line, &cz_font_8x16, CZ_WHITE, CZ_WHITE);
    snprintf(line, sizeof(line), "%d core%s %d.%d ms %d.%d fps", ui.cores, ui.cores > 1 ? "s" : "", us / 1000,
             us / 100 % 10, fps10 / 10, fps10 % 10);
    const int x = CZ_LCD_WIDTH - cz_gfx_text_width(line, &cz_font_6x8) - 5;
    cz_gfx_fill_rect_alpha(x - 5, CZ_UI_APP_Y, CZ_LCD_WIDTH - x + 5, 12, CZ_BLACK, 140);
    cz_gfx_text(x, CZ_UI_APP_Y + 2, line, &cz_font_6x8, CZ_WHITE, CZ_WHITE);
    cz_gfx_fill_rect_alpha(0, y, CZ_LCD_WIDTH, 11, CZ_BLACK, 140);
    cz_gfx_text(5, y + 2, "L/R shader U/D model Ent cores Spc pause H hide", &cz_font_6x8, CZ_WHITE, CZ_WHITE);
}

static bool handle_key(int code)
{
    lab_scene_t *s = &ui.scene;
    switch (code) {
    case CZ_KEY_ESC:   return false;
    case CZ_KEY_RIGHT: s->shader = (s->shader + 1) % LAB_SHADERS; break;
    case CZ_KEY_LEFT:  s->shader = (s->shader + LAB_SHADERS - 1) % LAB_SHADERS; break;
    case CZ_KEY_DOWN:  s->model = (s->model + 1) % LAB_MODELS; break;
    case CZ_KEY_UP:    s->model = (s->model + LAB_MODELS - 1) % LAB_MODELS; break;
    case CZ_KEY_ENTER: ui.cores = ui.cores == 1 ? CZ_POOL_CORES : 1; break;
    case CZ_KEY_SPACE: ui.paused = !ui.paused; break;
    case CZ_KEY_H:     ui.hud = !ui.hud; break;
    default: break;
    }
    return true;
}

static void shaderlab_main(void *arg)
{
    void *mem = cz_malloc(lab_size());
    if (!mem) {
        cz_ui_message("Shader Lab", "Not enough memory");
        return;
    }
    lab_t *lab = lab_init(mem);
    u64 last = cz_time_us();
    int fps10 = 0;
    for (;;) {
        const u64 t0 = cz_time_us();
        const int dt = (int)CZ_MIN(t0 - last, (u64)100000);
        last = t0;
        if (!ui.paused) {
            ui.scene.time += (float)dt * 1e-6f;
            ui.scene.angle += (float)dt * 0.6e-6f;
            if (ui.scene.angle > 6.2831853f)
                ui.scene.angle -= 6.2831853f;
            if (ui.scene.time > 3600.0f)
                ui.scene.time = 0.0f;
            if (dt > 0)
                fps10 += (10000000 / dt - fps10) / 8;
        }
        const cz_rect_t area = cz_rect_xywh(0, CZ_UI_APP_Y, LAB_W, LAB_H);
        lab_stats_t st;
        const int us = render(lab, &ui.scene, ui.cores, cz_gfx()->fb + CZ_UI_APP_Y * CZ_LCD_WIDTH, &st);
        cz_gfx_invalidate(&area);
        if (ui.hud)
            draw_hud(us < 0 ? 0 : us, fps10);
        cz_gfx_present();

        /* paused or dark: sleep until a key or the redraw after waking up */
        cz_ui_event_t ev;
        const int spent = (int)((cz_time_us() - t0) / 1000);
        const int wait = ui.paused || !cz_display_is_on() ? -1 : CZ_MAX(1, FRAME_MS - spent);
        int t = cz_ui_get_event(&ev, wait);
        while (wait < 0 && t != CZ_UI_EV_QUIT && t != CZ_UI_EV_REDRAW && !(t == CZ_UI_EV_KEY && cz_ui_key_down(&ev)))
            t = cz_ui_get_event(&ev, -1);
        if (t == CZ_UI_EV_QUIT || (t == CZ_UI_EV_KEY && cz_ui_key_down(&ev) && !handle_key(ev.key.code)))
            break;
        if (wait < 0)
            last = cz_time_us();
    }
    cz_free(mem);
}
CZ_APP(shaderlab, .title = "Shader Lab", .main = shaderlab_main, .glyph = 'S', .color = CZ_RGB(230, 90, 60),
       .order = 36);

/* ---- shell ------------------------------------------------------------------- */
static u32 hash_pixels(const u16 *p)
{
    u32 h = 2166136261u;
    for (int i = 0; i < LAB_W * LAB_H; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

/* Every shader on one core and on all, off screen; the pictures must be equal */
static int bench(cz_tty_t *tty, int frames)
{
    void *mem = cz_malloc(lab_size());
    u16 *pix = cz_malloc(LAB_W * LAB_H * sizeof(u16));
    int bad = 0;
    if (!mem || !pix) {
        cz_tty_printf(tty, "shaderlab: not enough memory\n");
        bad = 1;
        goto out;
    }
    lab_t *lab = lab_init(mem);
    for (int s = 0; s < LAB_SHADERS; s++) {
        u32 us[2] = { 0, 0 }, sum[2] = { 0, 0 };
        lab_stats_t st = { 0, 0 };
        int dropped = 0;
        for (int k = 0; k < 2; k++) {
            for (int i = 0; i < frames; i++) {
                const lab_scene_t sc = { .shader = s, .model = i % LAB_MODELS, .time = (float)i * 0.3f,
                                         .angle = (float)i * 0.4f };
                memset(pix, 0, LAB_W * LAB_H * sizeof(u16));
                const int r = render(lab, &sc, k ? CZ_POOL_CORES : 1, pix, &st);
                if (r < 0) {
                    cz_tty_printf(tty, "shaderlab: worker pool error %d\n", r);
                    bad = 1;
                    goto out;
                }
                us[k] += (u32)r;
                sum[k] = sum[k] * 31u + hash_pixels(pix);
                dropped += st.dropped;
                cz_yield();
            }
            us[k] /= (u32)frames;
        }
        const bool ok = sum[0] == sum[1] && !dropped;
        const u32 ratio = us[1] ? us[0] * 100u / us[1] : 0;
        bad |= !ok;
        cz_tty_printf(tty, "%-9s 1 core %3u.%02u ms   %d cores %3u.%02u ms   x%u.%02u   %s\n", lab_shader_name(s),
                      us[0] / 1000, us[0] / 10 % 100, CZ_POOL_CORES, us[1] / 1000, us[1] / 10 % 100, ratio / 100,
                      ratio % 100, ok ? "same picture" : (dropped ? "DROPPED" : "PICTURES DIFFER"));
    }
out:
    cz_free(pix);
    cz_free(mem);
    return bad;
}

static int cmd_shaderlab(cz_tty_t *tty, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "open";
    if (!strcmp(sub, "open"))
        return cz_app_launch("shaderlab", NULL) == 0 ? 0 : 1;
    if (!strcmp(sub, "bench"))
        return bench(tty, argc > 2 ? CZ_MAX(1, CZ_MIN(300, atoi(argv[2]))) : 12);
    if (!strcmp(sub, "show") && argc > 3) {
        const int s = atoi(argv[2]) - 1, m = atoi(argv[3]) - 1;
        if (s >= 0 && s < LAB_SHADERS && m >= 0 && m < LAB_MODELS) {
            ui.scene.shader = s;
            ui.scene.model = m;
            return cz_app_launch("shaderlab", NULL) == 0 ? 0 : 1;
        }
    }
    cz_tty_printf(tty, "usage: shaderlab [open | bench [FRAMES] | show SHADER(1-%d) MODEL(1-%d)]\n", LAB_SHADERS,
                  LAB_MODELS);
    return 2;
}
CZ_SHELL_CMD(shaderlab, "shaderlab [open | bench [FRAMES] | show SHADER MODEL] - programmable shaders on the CPU",
             cmd_shaderlab);
