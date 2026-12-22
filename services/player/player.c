/* Player service: queue, playback thread, media keys, spectrum levels.
 *
 * Threading: API functions only update bookkeeping (queue, requested track,
 * requested seek, state) and wake the "player" thread; every decoder and
 * audio device call happens in the player thread.  Threads are cooperative,
 * so plain variables are enough; the player re-checks requests after each
 * blocking call (decoder I/O, cz_audio_write).
 *
 * Battery: decode ~26 ms chunks in bursts, then sleep until the audio
 * driver's buffer drains to half (few wake-ups per second); the CPU is held
 * awake (CZ_PM_HOLD_CPU) only while playing; the audio device (codec + amp)
 * is closed when stopped; a pause uses cz_audio_pause (the audio core powers
 * the output down when idle) or, without it, closes after PAUSE_CLOSE_MS; the
 * spectrum is only computed while somebody calls cz_player_levels().
 *
 * Latency: user seeks / skips / stops cz_audio_flush() the queued audio and
 * pause / resume use cz_audio_pause(), so they are heard at once; both fall
 * back to letting the buffer play out (-CZ_ENOSYS).  Automatic track changes
 * do not flush (gapless). */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include <cz/audio_util.h>
#include <cz/audio_drv.h>
#include <cz/music_codec.h>
#include <cz/music_player.h>
#include <cz/ui.h>
#include <cz/power_pm.h>
#include "dsp.h"
#include "m3u.h"

#define TAG "player"
#define CHUNK          1152          /* frames decoded per step              */
#define MAX_QUEUE      4096
#define MAX_DEPTH      8
#define PAUSE_CLOSE_MS 15000         /* power the codec down after this pause */
#define VIS_TIMEOUT_MS 1500          /* spectrum only while somebody looks    */
#define SNAP_N         64
#define PREV_RESTART_MS 3000

typedef struct { u64 pos; u8 b[CZP_BANDS]; } snap_t;

static struct {
    cz_thread_t *thread;
    cz_waitq_t   wq;
    cz_mutex_t   qlock;
    /* queue */
    char **items;
    int    count;
    int   *order;            /* play order: queue indices */
    int    opos;             /* position in order[], -1 none */
    u32    qgen;             /* bumped when the queue is replaced */
    bool   shuffle, repeat;
    u32    rng;
    /* requests */
    bool   load_req;         /* (re)load order[opos] and play */
    bool   autoload_req;     /* queue CZ_MUSIC_ROOT and play */
    i64    seek_req;         /* frame, -1 none */
    bool   flush_req;        /* user change: drop the queued audio first */
    /* state */
    volatile int state;
    u64    pause_since;
    cz_decoder_t *dec;
    cz_decoder_info_t info;
    char   path[256];
    int    cur;              /* queue index of the loaded track, -1 */
    bool   held;
    /* output */
    bool   audio_open;
    int    dev_pause;        /* 0 running, 1 paused by cz_audio_pause, 2 not supported */
    u32    dev_rate;
    int    dev_ch;
    u32    low_water;        /* frames */
    u32    high_water;       /* frames: a refill burst stops this close to full */
    bool   refill;           /* in a refill burst */
    cz_resampler_t *rs;
    i16   *rbuf;             /* resampler output */
    size_t rcap;
    i16    dbuf[CHUNK * 2];  /* decoder output */
    const i16 *optr;         /* pending output */
    size_t opend, ooff;
    u64    out_pos;          /* device frames of this track handed to the driver */
    /* stats */
    u64    decode_us, decoded;
    int    errors;
    /* levels */
    czp_spectrum_t sp;
    snap_t snaps[SNAP_N];
    int    snap_head, snap_n;
    u64    vis_ms, lv_ms;
    u8     lv[CZP_BANDS];
} P;

static void wake(void) { cz_waitq_wake_all(&P.wq); }

/* ======================= queue ============================================ */
static void build_order(int first)
{
    for (int i = 0; i < P.count; i++)
        P.order[i] = i;
    if (P.shuffle && P.count > 1) {
        for (int i = P.count - 1; i > 0; i--) {
            int j = (int)(czp_rand(&P.rng) % (u32)(i + 1));
            int t = P.order[i]; P.order[i] = P.order[j]; P.order[j] = t;
        }
        if (first >= 0) {           /* move `first` to the front */
            for (int i = 0; i < P.count; i++)
                if (P.order[i] == first) {
                    P.order[i] = P.order[0];
                    P.order[0] = first;
                    break;
                }
        }
    }
}

