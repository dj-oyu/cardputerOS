/* Sketches without the editor: `tgl` in the shell, tglRun() in JavaScript.
 * The result is JSON, so an agent can compile, run, look at the picture and
 * read the numbers with one command. */
#include "tgl_priv.h"
#include <cz/gfx.h>
#include <cz/hal.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/vfs.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REPORT_W   320
#define REPORT_H   170
#define PRINT_MAX  2048u        /* printf output kept in the report */

/* ---- JSON ----------------------------------------------------------------------- */
typedef struct { char *p; size_t n, cap; } text_t;      /* always terminated */

static void add(text_t *t, const char *fmt, ...) CZ_PRINTF(2, 3);
static void add(text_t *t, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(t->p + t->n, t->cap - t->n, fmt, ap);
    va_end(ap);
    if (n > 0) t->n = CZ_MIN(t->n + (size_t)n, t->cap - 1);
}

/* room: bytes to leave free for the rest of the object. */
static void quote(text_t *t, const char *s, size_t n, size_t room)
{
    add(t, "\"");
    for (size_t i = 0; i < n && t->n + 8 + room < t->cap; i++) {
        const u8 c = (u8)s[i];
        if (c == '"' || c == '\\') add(t, "\\%c", c);
        else if (c == '\n') add(t, "\\n");
        else if (c >= 0xc2 && c < 0xf5) {               /* whole UTF-8 characters only */
            size_t k = c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4, m = 1;
            while (m < k && i + m < n && ((u8)s[i + m] & 0xc0) == 0x80) m++;
            if (m == k) { add(t, "%.*s", (int)k, s + i); i += k - 1; }
            else add(t, "?");
        } else if (c >= 127) add(t, "?");
        else if (c < 32) add(t, "\\u%04x", c);
        else add(t, "%c", c);
    }
    add(t, "\"");
}

typedef struct { char buf[PRINT_MAX]; size_t n; bool more; } printed_t;
static void keep(void *user, const char *s, size_t n)
{
    printed_t *p = user;
    const size_t k = CZ_MIN(n, sizeof(p->buf) - p->n);
    memcpy(p->buf + p->n, s, k);
    p->n += k;
    p->more |= k < n;
}

typedef struct { printed_t *printed; int (*poll)(void *); void *user; } link_t;
static void print_link(void *user, const char *s, size_t n) { keep(((link_t *)user)->printed, s, n); }
static int poll_link(void *user) { link_t *l = user; return l->poll ? l->poll(l->user) : 0; }

static bool vm_only;                    /* tgl run --vm */

