/* libcz: files, settings, clipboard, sound, microphone, camera, motion sensor,
 * network.  Thin: the kernel checks and does the work (services/elf/sys.c).
 * Objects (cz_file_t *, cz_sock_t *, ...) are the kernel's handle numbers. */
#include <cz/audio_in.h>
#include <cz/audio_stream.h>
#include <cz/camera.h>
#include <cz/clipboard.h>
#include <cz/hal.h>
#include <cz/imu.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/net.h>
#include <cz/services.h>
#include <cz/tls.h>
#include <cz/vfs.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "ucz.h"
#include "usys.h"

#define H(p) ((u64)(uintptr_t)(p))
/* a handle, or an error, into *out */
static int obj(i64 r, void *out)
{
    void *p = r > 0 ? (void *)(uintptr_t)r : NULL;
    memcpy(out, &p, sizeof(p));
    return r > 0 ? 0 : r ? (int)r : -CZ_EIO;
}

/* ------------------------------------------------------------------ files -- */
int  cz_open(const char *path, int flags, cz_file_t **out) { return obj(US(open, path, flags), out); }
ssize_t cz_read(cz_file_t *f, void *b, size_t n) { return n ? (ssize_t)US(read, H(f), b, n) : 0; }
ssize_t cz_write(cz_file_t *f, const void *b, size_t n) { return n ? (ssize_t)US(write, H(f), b, n) : 0; }
i64  cz_seek(cz_file_t *f, i64 off, int whence) { return US(seek, H(f), off, whence); }
i64  cz_tell(cz_file_t *f) { return cz_seek(f, 0, CZ_SEEK_CUR); }
i64  cz_fsize(cz_file_t *f) { return US(fsize, H(f)); }
int  cz_fsync(cz_file_t *f) { return (int)US(fsync, H(f)); }
int  cz_ftruncate(cz_file_t *f, u64 size) { return (int)US(ftruncate, H(f), size); }
int  cz_close(cz_file_t *f) { return (int)US(close, H(f)); }
int  cz_opendir(const char *path, cz_dir_t **out) { return obj(US(opendir, path), out); }
int  cz_readdir(cz_dir_t *d, cz_dirent_t *e) { return (int)US(readdir, H(d), e); }
int  cz_closedir(cz_dir_t *d) { return (int)US(close, H(d)); }
int  cz_stat(const char *path, cz_stat_t *st) { return (int)US(stat, path, st); }
int  cz_mkdir(const char *path) { return (int)US(path_op, PATH_OP_MKDIR, path); }
int  cz_unlink(const char *path) { return (int)US(path_op, PATH_OP_UNLINK, path); }
int  cz_rename(const char *from, const char *to) { return (int)US(rename, from, to); }
int  cz_statfs(const char *path, u64 *total, u64 *avail)
{
    u64 v[2] = { 0 };
    int r = (int)US(statfs, v);
    if (total)
        *total = v[0];
    if (avail)
        *avail = v[1];
    return r;
}
int cz_mkdir_p(const char *path)
{
    char b[CZ_PATH_MAX];
    if (strlcpy(b, path, sizeof(b)) >= sizeof(b))
        return -CZ_EINVAL;
    for (char *p = b + 1; b[0] && *p; p++)
        if (*p == '/') {
            *p = 0;
            cz_mkdir(b);               /* a folder we may not make is there already, or the last one fails */
            *p = '/';
        }
    cz_stat_t st;
    if (cz_stat(b, &st) == 0)
        return st.is_dir ? 0 : -CZ_ENOTDIR;
    return cz_mkdir(b);
}
int cz_read_file(const char *path, char **data, size_t *len)
{
    cz_file_t *f;
    int r = cz_open(path, CZ_O_RDONLY, &f);
    if (r < 0)
        return r;
    i64 n = cz_fsize(f);
    char *b = n >= 0 && n < (1 << 30) ? cz_malloc((size_t)n + 1) : NULL;
    ssize_t got = b ? cz_read(f, b, (size_t)n) : -CZ_ENOMEM;
    cz_close(f);
    if (got < 0) {
        cz_free(b);
        return (int)got;
    }
    b[got] = 0;
    *data = b;
    if (len)
        *len = (size_t)got;
    return 0;
}
int cz_write_file(const char *path, const void *data, size_t len)
{
    cz_file_t *f;
    int r = cz_open(path, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f);
    if (r < 0)
        return r;
    ssize_t w = cz_write(f, data, len);
    r = cz_close(f);
    return w < 0 ? (int)w : (size_t)w != len ? -CZ_EIO : r;
}