static int opos_of(int idx)
{
    for (int i = 0; i < P.count; i++)
        if (P.order[i] == idx)
            return i;
    return -1;
}

/* Replace the queue (takes ownership of items). Never blocks. */
static void set_queue(char **items, int n)
{
    char **old = P.items;
    int oldn = P.count;
    int *order = malloc(sizeof(int) * (size_t)(n ? n : 1));
    if (!order) {
        for (int i = 0; i < n; i++) free(items[i]);
        free(items);
        return;
    }
    free(P.order);
    P.items = items;
    P.count = n;
    P.order = order;
    P.opos = -1;
    P.cur = -1;
    P.qgen++;
    build_order(-1);
    for (int i = 0; i < oldn; i++) free(old[i]);
    free(old);
}

typedef struct { char **v; int n, cap; } strvec_t;

static bool vec_push(strvec_t *sv, const char *s)
{
    if (sv->n >= MAX_QUEUE)
        return false;
    if (sv->n == sv->cap) {
        int nc = sv->cap ? sv->cap * 2 : 64;
        char **nv = realloc(sv->v, sizeof(char *) * (size_t)nc);
        if (!nv)
            return false;
        sv->v = nv;
        sv->cap = nc;
    }
    char *d = strdup(s);
    if (!d)
        return false;
    sv->v[sv->n++] = d;
    return true;
}

typedef struct { char *name; bool dir; } dent_t;

static int dent_cmp(const void *a, const void *b)
{
    return czp_natcmp(((const dent_t *)a)->name, ((const dent_t *)b)->name);
}

static void scan_dir(const char *dir, bool recursive, int depth, strvec_t *out)
{
    cz_dir_t *d;
    if (cz_opendir(dir, &d) < 0)
        return;
    dent_t *ents = NULL;
    int n = 0, cap = 0;
    cz_dirent_t de;
    while (cz_readdir(d, &de) > 0) {
        if (de.name[0] == '.')               /* hidden, "._x.mp3" AppleDouble files */
            continue;
        if (!de.is_dir && !cz_decoder_supported(de.name))
            continue;
        if (de.is_dir && !recursive)
            continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 32;
            dent_t *ne = realloc(ents, sizeof(dent_t) * (size_t)cap);
            if (!ne)
                break;
            ents = ne;
        }
        ents[n].name = strdup(de.name);
        ents[n].dir = de.is_dir;
        if (ents[n].name)
            n++;
    }
    cz_closedir(d);
    qsort(ents, (size_t)n, sizeof(dent_t), dent_cmp);
    char path[512];
    for (int pass = 0; pass < 2; pass++) {         /* files first, then folders */
        for (int i = 0; i < n; i++) {
            if (ents[i].dir != (pass == 1))
                continue;
            int l = snprintf(path, sizeof(path), "%s%s%s", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", ents[i].name);
            if (l <= 0 || l >= 256)
                continue;
            if (pass == 0)
                vec_push(out, path);
            else if (depth < MAX_DEPTH)
                scan_dir(path, recursive, depth + 1, out);
        }
    }
    for (int i = 0; i < n; i++)
        free(ents[i].name);
    free(ents);
    cz_yield();
}

int cz_player_queue_dir(const char *dir, bool recursive)
{
    if (!dir)
        return -CZ_EINVAL;
    cz_stat_t st;
    if (cz_stat(dir, &st) < 0 || !st.is_dir)
        return -CZ_ENOENT;
    cz_mutex_lock(&P.qlock);
    strvec_t v = { 0 };
    scan_dir(dir, recursive, 0, &v);
    int n = v.n;
    set_queue(v.v, v.n);
    cz_mutex_unlock(&P.qlock);
    CZ_LOGI(TAG, "queued %d tracks from %s", n, dir);
    return n;
}

/* ---- playlists ---------------------------------------------------------------- */
#define PLAYLIST_MAX (1u << 20)

bool cz_player_is_playlist(const char *path)
{
    const char *d = path ? strrchr(path, '.') : NULL;
    return d && (!strcasecmp(d, ".m3u") || !strcasecmp(d, ".m3u8"));
}

