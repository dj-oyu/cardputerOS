/* apps/v3d_bench/v3d_bench.c — VideoCore IV V3D + TinyGL Option A 3D Test & Benchmark App.
 *
 * All 3D geometry is rasterized on the BCM2710A1 VideoCore IV V3D hardware (12 QPUs)
 * through the TinyGL Option A OpenGL 1.x frontend; ShapoGFX is used only for the
 * 2D telemetry HUD overlay. */
#include <cz/gl.h>
#include <cz/v3d.h>
#include <cz/shapo.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/tty.h>
#include <cz/kernel.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define BENCH_W      CZ_LCD_WIDTH
#define BENCH_H      CZ_UI_APP_H
#define BENCH_SCENES 4
#define BENCH_FRAMES 30
#define PI_F         3.14159265f

typedef struct {
    const char *name;
    u32  tris;
    u32  fps_x10;
    u32  gpu_us;
    u32  ktris_s;
    bool valid;
} bench_res_t;

static const float k_cube_v[8][3] = {
    { -1, -1, -1 }, {  1, -1, -1 }, {  1,  1, -1 }, { -1,  1, -1 },
    { -1, -1,  1 }, {  1, -1,  1 }, {  1,  1,  1 }, { -1,  1,  1 },
};
static const u8 k_cube_f[6][4] = {
    { 4, 5, 6, 7 }, { 1, 0, 3, 2 }, { 0, 4, 7, 3 },
    { 5, 1, 2, 6 }, { 3, 7, 6, 2 }, { 0, 1, 5, 4 },
};
static const float k_cube_n[6][3] = {
    {  0,  0,  1 }, {  0,  0, -1 }, { -1,  0,  0 },
    {  1,  0,  0 }, {  0,  1,  0 }, {  0, -1,  0 },
};
static const float k_cube_c[6][3] = {
    { 0.95f, 0.25f, 0.30f }, { 0.20f, 0.90f, 0.35f }, { 0.25f, 0.45f, 0.98f },
    { 0.98f, 0.85f, 0.20f }, { 0.92f, 0.25f, 0.90f }, { 0.20f, 0.90f, 0.92f },
};
static const char *const k_scene_name[BENCH_SCENES] = {
    "1:Lit Cube", "2:3x3 Grid", "3:Torus", "4:Stress Torus"
};

/* ---- 3D scene geometry emitters (TinyGL Option A -> V3D HW) --------------- */
static void emit_cube(float scale)
{
    for (int f = 0; f < 6; f++) {
        glNormal3f(k_cube_n[f][0], k_cube_n[f][1], k_cube_n[f][2]);
        glColor3f(k_cube_c[f][0], k_cube_c[f][1], k_cube_c[f][2]);
        const u8 *q = k_cube_f[f];
        glBegin(GL_TRIANGLES);
        glVertex3f(k_cube_v[q[0]][0] * scale, k_cube_v[q[0]][1] * scale, k_cube_v[q[0]][2] * scale);
        glVertex3f(k_cube_v[q[1]][0] * scale, k_cube_v[q[1]][1] * scale, k_cube_v[q[1]][2] * scale);
        glVertex3f(k_cube_v[q[2]][0] * scale, k_cube_v[q[2]][1] * scale, k_cube_v[q[2]][2] * scale);
        glEnd();
        glBegin(GL_TRIANGLES);
        glVertex3f(k_cube_v[q[0]][0] * scale, k_cube_v[q[0]][1] * scale, k_cube_v[q[0]][2] * scale);
        glVertex3f(k_cube_v[q[2]][0] * scale, k_cube_v[q[2]][1] * scale, k_cube_v[q[2]][2] * scale);
        glVertex3f(k_cube_v[q[3]][0] * scale, k_cube_v[q[3]][1] * scale, k_cube_v[q[3]][2] * scale);
        glEnd();
    }
}

static void torus_pt(float u, float v, float R, float r, float p[3], float n[3], float c[3])
{
    const float cu = cosf(u), su = sinf(u);
    const float cv = cosf(v), sv = sinf(v);
    n[0] = cv * cu;
    n[1] = sv;
    n[2] = cv * su;
    p[0] = (R + r * cv) * cu;
    p[1] = r * sv;
    p[2] = (R + r * cv) * su;
    c[0] = 0.55f + 0.45f * cu;
    c[1] = 0.55f + 0.45f * sv;
    c[2] = 0.55f + 0.45f * su;
}