/* -------------------------------------------------------------- settings -- */
typedef struct set { struct set *next; char val[256]; char key[]; } set_t;
static set_t *sets;                    /* the values given out stay valid */

const char *cz_setting_get(const char *key, const char *def)
{
    char v[256];
    if (!key || US(setting_get, key, v, sizeof(v)) < 0)
        return def;
    set_t *s = sets;
    while (s && strcmp(s->key, key))
        s = s->next;
    if (!s) {
        if (!(s = cz_malloc(sizeof(*s) + strlen(key) + 1)))
            return def;
        strcpy(s->key, key);
        s->next = sets;
        sets = s;
    }
    strcpy(s->val, v);
    return s->val;
}
int cz_setting_get_int(const char *key, int def)
{
    const char *v = cz_setting_get(key, NULL);
    char *e;
    long n = v ? strtol(v, &e, 0) : 0;
    return v && e != v ? (int)n : def;
}
int cz_setting_set(const char *key, const char *value) { return (int)US(setting_set, key, value); }
int cz_setting_set_int(const char *key, int value)
{
    char b[16];
    snprintf(b, sizeof(b), "%d", value);
    return cz_setting_set(key, b);
}
int cz_settings_save(void) { return 0; }       /* the kernel does, 2 s after the last change */

/* ------------------------------------------------------------- clipboard -- */
int cz_clipboard_set(const char *text, size_t n) { return (int)US(clip_set, text, n); }
size_t cz_clipboard_len(void)
{
    i64 r = US(clip_get, 0, 0);
    return r > 0 ? (size_t)r : 0;
}
char *cz_clipboard_dup(size_t *n)
{
    size_t len = cz_clipboard_len();
    char *b = len ? cz_malloc(len + 1) : NULL;
    if (b && US(clip_get, b, len + 1) != (i64)len) {
        cz_free(b);
        b = NULL;
    }
    if (n)
        *n = b ? len : 0;
    return b;
}
size_t cz_clipboard_get(char *buf, size_t len)
{
    size_t n = 0;
    char *b = cz_clipboard_dup(&n);
    if (len) {
        n = CZ_MIN(n, len - 1);
        while (b && n && ((u8)b[n] & 0xC0) == 0x80)
            n--;
        if (b)
            memcpy(buf, b, n);
        buf[n] = 0;
    }
    cz_free(b);
    return len ? n : 0;
}

/* ----------------------------------------------------------------- sound -- */
struct cz_audio_stream { int h, ch; };

int cz_audio_stream_open(cz_audio_stream_t **out, const char *name, u32 rate, int channels, u32 flags)
{
    *out = NULL;
    cz_audio_stream_t *s = cz_malloc(sizeof(*s));
    i64 r = s ? US(snd_open, rate, channels, flags) : -CZ_ENOMEM;
    if (r < 0) {
        cz_free(s);
        return (int)r;
    }
    *s = (cz_audio_stream_t){ (int)r, channels };
    *out = s;
    return 0;
}
int cz_audio_stream_write(cz_audio_stream_t *s, const i16 *f, size_t n)
{
    return n ? (int)US(snd_write, s->h, f, n, s->ch) : 0;
}
static i64 snd(cz_audio_stream_t *s, int op, u64 a, u64 b) { return US(snd_op, s->h, op, a, b); }
size_t cz_audio_stream_queued(cz_audio_stream_t *s)
{
    i64 r = snd(s, SND_OP_QUEUED, 0, 0);
    return r > 0 ? (size_t)r : 0;
}
int cz_audio_stream_format(cz_audio_stream_t *s, u32 rate, int ch)
{
    int r = (int)snd(s, SND_OP_FORMAT, rate, (u64)ch);
    if (r >= 0)
        s->ch = ch;
    return r;
}
int  cz_audio_stream_flush(cz_audio_stream_t *s) { return (int)snd(s, SND_OP_FLUSH, 0, 0); }
int  cz_audio_stream_pause(cz_audio_stream_t *s, bool on) { return (int)snd(s, SND_OP_PAUSE, on, 0); }
void cz_audio_stream_set_volume(cz_audio_stream_t *s, int pct) { snd(s, SND_OP_VOLUME, (u64)CZ_CLAMP(pct, 0, 100), 0); }
void cz_audio_stream_close(cz_audio_stream_t *s)
{
    if (s)
        US(close, s->h);
    cz_free(s);
}