static bool pl_exists(void *ctx, const char *path)
{
    (void)ctx;
    cz_stat_t st;
    return cz_decoder_supported(path) && cz_stat(path, &st) == 0 && !st.is_dir;
}

static int pl_entry(void *ctx, const char *path, const char *title)
{
    (void)title;
    strvec_t *v = ctx;
    if (!vec_push(v, path))
        return v->n >= MAX_QUEUE ? 1 : -CZ_ENOMEM;
    if ((v->n & 31) == 0)
        cz_yield();                         /* a stat per entry: share the CPU */
    return 0;
}

static void pl_skipped(void *ctx, const char *line)
{
    (void)ctx;
    CZ_LOGD(TAG, "playlist: skipped %.120s", line);
}

int cz_player_queue_playlist(const char *path)
{
    if (!path || !cz_player_is_playlist(path))
        return -CZ_EINVAL;
    char *text = NULL;
    size_t len = 0;
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r == 0 && st.size > PLAYLIST_MAX)
        r = -CZ_ENOSPC;                  /* more than 1 MiB: not a playlist */
    if (r == 0)
        r = cz_read_file(path, &text, &len);
    if (r < 0)
        return r;
    char dir[CZP_M3U_PATH];
    strlcpy(dir, path, sizeof(dir));
    char *sl = strrchr(dir, '/');
    if (sl)
        *(sl == dir ? sl + 1 : sl) = 0;
    else
        strlcpy(dir, "/", sizeof(dir));
    strvec_t v = { 0 };
    m3u_cb_t cb = { .ctx = &v, .exists = pl_exists, .entry = pl_entry, .skipped = pl_skipped };
    int n = czp_m3u_parse(text, len, dir, &cb);
    free(text);
    if (n < 0) {
        for (int i = 0; i < v.n; i++) free(v.v[i]);
        free(v.v);
        return n;
    }
    cz_mutex_lock(&P.qlock);
    n = v.n;
    set_queue(v.v, v.n);
    cz_mutex_unlock(&P.qlock);
    CZ_LOGI(TAG, "queued %d tracks from %s", n, path);
    return n;
}

int cz_player_play_playlist(const char *path, int start)
{
    int n = cz_player_queue_playlist(path);
    if (n <= 0)
        return n < 0 ? n : -CZ_ENOENT;
    return cz_player_play_index(start >= 0 && start < n ? start : 0);
}

int cz_player_save_playlist(const char *path)
{
    if (!path || !cz_player_is_playlist(path))
        return -CZ_EINVAL;
    char dir[CZP_M3U_PATH];
    strlcpy(dir, path, sizeof(dir));
    char *sl = strrchr(dir, '/');
    size_t dl = sl ? (size_t)(sl - dir) : 0;
    size_t cap = 64 + (size_t)P.count * 260, o = 0;
    char *buf = malloc(cap);
    if (!buf)
        return -CZ_ENOMEM;
    o += (size_t)snprintf(buf + o, cap - o, "#EXTM3U\n");
    for (int i = 0; i < P.count; i++) {
        const char *it = P.items[P.order ? P.order[i] : i];
        if (dl && !strncmp(it, dir, dl) && it[dl] == '/')
            it += dl + 1;
        o += (size_t)snprintf(buf + o, cap - o, "%s\n", it);
    }
    int r = cz_write_file(path, buf, o);
    free(buf);
    return r < 0 ? r : P.count;
}

int cz_player_queue_add(const char *path)
{
    if (!path || !path[0] || strlen(path) >= 256)
        return -CZ_EINVAL;
    if (P.count >= MAX_QUEUE)
        return -CZ_ENOSPC;
    char *s = strdup(path);
    char **ni = realloc(P.items, sizeof(char *) * (size_t)(P.count + 1));
    int *no = ni ? realloc(P.order, sizeof(int) * (size_t)(P.count + 1)) : NULL;
    if (!s || !ni || !no) {
        free(s);
        if (ni) P.items = ni;
        return -CZ_ENOMEM;
    }
    P.items = ni;
    P.order = no;
    P.items[P.count] = s;
    P.order[P.count] = P.count;     /* new tracks play after the current order */
    P.count++;
    return P.count;
}

void cz_player_clear(void)
{
    cz_player_stop();
    set_queue(NULL, 0);
}