int tgl_report(const char *src, size_t len, int frames, const char *shot,
               int (*poll)(void *), void *user, char *out, size_t cap)
{
    text_t t = { out, 0, cap };
    tgl_error_t err;
    tgl_metrics_t m;
    memset(&m, 0, sizeof(m));
    printed_t *printed = cz_calloc(1, sizeof(*printed));
    if (!printed) { add(&t, "{\"ok\":false,\"error\":{\"line\":0,\"col\":0,\"message\":\"out of memory\"}}"); return 1; }
    link_t l = { printed, poll, user };
    const tgl_host_t host = { .poll = poll_link, .print = print_link, .user = &l, .interpret = vm_only };
    tgl_run_t *r = tgl_run_open(src, len, REPORT_W, REPORT_H, &host, &err);
    bool ok = r != NULL, ended = !r && tgl_ended(&err);     /* exit() is no mistake */
    u64 script = 0, gpu = 0;
    u32 lit = 0, bin = 0, render = 0, drawn = 0;
    int shot_rc = 0;
    u16 *first = NULL;                                  /* does anything move? */
    i32 changed = -1;
    /* A fixed 30 Hz clock: the same frames on every run, as fast as they go. */
    for (int i = 0; ok && i < frames; i++) {
        ok = !tgl_run_frame(r, (float)i / 30.f, 0, &err);
        if (!ok && tgl_ended(&err)) { ended = true; break; }
        tgl_run_metrics(r, &m);
        if (!i && frames > 1 && (first = cz_malloc(REPORT_W * REPORT_H * 2))) memcpy(first, tgl_run_pixels(r), REPORT_W * REPORT_H * 2);
        if (m.drawn != drawn) {                 /* a frame that only waited took no time */
            drawn = m.drawn;
            script += m.script_us;
            gpu += m.bin_us + m.render_us;
            bin = m.bin_us;
            render = m.render_us;
        }
        if (ok && poll_link(&l)) { strlcpy(err.msg, "stopped", sizeof(err.msg)); err.line = err.col = 0; ok = false; }
        cz_yield();
    }
    ok |= ended;
    if (r && ok && frames > 0) {
        const u16 *px = tgl_run_pixels(r);
        for (int i = 1; i < REPORT_W * REPORT_H; i++) lit += px[i] != px[0];
        if (first) { changed = 0; for (int i = 0; i < REPORT_W * REPORT_H; i++) changed += px[i] != first[i]; }
        if (shot) shot_rc = tgl_write_png(shot, px, REPORT_W, REPORT_H);
    }
    cz_free(first);
    if (r) tgl_run_close(r);
    add(&t, "{\"ok\":%s", ok ? "true" : "false");
    if (!ok) {
        add(&t, ",\"error\":{\"line\":%d,\"col\":%d,\"message\":", err.line, err.col);
        quote(&t, err.msg, strlen(err.msg), 512);
        add(&t, "}");
    }
    if (m.frames) {
        add(&t, ",\"renderer\":\"%s\",\"frames\":%u,\"fps\":%u.%u,\"triangles\":%u,\"vertices\":%u,\"draws\":%u,\"dropped\":%u",
            m.gpu ? "v3d" : "wireframe", m.frames, m.fps_x10 / 10, m.fps_x10 % 10, m.triangles, m.vertices, m.draws, m.dropped);
        add(&t, ",\"script_us\":%u,\"gpu_us\":%u,\"bin_us\":%u,\"render_us\":%u", (u32)(script / CZ_MAX(drawn, 1u)),
            (u32)(gpu / CZ_MAX(drawn, 1u)), bin, render);
        add(&t, ",\"v3d_percent\":%u.%u", m.v3d_permille / 10, m.v3d_permille % 10);
        if (m.qpu_permille >= 0) add(&t, ",\"qpu_percent\":%d.%d", (int)m.qpu_permille / 10, (int)m.qpu_permille % 10);
        else add(&t, ",\"qpu_percent\":null");
        if (m.temp_mc >= 0) add(&t, ",\"temp_c\":%d.%d", (int)m.temp_mc / 1000, (int)m.temp_mc % 1000 / 100);
        else add(&t, ",\"temp_c\":null");
        add(&t, ",\"machine_code\":%s", m.native ? "true" : "false");
        add(&t, ",\"memory\":%u,\"code\":%u,\"pixels\":%u", m.mem_bytes, m.code_bytes, lit);
        if (changed >= 0) add(&t, ",\"changed\":%d", (int)changed);
        if (ok && shot && !shot_rc) { add(&t, ",\"shot\":"); quote(&t, shot, strlen(shot), 256); }
        if (shot_rc) add(&t, ",\"shot_error\":%d", shot_rc);
    }
    add(&t, ",\"output\":");
    quote(&t, printed->buf, printed->n, 40);
    if (printed->more) add(&t, ",\"output_cut\":true");
    add(&t, "}");
    cz_free(printed);
    return ok ? shot_rc != 0 : 1;
}

/* ---- PNG: 8-bit RGB, stored (not compressed) blocks --------------------------------- */
static u32 crc(u32 c, const u8 *p, size_t n)
{
    static u32 table[256];
    if (!table[1])
        for (u32 i = 0; i < 256; i++) {
            u32 v = i;
            for (int k = 0; k < 8; k++) v = v & 1 ? 0xedb88320u ^ v >> 1 : v >> 1;
            table[i] = v;
        }
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 255u] ^ c >> 8;
    return c;
}
static u8 *be32(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; return p + 4; }
static u8 *chunk(u8 *p, const char *type, u32 n)        /* data already at p + 8 */
{
    be32(p, n);
    memcpy(p + 4, type, 4);
    return be32(p + 8 + n, ~crc(~0u, p + 4, n + 4));
}