/* one stream per thread (cz/hal.h) */
int cz_audio_open(u32 rate, int channels)
{
    cz_thread_t *t = cz_thread_self();
    i64 r = t->snd ? US(snd_op, t->snd, SND_OP_FORMAT, rate, channels) : US(snd_open, rate, channels, 0);
    if (r < 0)
        return (int)r;
    if (!t->snd)
        t->snd = (int)r;
    t->snd_ch = channels;
    return 0;
}
int cz_audio_write(const i16 *f, size_t n)
{
    cz_thread_t *t = cz_thread_self();
    return !t->snd ? -CZ_EINVAL : n ? (int)US(snd_write, t->snd, f, n, t->snd_ch) : 0;
}
static i64 mine(int op, u64 a) { return cz_thread_self()->snd ? US(snd_op, cz_thread_self()->snd, op, a) : -CZ_EINVAL; }
size_t cz_audio_queued(void) { i64 r = mine(SND_OP_QUEUED, 0); return r > 0 ? (size_t)r : 0; }
int  cz_audio_flush(void) { return (int)mine(SND_OP_FLUSH, 0); }
int  cz_audio_pause(bool on) { return (int)mine(SND_OP_PAUSE, on); }
void cz_audio_close(void)
{
    cz_thread_t *t = cz_thread_self();
    if (t->snd)
        US(close, t->snd);
    t->snd = 0;
}
int  cz_audio_get_volume(void) { return (int)US(snd_op, 0, SND_OP_MAIN_VOLUME); }
bool cz_audio_headphones(void) { return US(snd_op, 0, SND_OP_PHONES) > 0; }

/* The kernel waits at most US_SLICE_MS at a time: time left of timeout_ms (-1: for ever) */
typedef struct { bool ever; u64 end; } left_t;
static left_t left_init(int ms) { return (left_t){ ms < 0, cz_time_ms() + (u64)CZ_MAX(ms, 0) }; }
static u64 left(const left_t *l)
{
    u64 now = l->ever ? 0 : cz_time_ms();
    return l->ever ? US_SLICE_MS : now >= l->end ? 0 : CZ_MIN(l->end - now, (u64)US_SLICE_MS);
}

int cz_mic_open(u32 rate, int source) { return (int)US(mic_open, rate, source); }
void cz_mic_close(void) { US(mic_close, 0); }
int cz_mic_read(i16 *buf, size_t n, int timeout_ms)
{
    left_t l = left_init(timeout_ms);
    size_t got = 0;
    while (got < n) {
        u64 ms = left(&l);
        i64 r = US(mic_read, buf + got, n - got, ms);
        if (r < 0)
            return got ? (int)got : (int)r;
        got += (size_t)r;
        if (!r && !left(&l))
            break;
    }
    return (int)got;
}
bool cz_mic_available(int source) { return US(snd_op, 0, SND_OP_MIC, source) > 0; }
const char *cz_mic_source_name(int s)
{
    static const char *const n[] = { "auto", "built-in", "headset", "bluetooth" };
    return n[s >= 0 && s < 4 ? s : 0];
}

/* ---------------------------------------------------------- motion sensor -- */
static us_imu_t imu;
bool cz_imu_present(void) { return US(imu_info, &imu) >= 0 && imu.present; }
void cz_imu_info(cz_imu_info_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!cz_imu_present())
        return;
    o->present = true;
    o->name = imu.name;
    o->mag_name = imu.mag[0] ? imu.mag : NULL;
    o->accel_range_g = imu.accel_g;
    o->gyro_range_dps = imu.gyro_dps;
    o->odr_hz = imu.odr_hz;
}
int  cz_imu_open(void) { return (int)US(imu_open, 0); }
int  cz_imu_read(cz_imu_sample_t *s) { return (int)US(imu_read, s); }
void cz_imu_close(void) { US(imu_close, 0); }

/* ---------------------------------------------------------------- camera -- */
static us_cam_t cam;
static struct { u8 *p; size_t n; } pix[2];     /* frames, captures */

