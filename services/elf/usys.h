/* System calls of ELF apps: the private contract between the kernel
 * (sys.c) and libcz (lib/libcz), which is part of the kernel image, so both
 * always match.  Apps call libcz, never this.
 *
 * SVC #0 with the number in x8 and up to six arguments in x0..x5; the result
 * (negative: -CZ_E*) comes back in x0, all other registers are kept.
 * Pointers are the app's; the kernel checks and copies.  Handles are small
 * integers > 0.  B = may block: another thread of the app runs meanwhile.
 * Without B, and between system calls, the threads of an app never run at the
 * same time as each other (as the kernel's own cooperative threads). */
#pragma once
#include <cz/types.h>
#include <cz/gfx.h>
#include <cz/ui.h>
#include <cz/net.h>
#include <cz/v3d.h>

#define USYS_LIST(N, B)                                                                 \
    /* process, time, memory */                                                         \
    N(exit) N(panic) N(log) N(console) N(time) N(wallclock) N(info) N(random)           \
    N(grow) B(sleep) B(yield)                                                           \
    N(thread_create) N(thread_exit) B(park) N(unpark)                                   \
    /* window */                                                                        \
    B(ui_event) N(ui_op) N(ui_text) N(ui_theme) B(ui_menu) B(ui_input) B(ui_dialog)     \
    N(gfx_info) N(gfx_present) N(vfont_metrics) N(vfont_glyph)                          \
    /* files, settings, clipboard */                                                    \
    B(open) B(read) B(write) N(seek) N(fsize) B(fsync) N(ftruncate) B(close)            \
    B(opendir) B(readdir) B(stat) B(path_op) B(rename) B(statfs)                        \
    N(setting_get) N(setting_set) N(clip_set) N(clip_get)                               \
    /* sound, sensors, power */                                                         \
    B(snd_open) B(snd_write) B(snd_op) B(mic_open) B(mic_read) B(mic_close)             \
    N(imu_info) B(imu_open) B(imu_read) B(imu_close)                                    \
    N(cam_info) B(cam_open) B(cam_frame) B(cam_close) N(battery) N(pm_op)               \
    /* network */                                                                       \
    N(net_info) B(net_wait) B(dns) B(ping) B(tcp_connect) N(tcp_listen)                 \
    B(tcp_accept) B(sock_read) B(sock_write) N(sock_op) N(sock_addr)                    \
    N(udp_open) N(udp_send) B(udp_recv)                                                 \
    B(tls_connect) B(tls_read) B(tls_write) B(tls_flush) N(tls_info)                    \
    /* the V3D */                                                                       \
    B(gpu_open) B(gpu_mem) B(gpu_draw) B(gpu_rt) B(gpu_shader) B(gpu_pass)              \
    B(gpu_tex) B(gpu_tex_write) N(gpu_show) N(gpu_allowed) B(gpu_ssbo) B(gpu_link) B(gpu_linked)

#define USYS_ENUM(n) USYS_##n,
enum { USYS_LIST(USYS_ENUM, USYS_ENUM) USYS_COUNT };

/* What the start routine of libcz gets (in the app's memory). */
typedef struct {
    u64  main;                        /* the app's main() */
    u64  init, fini, init_array, init_n, fini_array, fini_n;             /* the app's */
    u64  linit, lfini, linit_array, linit_n, lfini_array, lfini_n;       /* libcz's */
    u64  stack_lo;
    char id[24], title[32];
} ustart_t;

typedef struct {
    int  platform;
    char version[32], build[24];
} us_info_t;

typedef struct { u64 entry, arg, stack; int prio; char name[24]; } us_thread_t;

enum { UI_OP_TICK, UI_OP_SHOULD_QUIT, UI_OP_TEXT_INPUT, UI_OP_POINTER, UI_OP_FULLSCREEN, UI_OP_HOME,
       UI_OP_REDRAW, UI_OP_RUNNING, UI_OP_NAV_KEYS, UI_OP_PROGRESS_DONE, UI_OP_DISPLAY_ON, UI_OP_STATUSBAR,
       UI_OP_REFLOW, UI_OP_LCD_VIEW, UI_OP_WINDOW_FULL };
enum { UI_TEXT_TITLE, UI_TEXT_TOAST, UI_TEXT_NOTIFY, UI_TEXT_OSD, UI_TEXT_PROGRESS };
enum { UI_DLG_MESSAGE, UI_DLG_CONFIRM, UI_DLG_CONFIRM_NO };
#define US_ACCENTS 16
typedef struct {
    cz_theme_t t;
    int  current, naccents;
    cz_color_t accent[US_ACCENTS];
    char name[US_ACCENTS][16];
} us_theme_t;