int tgl_write_png(const char *path, const u16 *px, int w, int h)
{
    const u32 row = (u32)w * 3 + 1;                      /* one stored block a row */
    const u32 idat = 2 + (u32)h * (5 + row) + 4;
    u8 *buf = cz_malloc(8 + 25 + 12 + idat + 12), *p = buf;
    if (!buf) return -CZ_ENOMEM;
    static const u8 magic[8] = { 137, 'P', 'N', 'G', 13, 10, 26, 10 };
    memcpy(p, magic, 8);
    p += 8;
    u8 *d = be32(be32(p + 8, (u32)w), (u32)h);
    d[0] = 8; d[1] = 2; d[2] = d[3] = d[4] = 0;
    p = chunk(p, "IHDR", 13);
    d = p + 8;
    *d++ = 0x78; *d++ = 0x01;
    u32 a = 1, b = 0;
    for (int y = 0; y < h; y++) {
        *d++ = y == h - 1;
        *d++ = (u8)row; *d++ = (u8)(row >> 8);
        *d++ = (u8)~row; *d++ = (u8)(~row >> 8);
        const u8 *from = d;
        *d++ = 0;
        for (int x = 0; x < w; x++) {
            const u32 c = *px++, r = c >> 11, g = c >> 5 & 63, l = c & 31;
            *d++ = (u8)(r << 3 | r >> 2);
            *d++ = (u8)(g << 2 | g >> 4);
            *d++ = (u8)(l << 3 | l >> 2);
        }
        for (; from < d; from++) { a = (a + *from) % 65521; b = (b + a) % 65521; }
    }
    be32(d, b << 16 | a);
    p = chunk(p, "IDAT", idat);
    p = chunk(p, "IEND", 0);
    cz_file_t *f;
    int rc = cz_open(path, CZ_O_CREAT | CZ_O_TRUNC | CZ_O_WRONLY, &f);
    if (!rc) {
        const size_t n = (size_t)(p - buf);
        const ssize_t k = cz_write(f, buf, n);
        const int end = cz_close(f);
        rc = k < 0 ? (int)k : (size_t)k != n ? -CZ_EIO : end;
    }
    cz_free(buf);
    return rc;
}

/* ---- the shell command ----------------------------------------------------------------- */
static int interrupted(void *tty) { return cz_shell_interrupted(tty); }

static char *read_source(cz_tty_t *tty, const char *arg, size_t *len)
{
    char path[CZ_PATH_MAX];
    int rc = cz_shell_path(tty, arg, path, sizeof(path));
    cz_file_t *f = NULL;
    char *s = NULL;
    if (!rc) rc = cz_open(path, CZ_O_RDONLY, &f);
    if (!rc) {
        const i64 size = cz_fsize(f);
        if (size < 0) rc = (int)size;
        else if (size > TGL_SOURCE_MAX) rc = -CZ_EINVAL;
        else if (!(s = cz_malloc((size_t)size + 1))) rc = -CZ_ENOMEM;
        else {
            size_t n = 0;
            while (n < (size_t)size) {
                const ssize_t k = cz_read(f, s + n, (size_t)size - n);
                if (k <= 0) { rc = k < 0 ? (int)k : -CZ_EIO; break; }
                n += (size_t)k;
            }
            *len = n;
        }
        cz_close(f);
    }
    if (rc) { cz_free(s); cz_shell_error(tty, "tgl", arg, rc); return NULL; }
    return s;
}

/* Full screen for some seconds the way the preview shows a sketch, frame by
 * frame, over whatever app is in front: what a frame costs the CPU when nothing
 * is drawn ahead and the DMA chain is not used.  copy: through the frame
 * buffer, as with metrics over the picture. */
