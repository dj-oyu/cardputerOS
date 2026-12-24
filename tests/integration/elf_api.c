/* An honest ELF app: test_elf.py (elf_api) checks with it that the API works at EL0 through libcz.
 * It asks for all permissions; URL and TLS_HOST / TLS_PORT are servers on the host. */
#include <cz/audio_in.h>
#include <cz/audio_stream.h>
#include <cz/camera.h>
#include <cz/clipboard.h>
#include <cz/crypto.h>
#include <cz/elfapp.h>
#include <cz/image.h>
#include <cz/imu.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/net.h>
#include <cz/services.h>
#include <cz/tls.h>
#include <cz/ui.h>
#include <cz/vfs.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "appkit.h"

#ifdef DEVICE                          /* dmesg: over the USB console */
#define SAY(...) CZ_LOGI("api", __VA_ARGS__)
#else
#define SAY(...) cz_printk(__VA_ARGS__)
#endif
static int bad;
#define T(cond) do { if (!(cond)) { bad++; SAY("api: FAILED line %d: %s\n", __LINE__, #cond); } } while (0)

static cz_mutex_t mx;
static cz_sem_t sem;
static int shared, ticks, joined;

static void worker(void *arg)
{
    for (int i = 0; i < 50; i++) {
        cz_mutex_lock(&mx);
        int v = shared;
        cz_yield();                    /* the others must wait for the mutex */
        if (i % 10 == 0)
            cz_sleep_ms(2);
        shared = v + 1;
        cz_mutex_unlock(&mx);
    }
    cz_sem_post(&sem);
}
static void tick(cz_timer_t *t, void *arg) { ticks++; }
static void quick(void *arg) { joined = 1; }

static void threads(void)
{
    cz_mutex_init(&mx);
    cz_sem_init(&sem, 0);
    for (int i = 0; i < 4; i++)
        T(cz_thread_create("worker", worker, NULL, 0, CZ_PRIO_NORMAL) != NULL);
    for (int i = 0; i < 4; i++)
        T(cz_sem_wait(&sem, 5000) == 0);
    T(shared == 200);
    u64 t0 = cz_time_ms();
    T(cz_sem_wait(&sem, 50) == -CZ_ETIMEDOUT && cz_time_ms() - t0 >= 49);
    cz_timer_t tm = { 0 };
    cz_timer_start(&tm, 10, 10, tick, NULL);
    cz_sleep_ms(205);
    cz_timer_stop(&tm);
    int n = ticks;
    T(n >= 15 && n <= 21);
    cz_sleep_ms(50);
    T(ticks == n);
    cz_thread_t *t = cz_thread_create("quick", quick, NULL, 0, CZ_PRIO_NORMAL);
    cz_thread_join(t);
    T(joined);
    cz_thread_join(t);                 /* late: returns at once */
}

static void memory(void)
{
    static u8 *p[200];
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 200; i++) {
            size_t n = 1 + (size_t)(cz_random_u32() % 40000);
            p[i] = realloc(p[i], n);
            T(p[i] != NULL);
            memset(p[i], i, n);
        }
        T(cz_heap_check() == 0);
    }
    for (int i = 0; i < 200; i++)
        free(p[i]);
    void *big = malloc(20 << 20);
    T(big && cz_heap_check() == 0);
    free(big);
    T(((uintptr_t)aligned_alloc(4096, 100) & 4095) == 0);
}

static void files(void)
{
    char b[64], *txt;
    size_t n;
    cz_file_t *f;
    FILE *fp = fopen("note.txt", "w");
    T(fp && fprintf(fp, "%s %d %.3f\n", "abc", 42, sqrt(2.0)) > 0);
    T(fp && fclose(fp) == 0);
    T(cz_read_file("note.txt", &txt, &n) == 0 && !strcmp(txt, "abc 42 1.414\n"));
    T(cz_open("note.txt", CZ_O_RDWR, &f) == 0 && cz_fsize(f) == 13);
    T(cz_seek(f, 4, CZ_SEEK_SET) == 4 && cz_read(f, b, 2) == 2 && b[0] == '4' && cz_tell(f) == 6 && cz_close(f) == 0);
    T(cz_rename("note.txt", "/sd/music/api-note.txt") == 0 && cz_unlink("/sd/music/api-note.txt") == 0);
    cz_dir_t *d;
    cz_dirent_t e;
    int seen = 0;
    T(cz_opendir("/sd/music", &d) == 0);
    while (cz_readdir(d, &e) == 1)
        seen += strstr(e.name, ".wav") != NULL;
    cz_closedir(d);
    T(seen > 0);
    T(cz_setting_set_int("count", 7) == 0 && cz_setting_get_int("count", 0) == 7 && cz_setting_get_int("none", 3) == 3);
    T(cz_clipboard_set("clip \xE3\x81\x82", 8) == 0 && cz_clipboard_get(b, 7) == 5 && !strcmp(b, "clip "));
}