bool cz_camera_present(void) { return US(cam_info, &cam) >= 0 && cam.present; }
void cz_camera_info(cz_camera_info_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!cz_camera_present())
        return;
    o->present = true;
    o->sensor = cam.sensor;
    o->raw_w = cam.raw_w;
    o->raw_h = cam.raw_h;
    o->streaming = cam.streaming;
    o->width = cam.width;
    o->height = cam.height;
    o->format = cam.format;
    o->fps = cam.fps;
}
int cz_camera_open(const cz_camera_config_t *c)
{
    static const cz_camera_config_t def;
    if (!c)
        c = &def;
    return (int)US(cam_open, c->width, c->height, c->format, c->fps, c->hflip | c->vflip << 1);
}
void cz_camera_close(void)
{
    US(cam_close, 0);
    for (int i = 0; i < 2; i++) {
        cz_free(pix[i].p);
        pix[i].p = NULL;
        pix[i].n = 0;
    }
}
static int frame(us_frame_t *u, int w, int h, int fmt, cz_camera_frame_t *o, int timeout_ms)
{
    size_t need = (size_t)w * h * (fmt == CZ_CAM_GRAY8 ? 1 : 2) + 64;
    int i = u->capture;
    if (pix[i].n < need) {
        cz_free(pix[i].p);
        pix[i].p = cz_malloc(need);
        pix[i].n = pix[i].p ? need : 0;
        if (!pix[i].p)
            return -CZ_ENOMEM;
    }
    left_t l = left_init(timeout_ms);
    int r;
    do
        r = (int)US(cam_frame, u, pix[i].p, pix[i].n, left(&l));
    while (r == -CZ_ETIMEDOUT && left(&l));
    if (r < 0)
        return r;
    *o = (cz_camera_frame_t){ .data = pix[i].p, .width = u->width, .height = u->height, .stride = u->stride,
                              .format = u->format, .luma = u->luma, .gain_x256 = u->gain_x256,
                              .exposure_us = u->exposure_us, .seq = u->seq, .time_us = u->time_us };
    return 0;
}
int cz_camera_frame(cz_camera_frame_t *o, int timeout_ms)
{
    us_frame_t u = { 0 };
    if (US(cam_info, &cam) < 0 || !cam.width)
        return -CZ_EINVAL;
    return frame(&u, cam.width, cam.height, cam.format, o, timeout_ms);
}
int cz_camera_capture(u16 w, u16 h, u8 fmt, cz_camera_frame_t *o, int timeout_ms)
{
    us_frame_t u = { .capture = 1, .want_w = w, .want_h = h, .want_format = fmt };
    return frame(&u, w, h, fmt, o, timeout_ms);
}

/* --------------------------------------------------------------- network -- */
int cz_net_info(cz_netinfo_t *i) { return (int)US(net_info, i, 0); }
int cz_net_info6(cz_netinfo6_t *i) { return (int)US(net_info, 0, i); }
static int net_wait(bool v4, int timeout_ms)
{
    left_t l = left_init(timeout_ms);
    int r;
    do
        r = (int)US(net_wait, v4, left(&l));
    while (r == -CZ_ETIMEDOUT && left(&l));
    return r;
}
int cz_net_wait_ip(int ms) { return net_wait(true, ms); }
int cz_net_wait_any(int ms) { return net_wait(false, ms); }

int cz_dns_resolve_all(const char *host, int family, cz_ipaddr_t *out, int max, int ms)
{
    return (int)US(dns, host, family, out, max, ms);
}
int cz_dns_resolve(const char *host, u32 *ip_be, int ms)
{
    cz_ipaddr_t a;
    int r = cz_dns_resolve_all(host, 4, &a, 1, ms);
    if (r > 0)
        *ip_be = a.v4;
    return r > 0 ? 0 : r;
}
int cz_ping_ip(const cz_ipaddr_t *ip, int ms, u32 *rtt_us)
{
    u32 rtt = 0;
    int r = (int)US(ping, ip, ms, &rtt);
    if (rtt_us)
        *rtt_us = rtt;
    return r;
}
int cz_ping(u32 ip, int ms, u32 *rtt) { cz_ipaddr_t a = cz_ipaddr_v4(ip); return cz_ping_ip(&a, ms, rtt); }
int net_zone_index(const char *ifname) { return 0; }
const char *net_zone_name(int zone) { return NULL; }