static int show_live(cz_tty_t *tty, const char *src, size_t len, int seconds, bool fast, bool copy)
{
    const tgl_host_t host = { .poll = interrupted, .user = tty };
    tgl_error_t err;
    tgl_run_t *r = tgl_run_open(src, len, REPORT_W, REPORT_H, &host, &err);
    int rc = r ? 0 : 1;
    u32 frames = 0, sent = 0;
    u64 script = 0, v3d = 0, from = 0;
    cz_sched_stats_t a, b;
    cz_sched_stats(&a);
    const u64 start = cz_time_us(), end = start + (u64)seconds * 1000000;
    for (u64 now = start; !rc && now < end && !cz_shell_interrupted(tty) && cz_display_is_on(); now = cz_time_us()) {
        if (tgl_run_frame(r, (float)(now - start) * 1e-6f, 0, &err)) { rc = 1; break; }
        if (!copy && tgl_run_show(r)) sent += frames != 0;
        else {
            cz_gfx_blit(0, 0, REPORT_W, REPORT_H, tgl_run_pixels(r));
            cz_gfx_present();
        }
        if (!frames++) { from = cz_time_us(); cz_sched_stats(&a); }     /* the first one compiles and loads */
        else {
            tgl_metrics_t m;
            tgl_run_metrics(r, &m);
            script += m.script_us;
            v3d += m.bin_us + m.render_us;
        }
        const u64 next = now + 1000000u / (u32)tgl_run_fps(r), t = cz_time_us();
        if (!fast && next > t + 999) cz_sleep_ms((u32)((next - t) / 1000));
        else cz_yield();
    }
    cz_display_wait_idle();             /* the last picture is the worker's still */
    cz_sched_stats(&b);
    const u64 us = cz_time_us() - from;
    if (r) tgl_run_close(r);
    cz_ui_request_redraw();
    if (rc && !tgl_stopped(&err) && !tgl_ended(&err)) {
        cz_tty_printf(tty, "%d:%d: error: %s\n", err.line, err.col, err.msg);
        return 1;
    }
    if (frames < 2 || !from) { cz_tty_printf(tty, "tgl: %u frames: too few, or the display is off\n", frames); return 1; }
    const u32 n = frames - 1;
    const u64 idle = b.idle_us - a.idle_us;
    cz_tty_printf(tty, "tgl: %u frames live (%u without a copy) at %.1f fps, script %u us, V3D %u us, CPU %u us a frame, CPU idle %.1f%%\n", n, sent, (double)n * 1e6 / (double)us,
                  (u32)(script / n), (u32)(v3d / n), (u32)((us > idle ? us - idle : 0) / n), 100.0 * (double)idle / (double)us);
    return 0;
}

/* Full screen for some seconds through the DMA chain, over whatever app is in
 * front, and what it cost.  --fast: as many frames as go, not tglFps(). */
static int show(cz_tty_t *tty, const char *src, size_t len, int seconds, bool fast)
{
    const tgl_host_t host = { .poll = interrupted, .user = tty };
    tgl_error_t err;
    tgl_run_t *r = tgl_run_open(src, len, REPORT_W, REPORT_H, &host, &err);
    int rc = r ? 0 : 1;
    u32 frames = 0, chained = 0;
    u64 script = 0, from = 0;
    cz_sched_stats_t a, b;
    cz_sched_stats(&a);
    const u64 start = cz_time_us(), end = start + (u64)seconds * 1000000;
    for (u64 now = start; !rc && now < end && !cz_shell_interrupted(tty); now = cz_time_us()) {
        if (!cz_display_is_on()) break;
        tgl_run_direct(r, true);
        if (tgl_run_frame(r, (float)(now - start) * 1e-6f, 0, &err)) { rc = 1; break; }
        frames++;
        if (tgl_run_direct_active(r)) {
            if (!chained++) { from = cz_time_us(); cz_sched_stats(&a); script = 0; }
            tgl_metrics_t m;
            tgl_run_metrics(r, &m);
            script += m.script_us;
        } else if (!chained && frames >= 30) break;
        const u64 next = now + 1000000u / (u32)tgl_run_fps(r), t = cz_time_us();
        if (!fast && next > t + 999) cz_sleep_ms((u32)((next - t) / 1000));
        else cz_yield();
    }
    cz_sched_stats(&b);
    const u64 us = chained ? cz_time_us() - from : 0;
    if (r) tgl_run_close(r);
    if (rc && !tgl_stopped(&err) && !tgl_ended(&err)) {
        cz_tty_printf(tty, "%d:%d: error: %s\n", err.line, err.col, err.msg);
        return 1;
    }
    if (!chained || !us) {
        cz_tty_printf(tty, "tgl: %u frames, none through the DMA chain: it needs the V3D, the display on, and the same "
                      "vertices, draws and clear colour in every frame\n", frames);
        return 1;
    }
    cz_tty_printf(tty, "tgl: %u frames, %u through the DMA chain at %.1f fps, script %u us, CPU idle %.1f%%\n", frames, chained,
                  (double)chained * 1e6 / (double)us, (u32)(script / chained), 100.0 * (double)(b.idle_us - a.idle_us) / (double)us);
    return 0;
}