static void devices(void)
{
    static i16 pcm[4410 * 2];
    for (int i = 0; i < 4410; i++)
        pcm[2 * i] = pcm[2 * i + 1] = (i16)(8000 * sinf((float)i * 440 * 6.2831853f / 44100));
    cz_audio_stream_t *s;
    T(cz_audio_stream_open(&s, "api", 44100, 2, 0) == 0);
    u64 t0 = cz_time_ms();
    for (int i = 0; i < 10; i++)
        T(cz_audio_stream_write(s, pcm, 4410) == 4410);
    cz_audio_stream_close(s);
    T(cz_time_ms() - t0 > 700);        /* 1 s of sound */
    T(cz_mic_open(16000, CZ_MIC_AUTO) == 0 && cz_mic_read(pcm, 8000, 3000) == 8000);
    int peak = 0;
    for (int i = 0; i < 8000; i++)
        peak = CZ_MAX(peak, abs(pcm[i]));
    if (peak <= 500)
        SAY("api: microphone peak %d\n", peak);      /* the emulator plays a tone */
    cz_mic_close();
    cz_camera_frame_t f = { 0 };
    T(cz_camera_open(NULL) == 0 && cz_camera_frame(&f, 3000) == 0 && f.width == 320 && f.height == 240);
    T(cz_camera_capture(640, 480, CZ_CAM_RGB565, &f, 3000) == 0 && f.width == 640);
    T(f.data && cz_camera_save_bmp("photo.bmp", &f) == 0);
    cz_camera_close();
    cz_image_t im = { 0 };
    T(cz_image_load_fit("photo.bmp", 160, 120, false, 0, &im) == 0 && im.w == 160);
    if (im.px) {
        cz_gfx_blit(0, CZ_UI_APP_Y, im.w, im.h, im.px);
        cz_gfx_present();
    }
    cz_unlink("photo.bmp");
    cz_imu_sample_t a;
    T(cz_imu_open() == 0 && cz_imu_read(&a) == 0 && fabsf(a.ax * a.ax + a.ay * a.ay + a.az * a.az - 1) < 0.3f);
    cz_imu_close();
    cz_battery_t bat;
    T(cz_battery_get(&bat) == 0 && bat.percent > 0);
}

static void network(void)
{
#ifdef URL
    char *body = NULL;
    T(cz_net_wait_ip(15000) == 0);
    i64 n = cz_http_get_buf(URL, 0, 100000, &body);
    T(n > 0 && body && strstr(body, "hello from the host"));
    if (n < 0)
        SAY("api: %s\n", cz_http_last_error());
    cz_tls_t *t;
    cz_tls_info_t info;
    char b[64];
    int r = cz_tls_connect(TLS_HOST, TLS_PORT, CZ_TLS_INSECURE, 10000, &t);
    if (r < 0)
        SAY("api: tls %d %s\n", r, cz_tls_last_error());
    T(r == 0);
    if (r == 0) {
        T(cz_tls_info(t, &info) == 0 && info.version >= 0x0303);
        T(cz_tls_write(t, "ping", 4) == 4 && cz_tls_flush(t) == 0);
        T(cz_tls_read(t, b, sizeof b, 5000) == 4 && !memcmp(b, "PING", 4));
        cz_tls_close(t);
    }
    T(cz_tls_connect(TLS_HOST, TLS_PORT, 0, 10000, &t) < 0 && cz_tls_last_error()[0]);    /* not a known CA */
#endif
}

static void crypto(void)
{
    u8 h[32], pub[32], seed[32], sig[64];
    cz_sha256("abc", 3, h);
    T(h[0] == 0xba && h[31] == 0xad);
    cz_random_bytes(seed, 32);
    cz_ed25519_public(pub, seed);
    cz_ed25519_sign(sig, seed, pub, "msg", 3);
    T(cz_ed25519_verify(sig, pub, "msg", 3) == 0 && cz_ed25519_verify(sig, pub, "msh", 3) != 0);
}

static int job(void *arg)
{
    cz_sleep_ms(300);
    return 5;
}

static void draw(void)
{
    const cz_theme_t *t = cz_theme();
    cz_gfx_clear(t->bg);
    cz_gfx_text(8, 20, "API test " "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E", &cz_font_8x16, t->fg, t->bg);
    cz_gfx_vtext(8, 44, "Proportional text", 1, 18, t->accent);
    cz_gfx_round_rect(8, 72, 120, 40, 8, t->accent, true);
    cz_gfx_circle(180, 92, 20, t->ok, false);
    cz_gfx_line_w(210, 72, 300, 112, 3, t->warn);
    ak_draw_footer("m menu  i input  w whole screen  Esc back");
    cz_gfx_present();
}

static void app(void *arg)
{
    draw();
    crypto();
    threads();
    memory();
    files();
    devices();
    network();
    T(ak_job_run("Job", "working", job, NULL, 0) == 5);
    draw();
    cz_ui_set_tick(200);
    int nt = 0;
    SAY("api: checked, %d failed\n", bad);
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT)
            break;
        if (type == CZ_UI_EV_TICK && ++nt == 5) {
            SAY("api: five ticks\n");
            cz_ui_set_tick(0);
        }
        if (type == CZ_UI_EV_REDRAW)
            draw();
        if (!ak_key_down(&ev))
            continue;
        if (ak_key_is_back(&ev.key))
            break;
        if (ev.key.ch == 'm') {
            const char *const it[] = { "One", "Two", "Three" }, *const v[] = { "1", NULL, "3" };
            SAY("api: menu %d\n", cz_ui_menu_ex("Menu", it, v, 3, 1));
            draw();
        }
        if (ev.key.ch == 'i') {
            char b[20] = "ab";
            int r = cz_ui_input("Input", "Text:", b, sizeof b, false);
            SAY("api: input %d '%s'\n", r, b);
            draw();
        }
        if (ev.key.ch == 'w') {
            cz_ui_set_fullscreen(true);
            SAY("api: app y %d\n", cz_ui_app_y());
            cz_gfx_clear(CZ_BLUE);
            cz_gfx_present();
        }
    }
    SAY("api: bye\n");
}
CZ_ELF_APP("api", .title = "API", .main = app, .perms = CZ_PERM_ALL);