const char *cz_player_queue_item(int idx)
{
    return idx >= 0 && idx < P.count ? P.items[idx] : NULL;
}

/* ======================= transport API ===================================== */
static void request_load(void)
{
    P.flush_req = true;
    P.load_req = true;
    P.seek_req = -1;
    P.state = CZ_PLAYER_PLAYING;
    wake();
}

int cz_player_play_index(int idx)
{
    if (idx < 0 || idx >= P.count)
        return -CZ_EINVAL;
    if (P.shuffle) {
        build_order(idx);
        P.opos = 0;
    } else {
        P.opos = opos_of(idx);
    }
    request_load();
    return 0;
}

int cz_player_play_file(const char *path)
{
    if (!path || !path[0] || strlen(path) >= 256)
        return -CZ_EINVAL;
    if (cz_player_is_playlist(path))
        return cz_player_play_playlist(path, 0);
    char **items = malloc(sizeof(char *));
    if (!items || !(items[0] = strdup(path))) {
        free(items);
        return -CZ_ENOMEM;
    }
    set_queue(items, 1);
    return cz_player_play_index(0);
}

int cz_player_play_dir(const char *dir, bool recursive, const char *start_path)
{
    int n = cz_player_queue_dir(dir, recursive);
    if (n <= 0)
        return n < 0 ? n : -CZ_ENOENT;
    int idx = 0;
    if (start_path)
        for (int i = 0; i < P.count; i++)
            if (!strcmp(P.items[i], start_path)) { idx = i; break; }
    return cz_player_play_index(idx);
}

void cz_player_pause(void)
{
    if (P.state == CZ_PLAYER_PLAYING) {
        P.state = CZ_PLAYER_PAUSED;
        P.pause_since = cz_time_ms();
        wake();
    }
}

void cz_player_resume(void)
{
    if (P.state == CZ_PLAYER_PLAYING)
        return;
    if (P.state == CZ_PLAYER_PAUSED && (P.dec || P.load_req)) {
        P.state = CZ_PLAYER_PLAYING;
        wake();
        return;
    }
    if (P.count == 0) {
        P.autoload_req = true;
        wake();
        return;
    }
    if (P.opos < 0 || P.opos >= P.count)
        P.opos = 0;
    request_load();
}

void cz_player_toggle(void)
{
    if (P.state == CZ_PLAYER_PLAYING)
        cz_player_pause();
    else
        cz_player_resume();
}

void cz_player_stop(void)
{
    P.flush_req = true;
    P.state = CZ_PLAYER_STOPPED;
    P.load_req = false;
    P.seek_req = -1;
    wake();
}

/* Move in the play order. manual: wrap at the end even without repeat. */
static bool step(int dir, bool manual)
{
    if (P.count == 0)
        return false;
    int np = P.opos + dir;
    if (np >= P.count) {
        if (!P.repeat && !manual)
            return false;
        if (P.shuffle && P.count > 2) {
            int last = P.order[P.count - 1];
            build_order(-1);
            if (P.order[0] == last) {     /* avoid playing the same track twice */
                P.order[0] = P.order[1];
                P.order[1] = last;
            }
        }
        np = 0;
    } else if (np < 0) {
        np = P.repeat ? P.count - 1 : 0;
    }
    P.opos = np;
    return true;
}

void cz_player_next(void)
{
    if (step(+1, true))
        request_load();
}

static u32 position_ms(void);

void cz_player_prev(void)
{
    if (P.count == 0)
        return;
    if (P.dec && position_ms() > PREV_RESTART_MS) {
        cz_player_seek_ms(0);
        if (P.state != CZ_PLAYER_PLAYING) {
            P.state = CZ_PLAYER_PLAYING;
            wake();
        }
        return;
    }
    if (step(-1, true))
        request_load();
}

void cz_player_seek_ms(u32 ms)
{
    if (!P.dec || !P.info.sample_rate)
        return;
    u64 f = (u64)ms * P.info.sample_rate / 1000;
    if (P.info.total_frames && f > P.info.total_frames)
        f = P.info.total_frames;
    P.seek_req = (i64)f;
    P.flush_req = true;
    wake();
}

void cz_player_seek_rel_ms(int delta_ms)
{
    i64 t = (i64)position_ms() + delta_ms;
    if (t < 0)
        t = 0;
    cz_player_seek_ms((u32)t);
}

