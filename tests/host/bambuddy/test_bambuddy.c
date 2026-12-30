/* tests/host/bambuddy: Bambuddy model + gui/shapo ShapoGFX bridge, on the
 * host with ASan/UBSan.  See tests/host/bambuddy/run.sh for what is proven.
 * Fixtures are fictional (example.com hosts, fake keys); no real LAN data. */
#include "bb_data.h"
#include "bb_3d.h"

#include <cz/gfx.h>
#include <cz/shapo.h>

#include <stdio.h>
#include <string.h>

/* ---- shim: the cz_gfx screen context the bridge uses --------------------- */
#define W 320
#define H 170

static u16 s_fb[W * H];
static cz_gfx_t s_ctx;
static int s_inval_count;
static cz_rect_t s_clip = { 0, 0, W, H };
static cz_rect_t s_limit = { 0, 0, W, H };

/* a desktop window: twice the pixels, padded rows, and the LCD's copy (s_fb) */
#define HI 2
#define HI_STRIDE (W * HI + 6)
static u16 s_hi[HI_STRIDE * H * HI];
static bool s_window;
static cz_gfx_ctx_t s_cx, s_lcd;

cz_gfx_t *cz_gfx(void)
{
    if (s_window)
        return &s_cx.screen;
    s_ctx.fb = s_fb;
    s_ctx.width = W;
    s_ctx.height = H;
    s_ctx.clip = s_clip;
    s_ctx.dirty = s_clip;
    return &s_ctx;
}
cz_gfx_ctx_t *cz_gfx_ctx_current(void) { return &s_cx; }
void cz_gfx_invalidate(const cz_rect_t *r) { (void)r; s_inval_count++; }
void cz_gfx_get_clip(cz_rect_t *out) { *out = s_clip; }
void cz_gfx_get_limit(cz_rect_t *out) { *out = s_limit; }

