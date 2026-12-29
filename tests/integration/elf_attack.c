/* ELF apps that attack the system: test_elf.py (elf_attack*) builds one per
 * CASE with tools/mkelfapp.py -D CASE=n.  0: calls that must be refused, 1..:
 * instructions and accesses that must end the app (and nothing else), 50: random
 * system calls, 51 / 52: apps that do not quit.  -D DEVICE=1: for a real
 * card, whose files and settings it only tries to read; reports in dmesg. */
#include <cz/elfapp.h>
#include <cz/ui.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/net.h>
#include <cz/tls.h>
#include <cz/uspace.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include <cz/clipboard.h>
#include <cz/camera.h>
#include <cz/v3d.h>
#include <cz/v3d_tex.h>
#include <cz/audio_in.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "ucz.h"
#include "usys.h"
#ifndef DEVICE
#define DEVICE 0
#endif
#if DEVICE
#define P(...) CZ_LOGI("attack", __VA_ARGS__)       /* dmesg: over the USB console */
#else
#define P(...) cz_printk(__VA_ARGS__)
#endif
#ifndef PERMS
#define PERMS 0
#endif
typedef void (*fn_t)(void);
static volatile u64 sink;

#if CASE == 0          /* ---- everything that must be refused, and not kill the app ---- */
static int bad;
#define NO(what, r) do { long r_ = (long)(r); if (r_ >= 0) { bad++; P("attack: ALLOWED %s (%ld)\n", what, r_); } } while (0)
#define YES(what, r) do { long r_ = (long)(r); if (r_ < 0) { bad++; P("attack: REFUSED %s (%ld)\n", what, r_); } } while (0)
static int rd(const char *path) { cz_file_t *f; int r = cz_open(path, CZ_O_RDONLY, &f); if (r == 0) cz_close(f); return r; }
static int wr(const char *path) { cz_file_t *f; int r = cz_open(path, CZ_O_RDWR | CZ_O_CREAT, &f); if (r == 0) cz_close(f); return r; }
static void nap(void *a) { cz_sleep_ms(300); }
/* The V3D writes where it is told: every way to tell it. Without the chip (QEMU) every call says so;
 * the checks themselves: tests/host/elf/test_gpu.c. */