void cz_player_set_shuffle(bool on)
{
    if (on == P.shuffle)
        return;
    P.shuffle = on;
    int cur = P.opos >= 0 && P.opos < P.count ? P.order[P.opos] : -1;
    build_order(cur);
    P.opos = cur < 0 ? -1 : on ? 0 : cur;
    cz_setting_set_int("player.shuffle", on);
}

void cz_player_set_repeat(bool on)
{
    P.repeat = on;
    cz_setting_set_int("player.repeat", on);
}

int cz_player_namecmp(const char *a, const char *b) { return czp_natcmp(a, b); }

/* ======================= status ============================================ */
static u32 position_ms(void)
{
    if (!P.dev_rate)
        return 0;
    u64 q = P.audio_open ? cz_audio_queued() : 0;
    u64 p = P.out_pos > q ? P.out_pos - q : 0;
    return (u32)(p * 1000 / P.dev_rate);
}

void cz_player_status(cz_player_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->state = P.state;
    strlcpy(st->path, P.path, sizeof(st->path));
    strlcpy(st->title, P.info.title, sizeof(st->title));
    strlcpy(st->artist, P.info.artist, sizeof(st->artist));
    strlcpy(st->album, P.info.album, sizeof(st->album));
    st->sample_rate = P.info.sample_rate;
    st->channels = P.info.channels;
    if (P.info.sample_rate)
        st->duration_ms = (u32)(P.info.total_frames * 1000 / P.info.sample_rate);
    st->position_ms = position_ms();
    if (st->duration_ms && st->position_ms > st->duration_ms)
        st->position_ms = st->duration_ms;
    st->index = P.cur;
    st->count = P.count;
    st->shuffle = P.shuffle;
    st->repeat = P.repeat;
}

void cz_player_stats(cz_player_stats_t *st)
{
    memset(st, 0, sizeof(*st));
    if (P.dec) {
        strlcpy(st->codec, cz_decoder_codec(P.dec), sizeof(st->codec));
        st->bitrate_kbps = cz_decoder_bitrate(P.dec);
    }
    st->out_rate = P.audio_open ? P.dev_rate : 0;
    cz_audio_status_t as;
    if (cz_audio_status(&as) == 0)
        st->underruns = as.underruns;
    st->decode_us = P.decode_us;
    st->decoded_frames = P.decoded;
    st->errors = P.errors;
}

/* ======================= levels ============================================ */
void cz_player_levels(u8 bands[16])
{
    u64 now = cz_time_ms();
    P.vis_ms = now;
    u32 dt = (u32)(now - P.lv_ms);
    P.lv_ms = now;
    u8 target[CZP_BANDS] = { 0 };
    if (P.state == CZ_PLAYER_PLAYING && P.snap_n) {
        u64 q = P.audio_open ? cz_audio_queued() : 0;
        u64 audible = P.out_pos > q ? P.out_pos - q : 0;
        /* newest snapshot that is already audible */
        const snap_t *best = NULL;
        for (int i = 0; i < P.snap_n; i++) {
            const snap_t *s = &P.snaps[(P.snap_head - 1 - i + SNAP_N) % SNAP_N];
            best = s;
            if (s->pos <= audible)
                break;
        }
        if (best)
            memcpy(target, best->b, sizeof(target));
    }
    u32 fall = dt * 255 / 450;       /* full scale falls in 0.45 s */
    if (fall > 255)
        fall = 255;
    for (int i = 0; i < CZP_BANDS; i++) {
        int cur = P.lv[i];
        int t = target[i];
        cur = t >= cur ? t : (cur - (int)fall > t ? cur - (int)fall : t);
        P.lv[i] = (u8)cur;
        bands[i] = (u8)cur;
    }
}

static void snap_reset(void) { P.snap_n = P.snap_head = 0; }

static void snap_push(const i16 *pcm, int frames, int ch)
{
    snap_t *s = &P.snaps[P.snap_head];
    s->pos = P.out_pos;
    czp_spectrum_compute(&P.sp, pcm, frames, ch, s->b);
    P.snap_head = (P.snap_head + 1) % SNAP_N;
    if (P.snap_n < SNAP_N)
        P.snap_n++;
}