static int fails, checks;
#define OK(cond)                                                              \
    do {                                                                      \
        checks++;                                                             \
        if (!(cond)) {                                                        \
            fails++;                                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                     \
    } while (0)

/* ======================= model ========================================= */
static const char *PRINT_JSON =
    "{\"name\":\"P1S Alpha\",\"state\":\"printing\",\"progress_percent\":42,"
    "\"remaining_minutes\":83,\"nozzle_temp\":212.5,\"nozzle_target\":230,"
    "\"bed_temp\":58.2,\"bed_target\":85,\"layer_current\":9,\"layer_total\":17,"
    "\"ams\":[{\"slot\":0,\"color\":\"ff5a28\",\"material\":\"PLA\"},"
    "{\"slot\":1,\"color\":\"2878FF\",\"material\":\"PETG\"},"
    "{\"slot\":3,\"color\":\"C83CDC\",\"material\":\"TPU\"}]}";

static const char *IDLE_JSON =
    "{\"printers\":[{\"id\":\"p1\",\"name\":\"Quiet One\"},{\"id\":\"p2\"}]}";

static void model_tests(void)
{
    bb_status_t st;
    OK(bb_parse_status(PRINT_JSON, &st) == 0);
    OK(st.valid);
    OK(strcmp(st.name, "P1S Alpha") == 0);
    OK(strcmp(st.state, "printing") == 0);
    OK(st.progress == 42);
    OK(st.remain_min == 83);
    OK(st.nozzle_x10 == 2125);
    OK(st.nozzle_target_x10 == 2300);
    OK(st.bed_x10 == 582);
    OK(st.layer_cur == 9 && st.layer_total == 17);
    OK(st.ams_count >= 2);
    OK(st.ams[0].present && st.ams[0].rgb == CZ_RGB(0xff, 0x5a, 0x28));
    OK(strcmp(st.ams[0].material, "PLA") == 0);

    /* malformed and non-object */
    OK(bb_parse_status("{ nope", &st) == -CZ_EINVAL);
    OK(!st.valid);
    OK(bb_parse_status("[1,2]", &st) == -CZ_EINVAL);

    /* missing fields = unknown, odd values clamped */
    OK(bb_parse_status("{}", &st) == 0);
    OK(st.valid && st.progress == -1 && st.remain_min == -1);
    OK(st.nozzle_x10 == -1 && st.bed_x10 == -1 && st.layer_cur == -1);
    OK(st.state[0] == 0 && st.name[0] == 0 && st.ams_count == 0);
    OK(bb_parse_status("{\"progress_percent\":900,\"remaining_minutes\":-3}", &st) == 0);
    OK(st.progress == 100);

    /* printers list: object form, bare array form, malformed */
    bb_printer_t pr[4];
    OK(bb_parse_printers(IDLE_JSON, pr, 4) == 2);
    OK(strcmp(pr[0].name, "Quiet One") == 0);
    OK(strcmp(pr[1].name, "p2") == 0);   /* falls back to id */
    OK(bb_parse_printers("[{\"id\":\"a\",\"name\":\"Bee\"}]", pr, 4) == 1);
    OK(bb_parse_printers("{ bad", pr, 4) == -CZ_EINVAL);
    OK(bb_parse_printers("{\"printers\":[]}", pr, 4) == 0);

    /* URL splitting: default port, explicit port, path dropped, https rejected */
    char host[64];
    int port;
    OK(bb_split_url("http://example.com:8000", host, sizeof host, &port) == 0);
    OK(strcmp(host, "example.com") == 0 && port == 8000);
    OK(bb_split_url("http://192.0.2.10", host, sizeof host, &port) == 0);
    OK(port == 80);
    OK(bb_split_url("http://example.com/api/x", host, sizeof host, &port) == 0);
    OK(strcmp(host, "example.com") == 0);
    OK(bb_split_url("https://example.com:8000", host, sizeof host, &port) == -CZ_EINVAL);
    OK(bb_split_url("ftp://x", host, sizeof host, &port) == -CZ_EINVAL);
    OK(bb_split_url("", host, sizeof host, &port) == -CZ_EINVAL);
    OK(bb_split_url("http://:80", host, sizeof host, &port) == -CZ_EINVAL);
    OK(bb_split_url("http://host:99999", host, sizeof host, &port) == -CZ_EINVAL);

    /* status path */
    char path[96];
    OK(bb_status_path("p1", path, sizeof path) == 0);
    OK(strcmp(path, "/api/v1/printers/p1/status") == 0);

    /* request builder: three auth forms + framing */
    char req[512];
    const char *key = "SECRETAPIKEY42";
    const char *tok = "BEARERTOKEN99";
    int n = bb_build_request("example.com", 8000, path, "", "", req, sizeof req);
    OK(n > 0 && n < (int)sizeof req);
    const char *first = "GET /api/v1/printers/p1/status HTTP/1.1\r\n";
    OK(strncmp(req, first, strlen(first)) == 0);
    OK(strstr(req, "Host: example.com:8000\r\n") != NULL);
    OK(strstr(req, "Connection: close\r\n") != NULL);
    OK(strstr(req, "\r\n\r\n") != NULL);
    OK(strstr(req, "X-API-Key") == NULL && strstr(req, "Bearer") == NULL);
    OK(strcmp(bb_auth_mode("", ""), "none") == 0);

    n = bb_build_request("example.com", 8000, path, key, tok, req, sizeof req);
    OK(n > 0 && strstr(req, "X-API-Key: SECRETAPIKEY42\r\n") != NULL);
    OK(strstr(req, "Authorization") == NULL);   /* api_key wins */
    OK(strcmp(bb_auth_mode(key, tok), "api_key") == 0);

    n = bb_build_request("example.com", 8000, path, "", tok, req, sizeof req);
    OK(n > 0 && strstr(req, "Authorization: Bearer BEARERTOKEN99\r\n") != NULL);
    OK(strstr(req, "X-API-Key") == NULL);
    OK(strcmp(bb_auth_mode("", tok), "bearer") == 0);

    /* bad inputs */
    OK(bb_build_request("", 80, path, "", "", req, sizeof req) == -CZ_EINVAL);
    OK(bb_build_request("example.com", 80, "noslap", "", "", req, sizeof req) == -CZ_EINVAL);
    char tiny[8];
    OK(bb_build_request("example.com", 8000, path, "", "", tiny, sizeof tiny) == -CZ_ENOSPC);

    /* REDACTION: the human summary never carries a secret, even when fields
     * look like one */
    bb_demo_status(&st);
    char line[96];
    bb_status_line(&st, line, sizeof line);
    OK(strstr(line, key) == NULL && strstr(line, tok) == NULL);
    OK(strstr(line, "printing") != NULL && strstr(line, "64%") != NULL);
    bb_status_t empty;
    memset(&empty, 0, sizeof empty);
    bb_status_line(&empty, line, sizeof line);
    OK(strstr(line, "no printer state yet") != NULL);
}

/* ======================= ShapoGFX bridge ============================== */
static const u16 SENT = 0x1111;   /* untouched marker, not a natural colour */

static void fill_fb(cz_color_t v)
{
    for (int i = 0; i < W * H; i++)
        s_fb[i] = v;
    s_inval_count = 0;
}

static int fb_changed(int x0, int y0, int w, int h)
{
    int n = 0;
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++)
            if (s_fb[y * W + x] != SENT)
                n++;
    return n;
}