static int cmd_tgl(cz_tty_t *tty, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "";
    if (!strcmp(sub, "api")) {
        const tgl_api_t *e;
        for (int i = 0; (e = tgl_api(i)); i++)
            if (argc < 3 || strcasestr(e->decl, argv[2])) cz_tty_printf(tty, "%s\n", e->decl);
        return 0;
    }
    if (!strcmp(sub, "check") && argc == 3) {
        size_t len;
        char *src = read_source(tty, argv[2], &len);
        if (!src) return 1;
        tgl_error_t err;
        tgl_prog_t *p = tgl_compile(src, len, &err);
        cz_free(src);
        if (!p) { cz_tty_printf(tty, "%s:%d:%d: error: %s\n", argv[2], err.line, err.col, err.msg); return 1; }
        cz_tty_printf(tty, "%s: ok, %u bytes of code, %u bytes of data\n", argv[2], TGL_CODE_BYTES(p), p->ndata);
        tgl_prog_free(p);
        return 0;
    }
    if (!strcmp(sub, "run") && argc >= 3) {
        int frames = 30;
        const char *shot = NULL;
        bool vm = false;
        char path[CZ_PATH_MAX];
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i];
            else if (!strcmp(argv[i], "--vm")) vm = true;
            else goto usage;
        }
        if (frames < 1 || frames > 3600) goto usage;
        if (shot) {
            const int rc = cz_shell_path(tty, shot, path, sizeof(path));
            if (rc) return cz_shell_error(tty, "tgl", shot, rc);
            shot = path;
        }
        size_t len;
        char *src = read_source(tty, argv[2], &len);
        if (!src) return 1;
        const size_t cap = 4096 + 6 * PRINT_MAX;
        char *json = cz_malloc(cap);
        int rc = 1;
        if (json) {
            vm_only = vm;
            rc = tgl_report(src, len, frames, shot, interrupted, tty, json, cap);
            vm_only = false;
            cz_tty_puts(tty, json);
            cz_tty_puts(tty, "\n");
        } else cz_shell_error(tty, "tgl", argv[2], -CZ_ENOMEM);
        cz_free(json);
        cz_free(src);
        return rc;
    }
    if (!strcmp(sub, "show") && argc >= 3) {
        int seconds = 5;
        bool fast = false, live = false, copy = false;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--fast")) fast = true;
            else if (!strcmp(argv[i], "--live")) live = true;
            else if (!strcmp(argv[i], "--copy")) live = copy = true;
            else if ((seconds = atoi(argv[i])) < 1 || seconds > 600) goto usage;
        }
        size_t len;
        char *src = read_source(tty, argv[2], &len);
        if (!src) return 1;
        const int rc = live ? show_live(tty, src, len, seconds, fast, copy) : show(tty, src, len, seconds, fast);
        cz_free(src);
        return rc;
    }
usage:
    cz_tty_puts(tty, "usage: tgl check FILE.c\n"
                     "       tgl show FILE.c [SECONDS] [--fast] [--live|--copy]\n"
                     "       tgl run FILE.c [--frames 1..3600] [--shot FILE.png] [--vm]\n"
                     "       tgl api [TEXT]\n");
    return 2;
}
CZ_SHELL_CMD(tgl, "tgl check|run|show|api - compile and run a TinyGL sketch (C)", cmd_tgl);