/* ======================= player thread ===================================== */
static void set_hold(bool on)
{
    if (on == P.held)
        return;
    P.held = on;
    if (on)
        cz_pm_hold(CZ_PM_HOLD_CPU);
    else
        cz_pm_release(CZ_PM_HOLD_CPU);
}

static void wait_ms(int ms)
{
    cz_waitq_wait(&P.wq, ms);
}

static void close_decoder(void)
{
    if (P.dec) {
        cz_decoder_close(P.dec);
        P.dec = NULL;
    }
    if (P.rs) {
        cz_resampler_destroy(P.rs);
        P.rs = NULL;
    }
    P.opend = 0;
}

static void close_audio(void)
{
    if (P.audio_open) {
        cz_audio_close();           /* (a held pause is dropped, not played) */
        P.audio_open = false;
    }
    P.dev_pause = 0;
}

/* Drop what the device still has queued so a seek / skip / stop is heard at
 * once.  Without cz_audio_flush (-CZ_ENOSYS) the tail just plays out. */
static void flush_audio(void)
{
    P.flush_req = false;
    if (P.audio_open)
        cz_audio_flush();
}

/* Pause the device at once, keeping the queued frames (played first on
 * resume).  Fallback without cz_audio_pause: stop writing, the buffer drains. */
static void pause_audio(void)
{
    if (P.audio_open && P.dev_pause == 0)
        P.dev_pause = cz_audio_pause(true) == 0 ? 1 : 2;
}

static void unpause_audio(void)
{
    if (P.dev_pause == 1 && P.audio_open)
        cz_audio_pause(false);
    P.dev_pause = 0;
}

static u32 pick_out_rate(u32 sr)
{
    if (sr >= 8000 && sr <= 96000)
        return sr;
    if (sr > 96000)
        return sr % 11025 == 0 ? 44100 : 48000;
    return 8000;
}

static int open_audio(void)
{
    u32 rate = pick_out_rate(P.info.sample_rate);
    int ch = P.info.channels;
    if (P.audio_open && rate == P.dev_rate && ch == P.dev_ch)
        return 0;
    int r = cz_audio_open(rate, ch);
    if (r < 0) {
        CZ_LOGE(TAG, "cannot open audio %u Hz %d ch: %d", (unsigned)rate, ch, r);
        P.audio_open = false;
        return r;
    }
    P.audio_open = true;
    P.dev_pause = 0;                /* (re)open ends a device pause */
    P.dev_rate = rate;
    P.dev_ch = ch;
    cz_audio_status_t as;
    u32 buf = 0;
    if (cz_audio_status(&as) == 0 && as.buffer_frames && as.out_rate)
        buf = (u32)((u64)as.buffer_frames * rate / as.out_rate);
    /* sleep until the device buffer is half empty, then refill in a burst
     * (one wake-up per burst, not per decoded chunk) */
    P.low_water = buf > 2 * CHUNK ? buf / 2 : 0;
    P.high_water = buf;
    P.refill = true;
    return 0;
}

/* Open order[opos] (skipping files that fail). Returns 0, or <0 -> stopped. */
static int load_current(void)
{
    close_decoder();
    snap_reset();
    for (int tries = 0; tries < P.count; tries++) {
        if (P.opos < 0 || P.opos >= P.count)
            return -CZ_EINVAL;
        int idx = P.order[P.opos];
        u32 gen = P.qgen;
        strlcpy(P.path, P.items[idx], sizeof(P.path));
        u64 t0 = cz_time_us();
        cz_decoder_info_t info;
        cz_decoder_t *dec;
        int r = cz_decoder_open(P.path, &dec, &info);
        if (r == 0) {
            P.dec = dec;
            P.info = info;
            P.cur = gen == P.qgen ? idx : -1;
            P.out_pos = 0;
            P.decode_us = 0;
            P.decoded = 0;
            CZ_LOGI(TAG, "play [%d/%d] %s (%s %u Hz %d ch, %u kbps, %u s) opened in %llu us", idx + 1, P.count,
                    P.path, cz_decoder_codec(dec), (unsigned)info.sample_rate, info.channels,
                    (unsigned)cz_decoder_bitrate(dec),
                    (unsigned)(info.sample_rate ? info.total_frames / info.sample_rate : 0),
                    (unsigned long long)(cz_time_us() - t0));
            u32 orate = pick_out_rate(info.sample_rate);
            if (orate != info.sample_rate) {
                P.rs = cz_resampler_create(info.sample_rate, orate, info.channels, CZ_RESAMPLE_SINC);
                size_t need = P.rs ? cz_resampler_max_out(P.rs, CHUNK) + 16 : 0;
                if (P.rs && need > P.rcap) {
                    free(P.rbuf);
                    P.rbuf = malloc(need * 2 * sizeof(i16));
                    P.rcap = P.rbuf ? need : 0;
                }
                if (!P.rs || !P.rbuf) {
                    close_decoder();
                    r = -CZ_ENOMEM;
                }
            }
            if (r == 0)
                return 0;
        }
        P.errors++;
        CZ_LOGW(TAG, "cannot play %s: %d", P.path, r);
        if (gen != P.qgen || P.load_req)     /* queue/track changed meanwhile */
            return -CZ_EAGAIN;
        if (!step(+1, false))
            break;
    }
    P.info.title[0] = 0;
    return -CZ_EINVAL;
}