int cz_tcp_connect(const char *host, u16 port, int ms, cz_sock_t **out) { return obj(US(tcp_connect, host, 0, port, ms), out); }
int cz_tcp_connect_ip(const cz_ipaddr_t *ip, u16 port, int ms, cz_sock_t **out) { return obj(US(tcp_connect, 0, ip, port, ms), out); }
int cz_tcp_listen(u16 port, int backlog, cz_sock_t **out) { return obj(US(tcp_listen, port, backlog), out); }
int cz_tcp_accept(cz_sock_t *l, cz_sock_t **out, int ms) { return obj(US(tcp_accept, H(l), ms), out); }
ssize_t cz_sock_read(cz_sock_t *s, void *b, size_t n, int ms) { return (ssize_t)US(sock_read, H(s), b, n, ms); }
ssize_t cz_sock_write(cz_sock_t *s, const void *b, size_t n) { return (ssize_t)US(sock_write, H(s), b, n); }
int cz_sock_close(cz_sock_t *s) { return (int)US(close, H(s)); }
int cz_sock_abort(cz_sock_t *s) { return (int)US(sock_op, H(s), SOCK_OP_ABORT); }
int cz_sock_shutdown(cz_sock_t *s) { return (int)US(sock_op, H(s), SOCK_OP_SHUTDOWN); }
size_t cz_sock_avail(cz_sock_t *s) { i64 r = US(sock_op, H(s), SOCK_OP_AVAIL); return r > 0 ? (size_t)r : 0; }
int cz_sock_set_nodelay(cz_sock_t *s, bool on) { return (int)US(sock_op, H(s), SOCK_OP_NODELAY, on); }
int cz_sock_set_keepalive(cz_sock_t *s, int idle_s) { return (int)US(sock_op, H(s), SOCK_OP_KEEPALIVE, CZ_MAX(idle_s, 0)); }
static int sock_ip(cz_sock_t *s, bool local, cz_ipaddr_t *ip, u16 *port)
{
    us_addr_t a = { 0 };
    int r = (int)US(sock_addr, H(s), local, &a);
    if (ip)
        *ip = a.ip;
    if (port)
        *port = a.port;
    return r;
}
int cz_sock_peer_ip(cz_sock_t *s, cz_ipaddr_t *ip, u16 *port) { return sock_ip(s, false, ip, port); }
int cz_sock_local_ip(cz_sock_t *s, cz_ipaddr_t *ip, u16 *port) { return sock_ip(s, true, ip, port); }
static int sock_v4(cz_sock_t *s, bool local, u32 *ip, u16 *port)
{
    cz_ipaddr_t a;
    int r = sock_ip(s, local, &a, port);
    if (ip)
        *ip = a.family == 4 ? a.v4 : 0;
    return r;
}
int cz_sock_peer(cz_sock_t *s, u32 *ip, u16 *port) { return sock_v4(s, false, ip, port); }
int cz_sock_local(cz_sock_t *s, u32 *ip, u16 *port) { return sock_v4(s, true, ip, port); }

int cz_udp_open(u16 port, cz_udp_t **out) { return obj(US(udp_open, port), out); }
int cz_udp_close(cz_udp_t *u) { return (int)US(close, H(u)); }
int cz_udp_sendto_ip(cz_udp_t *u, const cz_ipaddr_t *ip, u16 port, const void *b, size_t n)
{
    us_addr_t to = { *ip, port };
    return (int)US(udp_send, H(u), &to, b, n);
}
int cz_udp_sendto(cz_udp_t *u, u32 ip, u16 port, const void *b, size_t n)
{
    cz_ipaddr_t a = cz_ipaddr_v4(ip);
    return cz_udp_sendto_ip(u, &a, port, b, n);
}
ssize_t cz_udp_recvfrom_ip(cz_udp_t *u, void *b, size_t n, cz_ipaddr_t *ip, u16 *port, int ms)
{
    us_addr_t from = { 0 };
    ssize_t r = (ssize_t)US(udp_recv, H(u), b, n, &from, ms);
    if (ip)
        *ip = from.ip;
    if (port)
        *port = from.port;
    return r;
}
ssize_t cz_udp_recvfrom(cz_udp_t *u, void *b, size_t n, u32 *ip, u16 *port, int ms)
{
    cz_ipaddr_t a;
    ssize_t r = cz_udp_recvfrom_ip(u, b, n, &a, port, ms);
    if (ip)
        *ip = a.family == 4 ? a.v4 : 0;
    return r;
}

/* ------------------------------------------------------------------- TLS -- */
static char tls_error[128];
const char *cz_tls_last_error(void) { return tls_error; }
int cz_tls_connect(const char *host, u16 port, int flags, int ms, cz_tls_t **out)
{
    tls_error[0] = 0;
    return obj(US(tls_connect, host, port, flags, ms, tls_error, sizeof(tls_error)), out);
}
ssize_t cz_tls_read(cz_tls_t *t, void *b, size_t n, int ms)
{
    left_t l = left_init(ms);
    ssize_t r;
    do
        r = (ssize_t)US(tls_read, H(t), b, n, left(&l));
    while (r == -CZ_ETIMEDOUT && left(&l));
    return r;
}
ssize_t cz_tls_write(cz_tls_t *t, const void *b, size_t n) { return (ssize_t)US(tls_write, H(t), b, n); }
int cz_tls_flush(cz_tls_t *t) { return (int)US(tls_flush, H(t)); }
int cz_tls_close(cz_tls_t *t) { return (int)US(close, H(t)); }
int cz_tls_info(cz_tls_t *t, cz_tls_info_t *i) { return (int)US(tls_info, H(t), i); }