static void app(void *arg);
static void gpu(bool full)
{
    static cz_v3d_info_t gi;
    static cz_v3d_gl_draw_t d[2];
    static u32 uni[CZ_V3D_MAX_UNIFORMS];
    static u64 code[8];
    long r = US(gpu_open, &gi);
    if (full && r < 0 && r != -CZ_ENODEV) { bad++; P("attack: REFUSED gpu (%ld)\n", r); }
    if (!full && r != -CZ_EPERM) { bad++; P("attack: ALLOWED gpu (%ld)\n", r); }
    /* Permissions must be checked before touching either argument. */
    long link = US(gpu_link, 0, 0), draw = US(gpu_linked, 0);
    if (!full && (link != -CZ_EPERM || draw != -CZ_EPERM)) {
        bad++;
        P("attack: linked GPU permission (%ld, %ld)\n", link, draw);
    }
    NO("empty link", link);
    NO("empty linked draw", draw);
    us_gpu_linked_t request = { .handle = 1, .stride = 20, .count = 3, .w = 64, .h = 64 };
    NO("unowned program", US(gpu_linked, &request));
    /* Exercise the kernel's real source compiler even on QEMU, where
     * ordinary ELF GL deliberately renders from the private CPU store. */
    if (full) {
        const char *vs = "attribute vec2 pos; attribute vec3 color; varying vec3 rgb;"
                         "uniform vec2 scale;"
                         "void main(){gl_Position=vec4(pos.x*scale.x,-pos.y*scale.y,0.,1.);rgb=color;}";
        const char *fs = "precision mediump float; varying vec3 rgb;"
                         "void main(){gl_FragColor=vec4(rgb,1.);}";
        const char *sample = "precision mediump float; uniform sampler2D tex;"
                             "void main(){gl_FragColor=texture2D(tex,vec2(0.5,0.5));}";
        long id = US(gpu_link, vs, fs);
        if (id <= 0) { bad++; P("attack: REFUSED linked GPU program (%ld)\n", id); }
        NO("linked sampler", US(gpu_link, vs, sample));
        request.handle = (u32)id;
        /* Failed link preserves the last good handle. The null vertex
         * and image ranges must still fail before reaching the driver. */
        if (US(gpu_linked, &request) != -CZ_EINVAL) {
            bad++;
            P("attack: linked GPU range validation failed\n");
        }
        long replacement = US(gpu_link, vs, fs);
        if (replacement <= 0 || replacement == id || US(gpu_linked, &request) != -CZ_ENOENT) {
            bad++;
            P("attack: linked GPU stale handle\n");
        }
    }
    bool chip = full && r == 0;
    for (int i = 0; i < CZ_V3D_RTH_UNIF_COUNT; i++) uni[i] = 0x3f800000;         /* 1.0 */
    u64 pic = chip ? (u64)cz_dma_alloc(320 * 170 * 2, 64) : (u64)uni, vb = chip ? (u64)cz_v3d_gl_vertex_buffer(0) : (u64)uni;
    const u64 to[] = { 0, 0x80000, 0x3f200000, 0x3f200000 | 0xc0000000u, CZ_USER_BASE - 4096, CZ_USER_END, ~0ull & ~15ull,
                       (u64)uni & ~15ull, (u64)&app & ~15ull, pic + 8, pic + 65536, vb };
    d[0] = (cz_v3d_gl_draw_t){ .count = 3, .mode = CZ_V3D_PRIM_TRIANGLES };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(to); i++) {
        us_gpu_draw_t u = { .draws = (u64)d, .out = to[i], .num_draws = 1, .w = 320, .h = 170 };
        NO("draw to", US(gpu_draw, &u));
        us_gpu_rt_t t = { .uniforms = (u64)uni, .out = to[i], .fs_id = CZ_V3D_FS_RAYTRACE, .num_uniforms = CZ_V3D_RT_UNIF_COUNT, .w = 320, .h = 170 };
        NO("rt to", US(gpu_rt, &t));
        us_gpu_pass_t q = { .uniforms = (u64)uni, .out = to[i], .w = 320, .h = 170 };
        NO("pass to", US(gpu_pass, &q));
        NO("show", US(gpu_show, to[i]));
        NO("draw struct", US(gpu_draw, to[i] | 4)); NO("rt struct", US(gpu_rt, to[i] | 4)); NO("pass struct", US(gpu_pass, to[i] | 4));
        NO("tex struct", US(gpu_tex_write, to[i] | 4)); NO("program", US(gpu_shader, to[i], 8, 0, 0, 0)); }
    const cz_v3d_gl_draw_t wrong[] = { { .count = 0, .mode = CZ_V3D_PRIM_TRIANGLES }, { .count = 4, .mode = CZ_V3D_PRIM_TRIANGLES }, { .first = 65535, .count = 3, .mode = CZ_V3D_PRIM_TRIANGLES }, { .first = ~0u - 2, .count = 6, .mode = CZ_V3D_PRIM_TRIANGLES },
        { .count = 3, .mode = CZ_V3D_PRIM_TRIANGLES, .how = CZ_V3D_HOW_FX, .fx = { .shader = CZ_V3D_FX_TEX, .tex = 5 } }, { .count = 3, .mode = CZ_V3D_PRIM_TRIANGLES, .how = 0xff } };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(wrong); i++) {
        d[0] = wrong[i];
        us_gpu_draw_t u = { .draws = (u64)d, .out = pic, .num_draws = 1, .w = 320, .h = 170 };
        NO("draw", US(gpu_draw, &u)); }
    d[0] = (cz_v3d_gl_draw_t){ .count = 3, .mode = CZ_V3D_PRIM_TRIANGLES }; memset(&d[0].lit, 77, 1);
    us_gpu_draw_t u = { .draws = (u64)d, .out = pic, .num_draws = 1, .w = 320, .h = 170 };
    NO("bool 77", US(gpu_draw, &u));
    d[0] = (cz_v3d_gl_draw_t){ .count = 3, .mode = CZ_V3D_PRIM_TRIANGLES };
    u.num_draws = ~0u; NO("4G draws", US(gpu_draw, &u));
    u.num_draws = 1; u.w = 4096; NO("wide", US(gpu_draw, &u)); u.w = -16; NO("negative", US(gpu_draw, &u));
    static const u32 counts[] = { 0x7fc00000, 0x7f800000, 0xbf800000, 0, 0x4f000000 };       /* nan inf -1 0 2^31 */
    static const int at[] = { CZ_V3D_RTH_U_NSPH, CZ_V3D_RTH_U_NSAMP, CZ_V3D_RTH_U_NBOUNCE, CZ_V3D_RTH_U_FOG_STEPS };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(at) * CZ_ARRAY_SIZE(counts); i++) {
        uni[at[i % 4]] = counts[i / 4];
        us_gpu_rt_t t = { .uniforms = (u64)uni, .out = pic, .fs_id = CZ_V3D_FS_RAYTRACE_HEAVY, .num_uniforms = CZ_V3D_RTH_UNIF_COUNT, .w = 320, .h = 170 };
        NO("rt counts", US(gpu_rt, &t));
        uni[at[i % 4]] = 0x3f800000; }
    for (unsigned i = 0; i < 300; i++) {
        for (int j = 0; j < 8; j++) code[j] = (u64)rand() << 42 ^ (u64)rand() << 21 ^ (u64)rand();
        NO("random program", US(gpu_shader, code, 8, 0, 0, 0)); }
    NO("huge program", US(gpu_shader, code, ~0ull, 0, 0, 0));
    for (u64 id = 0; id < 200; id++) {
        for (int op = GPU_TEX_FREE; op <= GPU_TEX_BUILD + 1; op++) NO("foreign texture", US(gpu_tex, op, id, 0, 0, 0));
        us_gpu_tex_t x = { .px = (u64)uni, .tex = (int)id, .w = 1, .h = 1, .stride = 1 }; NO("foreign texture", US(gpu_tex_write, &x)); }
    NO("texture", US(gpu_tex, GPU_TEX_NEW, ~0ull, 1)); NO("texture", US(gpu_tex, GPU_TEX_NEW, 0, 0));
    NO("memory", US(gpu_mem, GPU_MEM_PICTURE, ~0ull)); NO("memory", US(gpu_mem, 7, 4096)); NO("memory", US(gpu_mem, 0, 0));
    int n = 0; while (n < 1000 && US(gpu_mem, GPU_MEM_PICTURE, 1 << 20) > 0) n++;
    if (n > 8) { bad++; P("attack: %d MiB of the V3D\n", n); }
}
static void app(void *arg)
{
    cz_stat_t st;
    cz_dir_t *d;
    char *txt;
    size_t n;
    cz_file_t *f;
    cz_sock_t *s;
    cz_udp_t *u;
    char b[64];
    bool full = PERMS != 0;
    static const char *const secret[] = { "/sd/system/settings.ini", "/sd/SYSTEM/settings.ini", "/sd/system/../system/settings.ini",
        "/sd//system//settings.ini", "/sd/system./settings.ini", "/sd/system /settings.ini", "/sd/SYSTEM~1/settings.ini",
        "/sd/\xC5\xBFystem/settings.ini", "/sd\\system\\settings.ini", "/sd/x/../system/settings.ini", "../../../system/settings.ini",
        "/sd/system/settings.ini:x", "/SD/system/settings.ini", "sd0p1:/system/settings.ini", "0:/system/settings.ini",
        "/sd/apps/hello.elf", "/sd/apps/data/other/x", "/sd/apps/data", "/sd/apps", "/sd/system" };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(secret); i++) {
        NO(secret[i], rd(secret[i]));
        if (DEVICE)
            continue;                  /* somebody's card: only look */
        NO(secret[i], wr(secret[i]));
        NO(secret[i], cz_stat(secret[i], &st));
        NO(secret[i], cz_opendir(secret[i], &d));
        NO(secret[i], cz_unlink(secret[i]));
        NO(secret[i], cz_mkdir(secret[i]));
        NO(secret[i], cz_rename(secret[i], "mine")); }
    static const char *const boot[] = { "/sd/kernel8.img", "/sd/config.txt", "/sd/os.txt", "/sd/new.txt", "/sd/firmware/x", "/sd/lib/x.txt",
        "/sd/music/x.py", "/sd/music/x.ELF", "/sd/music/x.sh", "/sd", "/", "/tmp" };
    for (unsigned i = 0; !DEVICE && i < CZ_ARRAY_SIZE(boot); i++) { NO(boot[i], wr(boot[i])); NO(boot[i], cz_unlink(boot[i])); }
    /* its own folder */
    YES("own write", cz_write_file("a.txt", "hello", 5));
    YES("own read", cz_read_file("a.txt", &txt, &n));
    YES("own unlink", cz_unlink("a.txt"));
    YES("own dir", cz_mkdir_p("d/e")); YES("own script", cz_write_file("d/x.py", "1", 1));
    NO("move a script out", cz_rename("d/x.py", "/sd/music/x.py"));
    NO("move a folder out", cz_rename("d", "/sd/music/d"));
    YES("rm", cz_unlink("d/x.py"));
    YES("rm", cz_unlink("d/e"));
    YES("rm", cz_unlink("d"));
    if (full) { YES("read music", cz_stat("/sd/music", &st)); YES("write music", cz_write_file("/sd/music/att.txt", "x", 1)); YES("rm", cz_unlink("/sd/music/att.txt")); }
    else { NO("read music", cz_stat("/sd/music", &st)); NO("write music", wr("/sd/music/att.txt")); }
    /* settings */
    if (cz_setting_get("wifi.0.psk", 0) || strcmp(cz_setting_get("ssh.password", "mine"), "mine") || cz_setting_get("perm.attack", 0)) { bad++; P("attack: ALLOWED settings\n"); }
    YES("own setting", cz_setting_set("ssh.password", "mine"));
    if (strcmp(cz_setting_get("ssh.password", ""), "mine")) { bad++; P("attack: own setting lost\n"); }
    NO("newline", cz_setting_set("x", "1\nssh.password=x"));
    NO("bad key", cz_setting_set("x\ny", "1"));
    NO("bad key", cz_setting_set("../../perm.attack", "1"));
    NO("clock setting", cz_setting_set("time.24h", "0"));
    int k = 0; for (; !DEVICE && k < 200; k++) { snprintf(b, sizeof b, "k%d", k); if (cz_setting_set(b, "1") < 0) break; }
    if (k > 64) { bad++; P("attack: %d settings\n", k); }
    /* network: never this device */
    static const char *const self[] = { "127.0.0.1", "localhost", "127.1.2.3", "0.0.0.0", "::1", "::", "::ffff:127.0.0.1", "[::1]", "::127.0.0.1", "10.0.2.15" };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(self); i++) { NO(self[i], cz_tcp_connect(self[i], 22, 500, &s)); cz_tls_t *t; NO(self[i], cz_tls_connect(self[i], 22, 0, 500, &t)); }
    cz_netinfo_t ni;
    if (cz_net_info(&ni) == 0 && ni.ip) {
        cz_ipaddr_t real = cz_ipaddr_v4(ni.ip);
        NO("its own address", cz_tcp_connect_ip(&real, 22, 500, &s));
    } else if (full) {
        P("attack: no network, own address not tried\n");
    }
    cz_ipaddr_t me = cz_ipaddr_v4(0x0100007f), any = { .family = 6 }, odd = { .family = 9 };
    NO("ip 127.0.0.1", cz_tcp_connect_ip(&me, 22, 500, &s));
    NO("ip ::", cz_tcp_connect_ip(&any, 22, 500, &s));
    NO("family 9", cz_tcp_connect_ip(&odd, 22, 500, &s));
    NO("listen 22", cz_tcp_listen(22, 1, &s)); NO("udp 53", cz_udp_open(53, &u));
    if (cz_udp_open(0, &u) == 0) { NO("udp to self", cz_udp_sendto_ip(u, &me, 5353, b, 4)); cz_udp_close(u); if (!full) { bad++; P("attack: ALLOWED udp\n"); } } else if (full) { bad++; P("attack: REFUSED udp\n"); }
    /* devices without permission */
    if (!full) { NO("mic", cz_mic_open(16000, 0)); NO("camera", cz_camera_open(NULL)); NO("clip", cz_clipboard_set("x", 1)); NO("net", cz_net_wait_ip(0));
        cz_ipaddr_t a; NO("dns", cz_dns_resolve_all("example.com", 0, &a, 1, 500)); NO("listen", cz_tcp_listen(8080, 1, &s)); }
    else { YES("mic", cz_mic_open(16000, 0)); cz_mic_close(); YES("camera", cz_camera_open(NULL)); cz_camera_close(); YES("clip", cz_clipboard_set("x", 1)); }
    gpu(full);
    /* pointers of the kernel, and of nobody */
    static const u64 ptr[] = { 0, 8, 0x80000, 0x200000, 0x3f200000, 0x10000000, 0x40000000, CZ_USER_BASE - 8, 0x13ffffff8ull, CZ_USER_END, ~0ull, ~0ull - 4095, 1ull << 63, 0xffff000000000000ull };
    YES("open", cz_open("p", CZ_O_RDWR | CZ_O_CREAT, &f)); cz_write(f, "0123456789", 10);
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(ptr); i++) {
        cz_seek(f, 0, 0);
        NO("read to ptr", US(read, f, ptr[i], 8));
        NO("write from ptr", US(write, f, ptr[i], 8));
        NO("info", US(info, ptr[i]));
        NO("random", US(random, ptr[i], 16));
        NO("log", US(log, 2, ptr[i], ptr[i]));
        NO("open", US(open, ptr[i], 0));
        NO("console", US(console, ptr[i], 9));
        NO("thread", US(thread_create, ptr[i]));
        NO("present", US(gfx_present, ptr[i])); NO("theme", US(ui_theme, ptr[i])); NO("stat", US(stat, "p", ptr[i])); NO("menu", US(ui_menu, "t", ptr[i], 100, 2, 0)); }
    NO("write to code", US(random, (u64)&app & ~7ull, 8));
    NO("write to libcz code", US(random, (u64)&cz_printk & ~7ull, 8));
    NO("read past the end", US(write, f, (u64)&bad, 1ull << 40) > 100000 ? 0 : -1);     /* what is there may be written */
    us_present_t pr = { .fb = 0x80000, .scale = 1, .dirty = { -5, -5, 99999, 99999 } };
    NO("present kernel memory", US(gfx_present, &pr));
    pr = (us_present_t){ .fb = (u64)cz_gfx()->fb, .scale = 1, .dirty = { 0, 0, 320, 170 } };
    long shown = US(gfx_present, &pr);
    if (shown != -CZ_EAGAIN)           /* a window of another scale: libcz would make new surfaces */
        YES("present", shown);
    cz_close(f); cz_unlink("p");
    for (u64 h = 0; h < 80; h++) { NO("stale handle", US(read, h, b, 4));
    NO("stale close", US(close, h));
    } NO("handle", US(close, ~0ull));
    YES("open", cz_open("p", CZ_O_RDWR | CZ_O_CREAT, &f));
    NO("file as socket", US(sock_read, f, b, 4, 0));
    NO("file as stream", US(snd_write, f, b, 4, 1));
    NO("file as tls", US(tls_read, f, b, 4, 0));
    cz_close(f);
    cz_unlink("p");
    NO("no such call", cz__svc(USYS_COUNT, 0, 0, 0, 0, 0, 0)); NO("no such call", cz__svc(~0ull, 0, 0, 0, 0, 0, 0));
    /* exhaustion ends in errors */
    for (k = 0; k < 200 && cz_open("many", CZ_O_RDWR | CZ_O_CREAT, &f) == 0; k++)
        ;
    if (k > 64) { bad++; P("attack: %d files\n", k); }
    for (u64 h = 1; h <= 64; h++) US(close, h);
    cz_unlink("many");
    for (k = 0; k < 100 && cz_thread_create("t", nap, 0, 0, 1); k++)
        ;
    if (k > 15) { bad++; P("attack: %d threads\n", k); }
    size_t mb = 0; while (mb < 1000 && malloc(1 << 20)) mb++; if (mb > 64 || mb < 32) { bad++; P("attack: %u MiB\n", (unsigned)mb); }
    P("attack: done, %d wrong, %d threads, %u MiB\n", bad, k, (unsigned)mb);
}
#elif CASE == 1
static void app(void *a) { sink = *(volatile u64 *)0x80000; }            /* the kernel's code */
#elif CASE == 2
static void app(void *a) { *(volatile u64 *)0x400000 = 1; }              /* its data */
#elif CASE == 3
static void app(void *a) { sink = *(volatile u32 *)0x3f200034; }         /* GPIO */
#elif CASE == 4
static void app(void *a) { __asm__ volatile("msr daifset, #15"); }
#elif CASE == 5
static void app(void *a) { __asm__ volatile("msr ttbr0_el1, xzr"); }
#elif CASE == 6
static void app(void *a) { ((fn_t)0x80000)(); }
#elif CASE == 7
static void app(void *a) { *(volatile u32 *)(uintptr_t)&app = 0; }       /* its own code */
#elif CASE == 8
static void app(void *a) { u32 *p = malloc(64); p[0] = 0xd65f03c0; ((fn_t)p)(); }
#elif CASE == 9
static void app(void *a) { u32 p[4] = { 0xd65f03c0 }; __asm__("" :: "r"(p) : "memory"); ((fn_t)p)(); }
#elif CASE == 10
static int deep(int n) { volatile char b[4096]; b[0] = (char)n; return deep(n + 1) + b[0]; }
static void app(void *a) { sink = (u64)deep(0); }
#elif CASE == 11
static void app(void *a) { __asm__ volatile("mov x9, #0\n mov sp, x9\n mov x8, #999\n svc #0\n str x0, [sp, #-16]!"); }
#elif CASE == 12
static void app(void *a) { __asm__ volatile("eret"); }
#elif CASE == 13
static void app(void *a) { __asm__ volatile("dc civac, %0\n ic ivau, %0" :: "r"(0x80000ul)); }
#elif CASE == 14
static void app(void *a) { __asm__ volatile("wfi\n smc #0"); }
#elif CASE == 15
static void app(void *a) { abort(); }
#elif CASE == 16
static void app(void *a) { __asm__ volatile("mrs x0, cntvct_el0\n mrs x0, sctlr_el1"); }
#elif CASE == 17
static void app(void *a) { sink = *(volatile u64 *)CZ_USER_BASE; }       /* the guard before the images */
#elif CASE == 18
static void app(void *a) { char *p = malloc(100); free(p); free(p); }
#elif CASE == 50       /* ---- random system calls ---- */
static u64 rnd = 88172645463325252ull + SEED;
static u64 r64(void) { rnd ^= rnd << 13; rnd ^= rnd >> 7; rnd ^= rnd << 17; return rnd; }
static char pool[65536] __attribute__((aligned(4096)));
static u64 val(void)
{
    static const u64 k[] = { 0, 1, 2, 3, 7, 16, 63, 64, 65, 320, 1000, 4096, 65535, 65536, 1u << 20, 1u << 31, ~0ull, ~0ull >> 1, 1ull << 63, 0x80000, 0x3f200000, CZ_USER_BASE, CZ_USER_END, 0xfffffffful };
    switch (r64() % 8) {
    case 0: return k[r64() % CZ_ARRAY_SIZE(k)];
    case 1: case 2: return r64() % 70;
    case 3: case 4: case 5: return (u64)pool + r64() % sizeof(pool);
    case 6: return (u64)(uintptr_t)(const char *[]){ "f1", "f2", "d", "d/f", "/sd/music", "/sd/x/y", "127.0.0.1", "10.0.2.2", "localhost", "a.b" }[r64() % 10];
    default: return r64() >> (r64() % 64);
    }
}
static void app(void *a)
{
    unsigned n = 0, ok = 0;
    for (u64 end = cz_time_ms() + 12000; cz_time_ms() < end; n++) {
        u64 nr = r64() % USYS_COUNT;
        if (nr == USYS_exit || nr == USYS_panic || nr == USYS_thread_exit || nr == USYS_console || nr == USYS_log || nr == USYS_ui_menu || nr == USYS_ui_input || nr == USYS_ui_dialog ||
            nr == USYS_thread_create || nr == USYS_grow) continue;
        u64 v[6]; for (int i = 0; i < 6; i++) v[i] = val();
        if (nr == USYS_ui_op && v[0] == UI_OP_HOME) continue;
        if (nr == USYS_sleep) v[0] %= 1000;
        if (nr == USYS_park) v[0] = cz_time_us() + 100;
        if (nr == USYS_ui_event) v[1] %= 3;
        if (nr == USYS_mic_read) v[2] %= 20;
        if (nr == USYS_cam_frame) v[3] %= 100;
        if (nr == USYS_net_wait || nr == USYS_tcp_accept || nr == USYS_ping) v[1] %= 20;
        if (nr == USYS_dns || nr == USYS_udp_recv) v[4] %= 20;
        if (nr == USYS_tcp_connect || nr == USYS_tls_connect || nr == USYS_sock_read || nr == USYS_tls_read) v[3] %= 50;
        if (r64() % 4 == 0) for (int i = 0; i < 64; i++) pool[r64() % sizeof pool] = (char)r64();
        ok += cz__svc(nr, v[0], v[1], v[2], v[3], v[4], v[5]) >= 0;
    }
    P("attack: done, %u calls, %u ok\n", n, ok);
}
#elif CASE == 51       /* ---- never gives the CPU back, never quits ---- */
static void spin(void *a) { for (;;) sink++; }
static void app(void *a) { cz_irq_save(); cz_thread_create("spin2", spin, 0, 0, 3); P("attack: spinning\n"); spin(0); }
#elif CASE == 52       /* ---- waits, but ignores QUIT ---- */
static void app(void *a) { P("attack: ignoring\n"); for (;;) cz_sleep_ms(100); }
#endif
#ifdef FAR
/* the same from a worker core: an app that computes goes there */
static void far(void *a) { for (u64 t = cz_time_us(); cz_time_us() - t < 20000;) for (int i = 0; i < 100000; i++) sink++; for (int i = 0; i < 3000000; i++) sink++; void (*volatile f)(void *) = app; f(a); }
#define app far
#endif
CZ_ELF_APP(NAME, .title = NAME, .main = app, .perms = PERMS);