static void do_seek(void)
{
    i64 f = P.seek_req;
    P.seek_req = -1;
    if (!P.dec || f < 0)
        return;
    int r = cz_decoder_seek(P.dec, (u64)f);
    if (r < 0)
        CZ_LOGW(TAG, "seek failed: %d", r);
    if (P.rs)
        cz_resampler_reset(P.rs);
    P.opend = 0;
    /* (the device may still run at the previous track's rate here) */
    P.out_pos = (u64)f * pick_out_rate(P.info.sample_rate) / (P.info.sample_rate ? P.info.sample_rate : 1);
    snap_reset();
}

static int decode_chunk(void)
{
    u64 t0 = cz_time_us();
    int n = cz_decoder_read(P.dec, P.dbuf, CHUNK);
    P.decode_us += cz_time_us() - t0;
    if (n <= 0)
        return n;
    P.decoded += (u64)n;
    int ch = P.info.channels;
    if (cz_time_ms() - P.vis_ms < VIS_TIMEOUT_MS)
        snap_push(P.dbuf, n, ch);
    if (P.rs) {
        size_t done = 0, got = 0;
        while (done < (size_t)n && got < P.rcap) {
            size_t used = (size_t)n - done;
            got += cz_resampler_process(P.rs, P.dbuf + done * ch, &used, P.rbuf + got * ch, P.rcap - got);
            done += used;
        }
        P.optr = P.rbuf;
        P.opend = got;
    } else {
        P.optr = P.dbuf;
        P.opend = (size_t)n;
    }
    P.ooff = 0;
    return n;
}

static bool interrupted(void)
{
    return P.load_req || P.seek_req >= 0 || P.state != CZ_PLAYER_PLAYING || P.autoload_req;
}

static void write_pending(void)
{
    int ch = P.dev_ch;
    while (P.opend > 0 && !interrupted()) {
        int r = cz_audio_write(P.optr + P.ooff * ch, P.opend);
        if (r == -CZ_EAGAIN) {      /* device still paused */
            P.dev_pause = 1;
            unpause_audio();
            continue;
        }
        if (r <= 0) {
            CZ_LOGW(TAG, "audio write failed: %d", r);
            P.opend = 0;
            close_audio();          /* reopened on the next chunk */
            wait_ms(100);
            return;
        }
        P.ooff += (size_t)r;
        P.opend -= (size_t)r;
        P.out_pos += (u64)r;
    }
}

static void track_finished(int r)
{
    if (r < 0) {
        P.errors++;
        CZ_LOGW(TAG, "decode error %d in %s", r, P.path);
    }
    close_decoder();
    if (step(+1, false)) {
        P.load_req = true;
    } else {
        CZ_LOGI(TAG, "end of queue");
        P.state = CZ_PLAYER_STOPPED;
        if (P.count)
            P.opos = 0;
    }
}

static void autoload(void)
{
    int n = cz_player_queue_dir(CZ_MUSIC_ROOT, true);
    if (n > 0) {
        P.opos = 0;
        P.load_req = true;
        P.state = CZ_PLAYER_PLAYING;
    } else {
        cz_ui_toast("No music in " CZ_MUSIC_ROOT, 2000);
    }
}