typedef struct { int w, h, scale; int shadow; cz_rect_t limit; } us_gfx_t;   /* w, h: logical */
typedef struct {
    u64 fb, sfb;                      /* the app's surface and its 1x shadow (0: none) */
    int w, h, scale;                  /* of the surface; the shadow is w x h too */
    cz_rect_t dirty, sdirty;          /* logical */
} us_present_t;
typedef struct { u16 w, h; i16 left, top; i32 adv64; u32 index; } us_glyph_t;
#define US_GLYPH_MAX (256 * 1024)

enum { PATH_OP_UNLINK, PATH_OP_MKDIR };
enum { SND_OP_QUEUED, SND_OP_FORMAT, SND_OP_FLUSH, SND_OP_PAUSE, SND_OP_VOLUME, SND_OP_MAIN_VOLUME, SND_OP_PHONES, SND_OP_MIC };
enum { PM_OP_STATE, PM_OP_HOLD, PM_OP_RELEASE, PM_OP_BOOST, PM_OP_MHZ };
enum { SOCK_OP_AVAIL, SOCK_OP_NODELAY, SOCK_OP_KEEPALIVE, SOCK_OP_SHUTDOWN, SOCK_OP_ABORT };
typedef struct { cz_ipaddr_t ip; u16 port; } us_addr_t;
typedef struct {
    u16 width, height; u8 format, luma; u16 gain_x256; u32 stride, exposure_us, seq; u64 time_us;
    u16 want_w, want_h; u8 want_format; u8 capture;      /* in: cz_camera_capture */
} us_frame_t;
typedef struct { bool present, streaming; char sensor[16]; u16 raw_w, raw_h, width, height; u8 format, fps; } us_cam_t;
typedef struct { bool present; char name[16], mag[16]; int accel_g, gyro_dps, odr_hz; } us_imu_t;
/* Pictures and vertices are in memory the app and the V3D both see (gpu_mem): a frame says where, nothing is copied. */
/* STREAM and SURFACE use cached private pages, respectively input and
 * output of linked draws only. The original two kinds remain uncached. */
enum { GPU_MEM_PICTURE, GPU_MEM_VERTS, GPU_MEM_STREAM, GPU_MEM_SURFACE };
enum { GPU_TEX_NEW, GPU_TEX_TARGET, GPU_TEX_FREE, GPU_TEX_LEVELS, GPU_TEX_PIXEL, GPU_TEX_BUILD };
typedef struct {
    u64 draws, out;                   /* cz_v3d_gl_draw_t[num_draws], the picture */
    u32 num_draws;
    int w, h;
    u16 clear;
    u8  panel_order, no_dither;
    cz_v3d_stats_t stats;             /* out */
} us_gpu_draw_t;
typedef struct {
    u64 uniforms, out;
    u32 fs_id, num_uniforms;
    int w, h;
    float edge[4];
    u16 clear;
    cz_v3d_stats_t stats;             /* out */
} us_gpu_rt_t;
typedef struct {
    u64 uniforms, out;                /* the picture, unless there is a target */
    u32 num_uniforms;
    int target, w, h;
    int tex[CZ_V3D_USER_UNITS];
    u8  linear[CZ_V3D_USER_UNITS];
    cz_v3d_stats_t stats;             /* out */
} us_gpu_pass_t;
typedef struct { u64 px; int tex; u32 level, x, y, w, h, stride; } us_gpu_tex_t;
/* gpu_link takes two NUL-terminated GLSL sources and returns a positive
 * process-local program handle. gpu_linked accepts no raw code or bus pointers. */
enum { GPU_LINK_SOURCE = 4096, GPU_LINK_VALUES = 64 };
typedef struct {
    u64 vertices, out;               /* distinct gpu_mem regions */
    u64 vu, fu;                      /* GPU_LINK_VALUES scalar words each */
    u32 handle, stride, count, w, h, clear, faces, retain;
    u16 clip_x, clip_y, clip_w, clip_h; /* top-down, four zeros for full surface */
    cz_v3d_stats_t stats;            /* out */
} us_gpu_linked_t;
/* Longest single wait of the calls that cannot be cut short; libcz goes on until its own time is up. */
#define US_SLICE_MS 1000