static void emit_torus(int seg_u, int seg_v, float R, float r)
{
    const float du = 2.0f * PI_F / (float)seg_u;
    const float dv = 2.0f * PI_F / (float)seg_v;
    for (int iu = 0; iu < seg_u; iu++) {
        const float u0 = (float)iu * du, u1 = (float)(iu + 1) * du;
        for (int iv = 0; iv < seg_v; iv++) {
            const float v0 = (float)iv * dv, v1 = (float)(iv + 1) * dv;
            float p[4][3], n[4][3], c[4][3];
            torus_pt(u0, v0, R, r, p[0], n[0], c[0]);
            torus_pt(u1, v0, R, r, p[1], n[1], c[1]);
            torus_pt(u1, v1, R, r, p[2], n[2], c[2]);
            torus_pt(u0, v1, R, r, p[3], n[3], c[3]);
            static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
            glBegin(GL_TRIANGLES);
            for (int k = 0; k < 6; k++) {
                int j = idx[k];
                glNormal3f(n[j][0], n[j][1], n[j][2]);
                glColor3f(c[j][0], c[j][1], c[j][2]);
                glVertex3f(p[j][0], p[j][1], p[j][2]);
            }
            glEnd();
        }
    }
}

static void setup_scene_frame(cz_gl_ctx_t *ctx, int scene, float angle, float dist)
{
    cz_gl_begin_frame(ctx);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -dist);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const float amb[3] = { 0.28f, 0.28f, 0.32f };
    const float dif[3] = { 0.85f, 0.85f, 0.85f };
    const float dir[4] = { -0.4f, -0.7f, -0.6f, 0.0f };
    glLightfv(GL_LIGHT0, GL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    glClearColor(0.04f, 0.06f, 0.11f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    if (scene == 0) {
        glRotatef(angle, 0.35f, 1.0f, 0.25f);
        emit_cube(1.05f);
    } else if (scene == 1) {
        glRotatef(angle * 0.4f, 0.25f, 1.0f, 0.0f);
        for (int gy = -1; gy <= 1; gy++) {
            for (int gx = -1; gx <= 1; gx++) {
                glPushMatrix();
                glTranslatef((float)gx * 1.45f, (float)gy * 1.15f, 0.0f);
                glRotatef(angle + (float)(gx * 37 + gy * 53), 0.6f, 1.0f, 0.3f);
                emit_cube(0.42f);
                glPopMatrix();
            }
        }
    } else if (scene == 2) {
        glRotatef(angle, 0.55f, 1.0f, 0.2f);
        emit_torus(16, 9, 1.15f, 0.45f);
    } else {
        glRotatef(angle, 0.45f, 1.0f, 0.3f);
        emit_torus(24, 14, 1.20f, 0.44f);
    }
}

static cz_gl_ctx_t *bench_create_ctx(void)
{
    cz_gl_ctx_t *ctx = cz_gl_create(BENCH_W, BENCH_H);
    if (!ctx)
        return NULL;
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    const float asp = (float)BENCH_H / (float)BENCH_W;
    glFrustum(-0.55f, 0.55f, -0.55f * asp, 0.55f * asp, 0.5f, 24.0f);
    glViewport(0, 0, BENCH_W, BENCH_H);
    return ctx;
}

/* ---- Timed benchmark runner (used by both GUI 'B' and shell `v3dbench run`) */
static bool run_timed_scene(cz_gl_ctx_t *ctx, int scene, bench_res_t *out)
{
    memset(out, 0, sizeof(*out));
    out->name = k_scene_name[scene];
    const float dist = (scene == 1) ? 5.2f : 3.9f;
    u64 sum_gpu = 0;
    u32 tris = 0;
    const u64 t0 = cz_time_us();
    for (int i = 0; i < BENCH_FRAMES; i++) {
        setup_scene_frame(ctx, scene, (float)i * 6.0f, dist);
        const int r = cz_gl_end_frame(ctx, NULL);
        if (r < 0)
            return false;
        tris = cz_gl_triangles_last(ctx);
        cz_v3d_stats_t st;
        if (cz_v3d_last_stats(&st))
            sum_gpu += st.us;
    }
    const u64 dt = cz_time_us() - t0;
    const u64 safe_dt = dt > 0u ? dt : 1u;
    out->tris = tris;
    out->gpu_us = (u32)(sum_gpu / BENCH_FRAMES);
    out->fps_x10 = (u32)(((u64)BENCH_FRAMES * 10000000ULL) / safe_dt);
    out->ktris_s = (u32)(((u64)tris * (u64)BENCH_FRAMES * 1000ULL) / safe_dt);
    out->valid = true;
    return true;
}

/* ---- ShapoGFX 2D HUD overlays -------------------------------------------- */
static void draw_live_hud(const u16 *fb, int scene, u32 tris, u32 gpu_us,
                          u32 fps_x10, bool show_hud)
{
    cz_shapo_t *s = cz_shapo_screen();
    if (!s)
        return;
    const int y0 = CZ_UI_APP_Y;
    cz_shapo_blit(s, 0, y0, fb, BENCH_W, BENCH_H, NULL);
    if (show_hud) {
        const cz_v3d_info_t *inf = cz_v3d_get_info();
        cz_shapo_fill_rect(s, 0, y0, BENCH_W, 15, CZ_BLACK, 175);
        char top[80];
        snprintf(top, sizeof(top), "%s  %u.%u fps  GPU:%u.%ums  %utri (%uQPU)",
                 k_scene_name[scene], fps_x10 / 10u, fps_x10 % 10u,
                 gpu_us / 1000u, (gpu_us % 1000u) / 100u, tris,
                 inf ? inf->qpus_total : 0u);
        cz_shapo_text(s, 5, y0 + 2, top, CZ_SHAPO_FONT_SMALL, CZ_RGB(140, 240, 180), NULL);

        cz_shapo_fill_rect(s, 0, y0 + BENCH_H - 14, BENCH_W, 14, CZ_RGB(18, 24, 38), 210);
        cz_shapo_text(s, 6, y0 + BENCH_H - 12,
                      "L/R:scene  U/D:zoom  B:bench  Spc:HUD  Esc:exit",
                      CZ_SHAPO_FONT_SMALL, CZ_RGB(220, 230, 245), NULL);
    }
    cz_ui_set_title("V3D 3D Bench (HW)");
    cz_gfx_present();
}

static void draw_scorecard(const bench_res_t res[BENCH_SCENES])
{
    cz_shapo_t *s = cz_shapo_screen();
    if (!s)
        return;
    const int y0 = CZ_UI_APP_Y;
    cz_shapo_fill_rect(s, 0, y0, BENCH_W, BENCH_H, CZ_RGB(12, 16, 28), 255);
    cz_shapo_text(s, 10, y0 + 6, "VideoCore IV V3D + TinyGL Benchmark (30f)",
                  CZ_SHAPO_FONT_SMALL, CZ_RGB(120, 220, 255), NULL);
    for (int i = 0; i < BENCH_SCENES; i++) {
        const int ry = y0 + 26 + i * 26;
        cz_shapo_fill_round_rect(s, 8, ry, 304, 22, 5, CZ_RGB(24, 32, 50), 255);
        char line[72];
        if (res[i].valid) {
            snprintf(line, sizeof(line), "%-14s %3utri %3u.%ufps %u.%ums %uKt/s",
                     res[i].name, res[i].tris,
                     res[i].fps_x10 / 10u, res[i].fps_x10 % 10u,
                     res[i].gpu_us / 1000u, (res[i].gpu_us % 1000u) / 100u,
                     res[i].ktris_s);
        } else {
            snprintf(line, sizeof(line), "%-14s FAILED", res[i].name);
        }
        cz_shapo_text(s, 14, ry + 5, line, CZ_SHAPO_FONT_SMALL, CZ_WHITE, NULL);
    }
    cz_shapo_fill_rect(s, 0, y0 + BENCH_H - 14, BENCH_W, 14, CZ_RGB(18, 24, 38), 255);
    cz_shapo_text(s, 12, y0 + BENCH_H - 12, "B:rerun   Any key:live view   Esc:exit",
                  CZ_SHAPO_FONT_SMALL, CZ_RGB(220, 230, 245), NULL);
    cz_ui_set_title("V3D Benchmark Results");
    cz_gfx_present();
}

static void show_no_v3d_screen(void)
{
    cz_shapo_t *s = cz_shapo_screen();
    if (!s)
        return;
    const int y0 = CZ_UI_APP_Y;
    cz_shapo_fill_rect(s, 0, y0, BENCH_W, BENCH_H, CZ_RGB(14, 18, 28), 255);
    cz_shapo_text(s, 28, y0 + 54, "No VideoCore IV V3D hardware",
                  CZ_SHAPO_FONT_UI, CZ_RGB(255, 160, 120), NULL);
    cz_shapo_text(s, 28, y0 + 78, "Requires real BCM2710A1 (QEMU has no V3D)",
                  CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    cz_shapo_text(s, 28, y0 + 138, "Esc: back to Home",
                  CZ_SHAPO_FONT_SMALL, CZ_RGB(220, 230, 245), NULL);
    cz_ui_set_title("V3D 3D Bench");
    cz_gfx_present();
}

typedef struct {
    int   scene;
    float angle;
    float dist;
    bool  show_hud;
    bool  show_score;
    u32   fps_x10;
    bench_res_t res[BENCH_SCENES];
} bench_ui_t;

static bool bench_handle_key(cz_gl_ctx_t *ctx, bench_ui_t *ui, u32 k)
{
    if (k == CZ_KEY_ESC) return false;
    if (ui->show_score && k != CZ_KEY_B) { ui->show_score = false; return true; }
    if (k == CZ_KEY_RIGHT) {
        ui->scene = (ui->scene + 1) % BENCH_SCENES;
        ui->dist = (ui->scene == 1) ? 5.2f : 3.9f;
    } else if (k == CZ_KEY_LEFT) {
        ui->scene = (ui->scene + BENCH_SCENES - 1) % BENCH_SCENES;
        ui->dist = (ui->scene == 1) ? 5.2f : 3.9f;
    } else if (k == CZ_KEY_UP) {
        ui->dist = ui->dist > 2.55f ? ui->dist - 0.35f : 2.2f;
    } else if (k == CZ_KEY_DOWN) {
        ui->dist = ui->dist < 8.65f ? ui->dist + 0.35f : 9.0f;
    } else if (k == CZ_KEY_SPACE) {
        ui->show_hud = !ui->show_hud;
    } else if (k == CZ_KEY_B) {
        for (int i = 0; i < BENCH_SCENES; i++)
            run_timed_scene(ctx, i, &ui->res[i]);
        ui->show_score = true;
        draw_scorecard(ui->res);
    }
    return true;
}

/* ---- GUI app entry ------------------------------------------------------- */
static void v3dbench_main(void *arg)
{
    (void)arg;
    if (cz_v3d_init() < 0) {
        show_no_v3d_screen();
        while (!cz_ui_should_quit()) {
            cz_ui_event_t ev;
            int t = cz_ui_get_event(&ev, 100);
            if (t == CZ_UI_EV_QUIT) break;
            if (t == CZ_UI_EV_KEY && ev.key.action != CZ_KEY_RELEASED && ev.key.code == CZ_KEY_ESC)
                break;
        }
        return;
    }
    cz_gl_ctx_t *ctx = bench_create_ctx();
    if (!ctx) return;

    bench_ui_t ui;
    memset(&ui, 0, sizeof(ui));
    ui.angle = 25.0f;
    ui.dist = 3.9f;
    ui.show_hud = true;

    while (!cz_ui_should_quit()) {
        if (!ui.show_score) {
            const u64 t0 = cz_time_us();
            setup_scene_frame(ctx, ui.scene, ui.angle, ui.dist);
            (void)cz_gl_end_frame(ctx, NULL);
            cz_v3d_stats_t st = {0};
            (void)cz_v3d_last_stats(&st);
            draw_live_hud(cz_gl_output(ctx), ui.scene, cz_gl_triangles_last(ctx),
                          (u32)st.us, ui.fps_x10, ui.show_hud);
            const u64 dt = cz_time_us() - t0;
            if (dt > 0u) ui.fps_x10 = (u32)(10000000ULL / dt);
            ui.angle += 2.8f;
            if (ui.angle >= 360.0f) ui.angle -= 360.0f;
        }
        cz_ui_event_t ev;
        const int t = cz_ui_get_event(&ev, ui.show_score ? 100 : 1);
        if (t == CZ_UI_EV_QUIT) break;
        if (t == CZ_UI_EV_KEY && ev.key.action != CZ_KEY_RELEASED) {
            if (!bench_handle_key(ctx, &ui, ev.key.code)) break;
        }
    }
    cz_gl_destroy(ctx);
}

CZ_APP(v3dbench, .title = "V3D 3D Bench", .main = v3dbench_main, .glyph = '3',
       .color = CZ_RGB(120, 90, 255), .order = 35);

/* ---- Shell command: `v3dbench [open | run]` ------------------------------ */
static int cmd_v3dbench(cz_tty_t *tty, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "open";
    if (strcmp(sub, "open") == 0)
        return cz_app_launch("v3dbench", NULL) == 0 ? 0 : 1;
    if (strcmp(sub, "run") == 0) {
        if (cz_v3d_init() < 0) {
            cz_tty_printf(tty, "v3dbench: no V3D hardware\n");
            return 1;
        }
        cz_gl_ctx_t *ctx = bench_create_ctx();
        if (!ctx) return 1;
        bench_res_t res[BENCH_SCENES];
        for (int i = 0; i < BENCH_SCENES; i++) {
            run_timed_scene(ctx, i, &res[i]);
            cz_tty_printf(tty, "  %-15s tris=%3u  fps=%3u.%u  gpu=%u.%ums  %u Ktris/s\n",
                          res[i].name, res[i].tris,
                          res[i].fps_x10 / 10u, res[i].fps_x10 % 10u,
                          res[i].gpu_us / 1000u, (res[i].gpu_us % 1000u) / 100u,
                          res[i].ktris_s);
        }
        draw_scorecard(res);
        cz_gl_destroy(ctx);
        return 0;
    }
    cz_tty_printf(tty, "usage: v3dbench [open | run]\n");
    return 2;
}

CZ_SHELL_CMD(v3dbench, "v3dbench [open | run] - VideoCore IV V3D + TinyGL 3D benchmark", cmd_v3dbench);