static void player_thread(void *arg)
{
    (void)arg;
    for (;;) {
        if (P.flush_req)
            flush_audio();
        if (P.autoload_req) {
            P.autoload_req = false;
            autoload();
            continue;
        }
        if (P.state == CZ_PLAYER_STOPPED) {
            close_decoder();
            close_audio();
            set_hold(false);
            wait_ms(-1);
            continue;
        }
        if (P.load_req) {
            P.load_req = false;
            int r = load_current();
            if (r < 0 && r != -CZ_EAGAIN && !P.load_req) {
                if (P.state == CZ_PLAYER_PLAYING)
                    cz_ui_toast("Cannot play track", 1500);
                P.state = CZ_PLAYER_STOPPED;
            }
            continue;
        }
        if (P.seek_req >= 0)
            do_seek();
        if (P.state == CZ_PLAYER_PAUSED) {
            set_hold(false);
            pause_audio();
            /* a device pause is powered down by the audio core after a few
             * idle seconds; without one, close the device after a while */
            if (P.audio_open && P.dev_pause != 1) {
                u64 waited = cz_time_ms() - P.pause_since;
                if (waited >= PAUSE_CLOSE_MS) {
                    close_audio();          /* codec + amp power down */
                } else {
                    wait_ms((int)(PAUSE_CLOSE_MS - waited));
                    continue;
                }
            }
            wait_ms(-1);
            continue;
        }
        /* playing */
        if (!P.dec) {
            if (P.opos >= 0 && P.count) {
                P.load_req = true;
            } else {
                P.state = CZ_PLAYER_STOPPED;
            }
            continue;
        }
        set_hold(true);
        unpause_audio();
        if (open_audio() < 0) {     /* also reopens when the next track has another rate or channel count */
            cz_ui_toast("No audio output", 1500);
            P.state = CZ_PLAYER_STOPPED;
            continue;
        }
        if (P.opend == 0) {
            if (P.low_water) {
                size_t q = cz_audio_queued();
                if (P.refill && q + CHUNK > P.high_water)
                    P.refill = false;               /* full enough: end of the burst */
                if (!P.refill && q > P.low_water) {
                    int ms = (int)((u64)(q - P.low_water) * 1000 / P.dev_rate);
                    if (ms > 0) {
                        wait_ms(ms);
                        continue;
                    }
                }
                P.refill = true;
            }
            int r = decode_chunk();
            if (r <= 0) {
                track_finished(r);
                continue;
            }
        }
        write_pending();
        cz_yield();
    }
}

/* ======================= media keys ======================================== */
static bool media_key_hook(const cz_key_event_t *ev)
{
    switch (ev->code) {
    case CZ_KEY_PLAYPAUSE:
        if (ev->action == CZ_KEY_PRESSED)
            cz_player_toggle();
        return true;
    case CZ_KEY_NEXTSONG:
        if (ev->action == CZ_KEY_PRESSED)
            cz_player_next();
        return true;
    case CZ_KEY_PREVIOUSSONG:
        if (ev->action == CZ_KEY_PRESSED)
            cz_player_prev();
        return true;
    default:
        return false;
    }
}

/* ======================= shutdown ========================================== */
/* Power off / reboot: stop and let the player thread close the track file
 * before the SD card is unmounted (bounded wait, the hook must stay short). */
static void player_shutdown(int reason)
{
    (void)reason;
    if (!P.thread)
        return;
    P.flush_req = true;
    P.state = CZ_PLAYER_STOPPED;
    wake();
    for (int i = 0; i < 30 && P.dec; i++)
        cz_sleep_ms(5);
}

/* ======================= init ============================================== */
static int player_init(void)
{
    cz_waitq_init(&P.wq);
    cz_mutex_init(&P.qlock);
    P.state = CZ_PLAYER_STOPPED;
    P.opos = -1;
    P.cur = -1;
    P.seek_req = -1;
    P.shuffle = cz_setting_get_int("player.shuffle", 0) != 0;
    P.repeat = cz_setting_get_int("player.repeat", 0) != 0;
    P.rng = (u32)cz_time_us() | 1u;
    czp_spectrum_init(&P.sp);
    P.thread = cz_thread_create("player", player_thread, NULL, 96 * 1024, CZ_PRIO_HIGH);
    if (!P.thread)
        return -CZ_ENOMEM;
    cz_input_add_hook(media_key_hook);
    cz_pm_add_shutdown_hook(player_shutdown);
    return 0;
}
CZ_INIT(player_init, CZ_INIT_SERVICE);