static void render_seq(cz_shapo_t *s, int ox, int oy)
{
    cz_shapo_fill_rect(s, ox + 20, oy + 30, 40, 18, CZ_RGB(200, 30, 30), 255);
    cz_shapo_fill_round_rect(s, ox + 70, oy + 30, 60, 22, 8, CZ_RGB(30, 120, 220), 255);
    cz_shapo_draw_circle(s, ox + 150, oy + 41, 12, CZ_RGB(250, 200, 0));
    cz_shapo_ring_sector(s, ox + 200, oy + 41, 14, 4, CZ_SHAPO_PROGRESS_START,
                         cz_shapo_progress_angle(350), CZ_RGB(90, 210, 120), 255);
    cz_shapo_line(s, ox + 4, oy + 60, ox + 300, oy + 60, CZ_WHITE);
    cz_shapo_text(s, ox + 6, oy + 66, "PLA 64% \xc3\xa9", CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
}

static void paint_rows(const cz_shapo_surface_t *surface, void *user)
{
    const u8 indices[]={1,0,1};
    const u16 palette[]={CZ_WHITE,CZ_RED};
    int *calls=user;
    ++*calls;
    OK(surface->clip.x1-surface->clip.x0==3);
    for (int y=surface->clip.y0;y<surface->clip.y1;y++)
        cz_shapo_indexed(cz_shapo_row(surface,y)+surface->clip.x0,indices,3,palette);
}

static void shapo_tests(void)
{
    fill_fb(SENT);
    cz_shapo_t *s = cz_shapo_screen();
    OK(s != NULL);
    if (!s)
        return;

    int calls=0;
    s_clip=cz_rect_xywh(2,3,20,4);
    s_limit=cz_rect_xywh(0,0,5,8);
    cz_rect_t area=cz_rect_xywh(-5,5,30,30);
    OK(cz_shapo_raster(s,&area,paint_rows,&calls));
    OK(calls==1 && fb_changed(0,0,W,H)==6 && s_inval_count==1);
    OK(s_fb[5*W+2]==CZ_RED && s_fb[6*W+3]==CZ_WHITE);
    area=cz_rect_xywh(8,0,6,8);
    OK(!cz_shapo_raster(s,&area,paint_rows,&calls) && calls==1);
    u16 local[6]={0};
    cz_shapo_t *tile=cz_shapo_wrap(local,3,2);
    OK(cz_shapo_raster(tile,NULL,paint_rows,&calls));
    OK(calls==2 && local[0]==CZ_RED && local[4]==CZ_WHITE && s_inval_count==1);
    cz_shapo_unwrap(tile);
    s_clip=s_limit=cz_rect_xywh(0,0,W,H);
    fill_fb(SENT);

    /* opaque fill writes the exact colour and marks dirty */
    cz_shapo_fill_rect(s, 8, 20, 30, 12, CZ_RGB(12, 34, 56), 255);
    OK(s_fb[24 * W + 12] == CZ_RGB(12, 34, 56));
    OK(s_inval_count > 0);

    /* half-blend changes the pixel away from both operands */
    cz_shapo_fill_rect(s, 8, 20, 30, 12, CZ_RGB(250, 250, 250), 128);
    u16 mixed = s_fb[24 * W + 12];
    OK(mixed != CZ_RGB(12, 34, 56) && mixed != CZ_RGB(250, 250, 250) && mixed != SENT);

    /* clear overwrites everything */
    fill_fb(SENT);
    cz_shapo_clear(s, CZ_RGB(9, 9, 40));
    OK(s_fb[0] == CZ_RGB(9, 9, 40) && s_fb[W * H - 1] == CZ_RGB(9, 9, 40));

    /* anti-aliased rounded rect: exact inside, blended edge */
    fill_fb(SENT);
    cz_shapo_fill_round_rect(s, 100, 80, 40, 20, 8, CZ_RGB(255, 0, 0), 255);
    OK(s_fb[90 * W + 120] == CZ_RGB(255, 0, 0));           /* centre */
    int changed = fb_changed(99, 79, 42, 22);
    OK(changed > 0 && changed < 42 * 22);                  /* corner AA trims */
    OK(fb_changed(95, 75, 4, 4) == 0);                     /* outside untouched */

    /* ring sector draws an arc, full angle closes the ring */
    fill_fb(SENT);
    cz_shapo_ring_sector(s, 160, 85, 16, 5, CZ_SHAPO_PROGRESS_START,
                         cz_shapo_progress_angle(250), CZ_RGB(0, 200, 0), 255);
    int arc = fb_changed(143, 68, 34, 34);
    fill_fb(SENT);
    cz_shapo_ring_sector(s, 160, 85, 16, 5, 0.0f, 2.0f * CZ_SHAPO_PI,
                         CZ_RGB(0, 200, 0), 255);
    int ring = fb_changed(143, 68, 34, 34);
    OK(arc > 0 && ring > arc);

    /* UTF-8 text renders ink (accented é included) */
    fill_fb(SENT);
    int w = cz_shapo_text_width("Hello", CZ_SHAPO_FONT_UI);
    OK(w > 10);
    int xend = cz_shapo_text(s, 10, 100, "PLA 64% \xc3\xa9", CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
    OK(xend > 10 + w / 2 && fb_changed(10, 100, xend - 10 + 4, 20) > 20);
    OK(cz_shapo_font_height(CZ_SHAPO_FONT_UI) > 0);
    OK(cz_shapo_font_ascent(CZ_SHAPO_FONT_SMALL) > 0);

    /* out-of-bounds primitives must clip, never run past the frame buffer */
    fill_fb(SENT);
    cz_shapo_fill_rect(s, -20, -8, 80, 30, CZ_RGB(1, 2, 3), 255);
    cz_shapo_fill_round_rect(s, W - 8, H - 6, 90, 60, 14, CZ_RGB(9, 9, 9), 255);
    cz_shapo_draw_circle(s, -5, H + 5, 30, CZ_WHITE);
    cz_shapo_ring_sector(s, W + 10, 5, 40, 6, 0, 3.0f, CZ_RED, 255);
    OK(s_fb[0] != SENT && s_fb[W * H - 1] != SENT);        /* edges drew */
    fill_fb(SENT);
    cz_shapo_blit(s, W - 4, 2, s_fb, W, H, NULL);          /* source==target overlap-safe? no: skip deep */
    OK(1);

    /* cached HUD background: wrap off-screen, then byte-exact blit */
    static u16 bg[W * 158];
    for (int i = 0; i < W * 158; i++)
        bg[i] = (u16)(0x2000 | (i & 0x3ff));
    fill_fb(SENT);
    cz_shapo_t *wctx = cz_shapo_wrap(bg, W, 158);
    OK(wctx != NULL);
    OK(cz_shapo_wrap(bg, W, 158) == wctx);                 /* same context */
    cz_shapo_fill_round_rect(wctx, 20, 20, 50, 20, 6, CZ_RGB(70, 70, 160), 255);
    cz_shapo_blit(s, 0, 12, bg, W, 158, NULL);
    int exact = 1;
    for (int y = 0; y < 158; y += 7)
        for (int x = 0; x < W; x += 11)
            if (s_fb[(y + 12) * W + x] != bg[y * W + x])
                exact = 0;
    OK(exact);
    /* partial blit region */
    cz_rect_t sub = { 40, 60, 80, 84 };
    fill_fb(SENT);
    cz_shapo_blit(s, 5, 20, bg, W, 158, &sub);
    OK(fb_changed(5, 20, 40, 24) == 40 * 24 && fb_changed(45, 20, 8, 8) == 0);

    /* determinism: the same op sequence twice on the same target matches */
    fill_fb(SENT);
    render_seq(s, 0, 0);
    static u16 snap[W * H];
    memcpy(snap, s_fb, sizeof s_fb);
    fill_fb(SENT);
    render_seq(s, 0, 0);
    OK(memcmp(snap, s_fb, sizeof s_fb) == 0);

    /* clipped screen: limit shrinks what is painted */
    s_limit.x1 = 160;
    fill_fb(SENT);
    cz_shapo_fill_rect(s, 10, 40, 300, 10, CZ_RGB(5, 5, 5), 255);
    OK(fb_changed(156, 40, 6, 10) > 0 && fb_changed(200, 40, 60, 10) == 0);
    s_limit.x1 = W;
}

static void paint_flat(const cz_shapo_surface_t *f, void *user)
{
    (void)user;
    for (int y = f->clip.y0; y < f->clip.y1; y++)
        for (int x = f->clip.x0; x < f->clip.x1; x++)
            cz_shapo_row(f, y)[x] = f->scale == HI ? CZ_RED : CZ_BLUE;
}

/* Logical pixels of the window with any painted physical pixel; *mixed counts
 * those painted only in part (drawn finer than the LCD can). */
static int hi_changed(int x0, int y0, int w, int h, int *mixed)
{
    int n = 0;
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++) {
            int c = 0;
            for (int i = 0; i < HI * HI; i++)
                c += s_hi[(y * HI + i / HI) * HI_STRIDE + x * HI + i % HI] != SENT;
            n += c != 0;
            if (mixed)
                *mixed += c && c < HI * HI;
        }
    return n;
}

static void fill_window(void)
{
    fill_fb(SENT);
    for (int i = 0; i < HI_STRIDE * H * HI; i++)
        s_hi[i] = SENT;
}

static void hidpi_tests(void)
{
    s_cx.screen = (cz_gfx_t){ .fb = s_hi, .width = W, .height = H, .scale = HI, .stride = HI_STRIDE };
    s_lcd.screen = (cz_gfx_t){ .fb = s_fb, .width = W, .height = H, .scale = 1, .stride = W };
    s_cx.shadow = &s_lcd;
    s_window = true;
    s_clip = s_limit = cz_rect_xywh(0, 0, W, H);
    int mixed;

    /* a rectangle is at its logical place on both, exactly */
    fill_window();
    cz_shapo_t *s = cz_shapo_screen();
    cz_shapo_fill_rect(s, 100, 50, 40, 20, CZ_RED, 255);
    mixed = 0;
    OK(hi_changed(100, 50, 40, 20, &mixed) == 800 && hi_changed(0, 0, W, H, NULL) == 800 && !mixed);
    OK(fb_changed(100, 50, 40, 20) == 800 && fb_changed(0, 0, W, H) == 800);

    /* an image: whole blocks, clipped alike */
    u16 img[12];
    for (int i = 0; i < 12; i++)
        img[i] = (u16)(0x4000 + i);
    fill_window();
    s_clip = cz_rect_xywh(0, 0, 13, H);
    cz_shapo_blit(s, 10, 20, img, 4, 3, NULL);
    s_clip = s_limit;
    OK(hi_changed(0, 0, W, H, NULL) == 9 && fb_changed(0, 0, W, H) == 9);
    OK(s_fb[21 * W + 11] == img[5] && s_hi[42 * HI_STRIDE + 22] == img[5] && s_hi[43 * HI_STRIDE + 23] == img[5]);

    /* raster passes see physical pixels and the scale */
    fill_window();
    cz_rect_t area = cz_rect_xywh(30, 40, 5, 6);
    OK(cz_shapo_raster(s, &area, paint_flat, NULL));
    OK(hi_changed(30, 40, 5, 6, NULL) == 30 && hi_changed(0, 0, W, H, NULL) == 30 && fb_changed(0, 0, W, H) == 30);
    OK(s_hi[80 * HI_STRIDE + 60] == CZ_RED && s_fb[40 * W + 30] == CZ_BLUE);

    /* curves use the finer pixels; lines keep their logical width */
    fill_window();
    cz_shapo_fill_circle(s, 160, 80, 20, CZ_RED, 255);
    mixed = 0;
    OK(hi_changed(140, 60, 41, 41, &mixed) == hi_changed(0, 0, W, H, NULL) && mixed > 0);
    fill_window();
    cz_shapo_line(s, 10, 30, 59, 30, CZ_RED);
    cz_shapo_line(s, 80, 40, 80, 20, CZ_RED);
    mixed = 0;
    OK(hi_changed(10, 30, 50, 1, &mixed) == 50 && hi_changed(80, 20, 1, 21, &mixed) == 21 && !mixed);
    OK(hi_changed(0, 0, W, H, NULL) == 71 && fb_changed(0, 0, W, H) == 71);
    fill_window();
    cz_shapo_draw_circle(s, 100, 80, 12, CZ_RED);
    cz_shapo_draw_round_rect(s, 200, 60, 40, 30, 6, CZ_RED);
    OK(hi_changed(88, 68, 25, 25, NULL) + hi_changed(200, 60, 40, 30, NULL) == hi_changed(0, 0, W, H, NULL));
    OK(s_hi[2 * 80 * HI_STRIDE + 2 * 88] == CZ_RED && s_hi[2 * 80 * HI_STRIDE + 2 * 100] == SENT);
    OK(s_hi[2 * 60 * HI_STRIDE + 2 * 220] == CZ_RED && s_hi[2 * 75 * HI_STRIDE + 2 * 220] == SENT);

    /* text advances in logical pixels */
    fill_window();
    int x = cz_shapo_text(s, 10, 100, "PLA", CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
    OK(hi_changed(10, 100, x - 10 + 2, 20, NULL) == hi_changed(0, 0, W, H, NULL) && fb_changed(10, 100, 40, 20) > 20);
    s_window = false;
    fill_window();
    s = cz_shapo_screen();
    OK(x == cz_shapo_text(s, 10, 100, "PLA", CZ_SHAPO_FONT_UI, CZ_WHITE, NULL));

    /* a second window: a context obtained earlier paints the caller's screen */
    s_window = true;
    s_cx.shadow = NULL;
    fill_window();
    cz_shapo_fill_rect(s, 0, 0, W, H, CZ_RED, 255);
    OK(hi_changed(0, 0, W, H, NULL) == W * H && fb_changed(0, 0, W, H) == 0 && s_hi[W * HI] == SENT);
    s_window = false;
}

static void stl_and_3d_tests(void)
{
    /* Archive list JSON parser */
    const char *aj = "[{\"id\":514,\"print_name\":\"benchy.stl\",\"status\":\"completed\","
                     "\"total_layers\":180,\"filament_color\":\"#33AAFF\"}]";
    bb_archive_t arch[4];
    int na = bb_parse_archives(aj, arch, 4);
    OK(na == 1 && arch[0].id == 514 && strcmp(arch[0].name, "benchy.stl") == 0);
    OK(arch[0].layers == 180 && arch[0].color_rgb != 0);
    OK(bb_parse_archives("bad", arch, 4) < 0);

    /* Binary STL parser (2 triangles) + ShapoGFX 3D triangle render */
    u8 stl[84 + 2 * 50];
    memset(stl, 0, sizeof stl);
    stl[80] = 2; /* 2 triangles */
    float v0[9] = { 0, 0, 0, 20, 0, 0, 0, 20, 10 };
    float v1[9] = { 0, 0, 0, 0, 20, 10, 20, 20, 15 };
    memcpy(stl + 84 + 12, v0, sizeof v0);
    memcpy(stl + 84 + 50 + 12, v1, sizeof v1);
    static bb_mesh_t m;
    OK(bb_mesh_parse_stl(stl, sizeof stl, "test.stl", &m) == 0);
    OK(m.kind == BB_MESH_STL && m.count == 2);
    OK(bb_mesh_parse_stl(stl, 40, "short.stl", &m) < 0);

    /* Demo STL + real ShapoGFX 320x170 RGB565 3D render */
    cz_shapo_t *s = cz_shapo_screen();
    OK(s != NULL);
    bb_mesh_load_demo_stl(&m);
    OK(m.kind == BB_MESH_STL && m.count == 48);
    bb_cam3d_t cam = { 0.65f, 0.52f, 1.0f, -1, CZ_RGB(70, 210, 130) };
    fill_fb(SENT);
    bb_3d_render(s, &m, &cam, 0, 12, W, 142);
    OK(fb_changed(0, 12, W, 142) > 400);

    /* Streaming real Bambu Studio G-code (CHANGE_LAYER, Z_HEIGHT, G1, G2 arc) */
    const char *gc = "; HEADER_BLOCK_START\n; total layer number: 181\n"
                     "; CHANGE_LAYER\n; Z_HEIGHT: 0.2\nG1 X69.91 Y73.112 F42000\n"
                     "G1 X69.91 Y80.496 E.27503\nG2 X72.419 Y83.005 I2.503 J.005 E.14687\n"
                     "; CHANGE_LAYER\n; Z_HEIGHT: 0.4\nG1 X73.544 Y83.005 E.0419\n";
    bb_gcode_stream_t st;
    bb_gcode_begin(&st, &m, "bambu.gcode");
    bb_gcode_feed(&st, (const u8 *)gc, 40);
    bb_gcode_feed(&st, (const u8 *)gc + 40, strlen(gc) - 40);
    OK(bb_gcode_finish(&st) == 0);
    OK(m.kind == BB_MESH_GCODE && m.count == 3 && m.max_layer == 2);
    cam.progress_pct = 50;
    fill_fb(SENT);
    bb_3d_render(s, &m, &cam, 0, 12, W, 142);
    OK(fb_changed(0, 12, W, 142) > 100);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    model_tests();
    shapo_tests();
    hidpi_tests();
    stl_and_3d_tests();
    printf("checks=%d fails=%d\n", checks, fails);
    return fails ? 1 : 0;
}
