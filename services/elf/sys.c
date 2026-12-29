/* The system calls of ELF apps (usys.h).  Everything that comes from the app
 * is checked here: numbers against their range, pointers against its regions
 * (proc.c), handles against its table, paths, settings and addresses against
 * the policy, and the permissions the user gave it.  Structures that go back
 * are cleared first, so no kernel bytes leak in their padding. */
#include "proc.h"
#include <cz/audio_in.h>
#include <cz/audio_stream.h>
#include <cz/camera.h>
#include <cz/clipboard.h>
#include <cz/crypto.h>
#include <cz/fs_settings.h>
#include <cz/hal.h>
#include <cz/imu.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/tls.h>
#include <cz/ui.h>
#include <cz/update.h>
#include <cz/vfont.h>
#include <string.h>
#include <stdio.h>

#define SYS(name) static i64 sys_##name(uthr_t *t, uproc_t *p, const u64 *a)
#define NEED(perm) do { if (!(p->perms & (perm))) return -CZ_EPERM; } while (0)
#define GET(var, h, type) handle_t *var = h_get(p, (h), type); if (!var) return -CZ_EINVAL
#define IN(var, va) do { if (copy_in(p, &(var), (va), sizeof(var)) < 0) return -CZ_EINVAL; } while (0)
#define OUT(va, var) (copy_out(p, (va), &(var), sizeof(var)))
#define STR(var, va) do { if (copy_str(p, (var), (va), sizeof(var)) < 0) return -CZ_EINVAL; } while (0)

static int slice(u64 ms) { return (i64)ms < 0 || ms > US_SLICE_MS ? US_SLICE_MS : (int)ms; }

/* text for the log and the console: no control characters that could pose as something else */
static void clean(char *s)
{
    for (; *s; s++)
        if (((u8)*s < 0x20 && *s != '\n' && *s != '\t') || *s == 0x7f || ((u8)*s == 0xC2 && (u8)s[1] < 0xA0))
            *s = '?';
}

/* ------------------------------------------------- process, time, memory -- */
SYS(exit) { proc_kill(p, 0, "%s", ""); return 0; }

SYS(panic)
{
    char m[96];
    if (copy_str(p, m, a[0], sizeof(m)) < 0)
        strcpy(m, "?");
    clean(m);
    CZ_LOGE("elf", "%s: %s", p->id, m);
    proc_kill(p, -CZ_EIO, "stopped: %s", m);
    return 0;
}

SYS(log)
{
    char tag[24], m[256];
    STR(tag, a[1]);
    STR(m, a[2]);
    clean(tag);
    clean(m);
    for (char *c = m; *c; c++)
        if (*c == '\n')
            *c = ' ';
    cz_log((int)CZ_CLAMP((i64)a[0], (i64)CZ_LOG_ERR, (i64)CZ_LOG_DEBUG), p->id, "%s%s%s", strcmp(tag, p->id) ? tag : "",
           strcmp(tag, p->id) ? ": " : "", m);
    return 0;
}

SYS(console)
{
    char b[257];
    size_t n = a[1];
    for (u64 va = a[0]; n && !p->dying;) {
        size_t k = CZ_MIN(n, sizeof(b) - 1);
        if (copy_in(p, b, va, k) < 0)
            return -CZ_EINVAL;
        for (size_t i = 0; i < k; i++)
            if (!b[i])
                b[i] = '?';
        b[k] = 0;
        clean(b);
        cz_console_write(b, k);
        n -= k;
        va += k;
    }
    return 0;
}

SYS(time) { return (i64)cz_time_us(); }
SYS(wallclock) { return cz_wallclock_us(); }

SYS(info)
{
    us_info_t o = { .platform = cz_platform() };
    strlcpy(o.version, cz_os_version(), sizeof(o.version));
    strlcpy(o.build, cz_build_id(), sizeof(o.build));
    return OUT(a[0], o);
}

SYS(random)
{
    if (a[1] > 65536)
        return -CZ_EINVAL;
    for (u64 va = a[0], n = a[1]; n;) {
        size_t k;
        u8 *d = uptr(p, va, n, true, &k);
        if (!d)
            return -CZ_EINVAL;
        cz_random_bytes(d, k);
        va += k;
        n -= k;
    }
    return 0;
}

/* more heap: the pages follow the last ones */
SYS(grow)
{
    size_t n = CZ_ALIGN_UP(CZ_MIN(a[0], (u64)PROC_MEM_MAX + 1), (u64)CZ_PAGE);
    if (!proc_map(p, p->heap_end, n, CZ_PROT_R | CZ_PROT_W, NULL))
        return -CZ_ENOMEM;
    uintptr_t va = p->heap_end;
    p->heap_end += n;
    return (i64)va;
}

SYS(sleep)
{
    u64 now = cz_time_us(), dl = a[0] > ~0ull - now ? ~0ull : now + a[0];
    if (cz_thread_set_intr(true))
        cz_waitq_wait_until(&t->zzz, dl);
    cz_thread_set_intr(false);
    return 0;
}

SYS(yield) { cz_yield(); return 0; }

SYS(thread_create)
{
    us_thread_t c;
    IN(c, a[0]);
    c.name[sizeof(c.name) - 1] = 0;
    clean(c.name);
    /* cz__uthread(arg), arg = libcz's thread record */
    return proc_thread(p, p->thread_entry, c.arg, c.stack, c.prio, c.name, false);
}

SYS(thread_exit)
{
    if (t->kt == cz_thread_self() && p->th[t->tid - 1] == t && t->tid == 1 && !strcmp(t->name, "main"))
        return sys_exit(t, p, a);
    cz_thread_abort(t->kt, false);         /* leaves the loop */
    return 0;
}

/* wait for unpark: one call that came before counts too */
SYS(park)
{
    while (!t->token && cz_thread_set_intr(true))
        if (cz_waitq_wait_until(&t->wq, a[0]) < 0)
            break;
    cz_thread_set_intr(false);
    bool ok = t->token;
    t->token = false;
    return ok ? 0 : -CZ_ETIMEDOUT;
}

SYS(unpark)
{
    uthr_t *o = a[0] >= 1 && a[0] <= PROC_THREADS ? p->th[a[0] - 1] : NULL;
    if (!o)
        return -CZ_ENOENT;
    o->token = true;
    cz_waitq_wake_all(&o->wq);
    return 0;
}

/* ------------------------------------------------------------------ window -- */
SYS(ui_event)
{
    cz_ui_event_t ev;
    int r = cz_ui_get_event(&ev, (int)CZ_CLAMP((i64)a[1], (i64)-1, (i64)0x7fffffff));
    return copy_out(p, a[0], &ev, sizeof(ev)) < 0 ? -CZ_EINVAL : r;
}

SYS(ui_op)
{
    int v = (int)a[1];
    switch (a[0]) {
    case UI_OP_TICK: cz_ui_set_tick(v > 0 ? CZ_MAX(v, 5) : 0); return 0;
    case UI_OP_SHOULD_QUIT: return cz_ui_should_quit();
    case UI_OP_TEXT_INPUT: return cz_ui_set_text_input(v != 0);
    case UI_OP_POINTER: return cz_ui_set_pointer(v != 0);
    case UI_OP_FULLSCREEN: cz_ui_set_fullscreen(v != 0); return 0;
    case UI_OP_HOME: cz_ui_home(); return 0;
    case UI_OP_REDRAW: cz_ui_request_redraw(); return 0;
    case UI_OP_RUNNING: return cz_ui_running();
    case UI_OP_NAV_KEYS: return cz_ui_nav_keys_active();
    case UI_OP_PROGRESS_DONE: cz_ui_progress_done(); return 0;
    case UI_OP_DISPLAY_ON: return cz_display_is_on();
    case UI_OP_STATUSBAR: cz_ui_statusbar_draw(); return 0;
    case UI_OP_REFLOW: return cz_ui_set_reflow(v != 0);
    case UI_OP_LCD_VIEW: cz_ui_set_lcd_view(v, (int)a[2]); return 0;
    case UI_OP_WINDOW_FULL: return cz_ui_set_window_full(v != 0);
    default: return -CZ_EINVAL;
    }
}

SYS(ui_text)
{
    char s1[128], s2[256], s3[180];
    STR(s1, a[1]);
    clean(s1);
    s2[0] = 0;
    if (a[2])
        STR(s2, a[2]);
    clean(s2);
    int v = (int)a[3];
    switch (a[0]) {
    case UI_TEXT_TITLE: cz_ui_set_title(s1); return 0;
    case UI_TEXT_TOAST: cz_ui_toast(s1, CZ_CLAMP(v, 0, 10000)); return 0;
    case UI_TEXT_NOTIFY:                    /* the user sees who it is from */
        snprintf(s3, sizeof(s3), "%s%s%s", s1, s1[0] ? ": " : "", s2);
        cz_ui_notify(p->title, s3);
        return 0;
    case UI_TEXT_OSD: cz_ui_osd(s1, CZ_CLAMP(v, 0, 100), (int)CZ_CLAMP((i64)a[4], (i64)0, (i64)5000)); return 0;
    case UI_TEXT_PROGRESS: cz_ui_progress(s1, s2, CZ_CLAMP(v, -1, 100)); return 0;
    default: return -CZ_EINVAL;
    }
}

SYS(ui_theme)
{
    us_theme_t o;
    memset(&o, 0, sizeof(o));
    o.t = *cz_theme();
    o.current = cz_theme_current();
    o.naccents = CZ_MIN(cz_theme_accent_count(), US_ACCENTS);
    for (int i = 0; i < o.naccents; i++) {
        o.accent[i] = cz_theme_accent(i);
        strlcpy(o.name[i], cz_theme_accent_name(i), sizeof(o.name[i]));
    }
    return OUT(a[0], o);
}

/* title, items: "item\0value\0" n times (a value "\1": none), bytes, n, initial */
#define MENU_MAX   1000
#define MENU_BYTES (128u * 1024)
SYS(ui_menu)
{
    char title[128];
    STR(title, a[0]);
    size_t len = a[2], n = a[3];
    if (!n || n > MENU_MAX || len > MENU_BYTES)
        return -CZ_EINVAL;
    char *b = cz_malloc(len + 1);
    const char **v = cz_calloc(n * 2, sizeof(*v));
    i64 r = -CZ_ENOMEM;
    if (b && v) {
        r = copy_in(p, b, a[1], len);
        b[len] = 0;
        char *s = b, *end = b + len;
        for (size_t i = 0; i < n * 2 && r == 0; i++) {
            if (s >= end) {
                r = -CZ_EINVAL;
                break;
            }
            size_t j = i / 2 + (i & 1 ? n : 0);
            v[j] = (i & 1) && s[0] == 1 ? NULL : s;
            s += strlen(s) + 1;
        }
        if (r == 0)
            r = cz_ui_menu_ex(title, v, v + n, (int)n, (int)CZ_CLAMP((i64)a[4], (i64)0, (i64)n - 1));
    }
    cz_free(v);
    cz_free(b);
    return r;
}

SYS(ui_input)
{
    char title[128], prompt[256];
    STR(title, a[0]);
    STR(prompt, a[1]);
    size_t cap = CZ_MIN(a[3], 4096u);
    if (cap < 2)
        return -CZ_EINVAL;
    char *b = cz_calloc(1, cap);
    if (!b)
        return -CZ_ENOMEM;
    i64 r = copy_str(p, b, a[2], cap);
    if (r >= 0) {
        r = a[5] ? cz_ui_input_kana(title, prompt, b, cap) : cz_ui_input(title, prompt, b, cap, a[4] != 0);
        if (r >= 0 && copy_out(p, a[2], b, strlen(b) + 1) < 0)
            r = -CZ_EINVAL;
    }
    cz_secure_zero(b, cap);
    cz_free(b);
    return r;
}

SYS(ui_dialog)
{
    char title[128], *msg = cz_malloc(4096);
    i64 r = msg ? 0 : -CZ_ENOMEM;
    if (r == 0 && (copy_str(p, title, a[1], sizeof(title)) < 0 || copy_str(p, msg, a[2], 4096) < 0))
        r = -CZ_EINVAL;
    if (r == 0) {
        if (a[0] == UI_DLG_MESSAGE)
            cz_ui_message(title, msg);
        else
            r = a[0] == UI_DLG_CONFIRM_NO ? cz_ui_confirm_no(title, msg) : cz_ui_confirm(title, msg);
    }
    cz_free(msg);
    return r;
}

SYS(gfx_info)
{
    cz_gfx_ctx_t *c = cz_gfx_ctx_current();
    us_gfx_t o = { c->screen.width, c->screen.height, cz_gfx_scale_of(&c->screen), c->shadow != NULL, c->limit };
    return OUT(a[0], o);
}

/* one surface of the app into one of ours, of the same size: the rectangle, inside lim */
static int present(uproc_t *p, cz_gfx_t *g, u64 fb, const cz_rect_t *dirty, const cz_rect_t *lim)
{
    cz_rect_t r, b = { 0, 0, g->width, g->height };
    if (!cz_rect_intersect(&r, dirty, &b) || !cz_rect_intersect(&r, &r, lim))
        return 0;
    int s = cz_gfx_scale_of(g), st = cz_gfx_stride_of(g);
    size_t n = (size_t)(r.x1 - r.x0) * s * 2, row = (size_t)g->width * s * 2;
    for (int y = r.y0 * s; y < r.y1 * s; y++)
        if (copy_in(p, g->fb + y * st + r.x0 * s, fb + (size_t)y * row + (size_t)r.x0 * s * 2, n) < 0)
            return -CZ_EINVAL;
    cz_rect_union(&g->dirty, &r);
    return 0;
}

SYS(gfx_present)
{
    us_present_t u;
    IN(u, a[0]);
    cz_gfx_ctx_t *c = cz_gfx_ctx_current();
    if (u.w != c->screen.width || u.h != c->screen.height || u.scale != cz_gfx_scale_of(&c->screen) ||
        !u.sfb != !c->shadow)
        return -CZ_EAGAIN;                 /* the window changed: libcz makes new surfaces */
    gpu_picture_end(p);
    int r = present(p, &c->screen, u.fb, &u.dirty, &c->limit);
    if (r == 0 && c->shadow)
        r = present(p, &c->shadow->screen, u.sfb, &u.sdirty, &c->limit);
    cz_gfx_present();
    return r;
}

static cz_vfont_t *face(u64 role) { return role < CZ_VFONT_ROLES ? cz_vfont_get((int)role) : NULL; }

SYS(vfont_metrics)
{
    cz_vfont_t *f = face(a[0]);
    if (!f)
        return -CZ_ENOENT;
    int m[3] = { 0 }, px = (int)CZ_CLAMP((i64)a[1], (i64)1, (i64)512);
    if (a[2])
        cz_vfont_metrics(f, px, &m[0], &m[1], &m[2]);
    return a[2] ? OUT(a[2], m) : 0;
}

/* role, code point, px, us_glyph_t, coverage, its size.  1 = the face has it. */
SYS(vfont_glyph)
{
    cz_vfont_t *f = face(a[0]);
    if (!f || a[2] < 1 || a[2] > 512)
        return -CZ_ENOENT;
    cz_vglyph_t g = { 0 };
    bool ok = cz_vfont_glyph(f, (u32)a[1], (int)a[2], &g);
    us_glyph_t o = { g.w, g.h, g.left, g.top, g.adv64, g.glyph_index };
    size_t n = g.alpha ? (size_t)g.w * g.h : 0;
    if (OUT(a[3], o) < 0 || (n && n <= a[5] && copy_out(p, a[4], g.alpha, n) < 0))
        return -CZ_EINVAL;
    return n > a[5] ? -CZ_ENOSPC : ok;
}

/* ---------------------------------------------- files, settings, clipboard -- */
/* a path the app gives, checked; its own folder is made when it first writes there */
static int path_arg(uproc_t *p, u64 va, bool write, char *out)
{
    char in[CZ_PATH_MAX];
    if (copy_str(p, in, va, sizeof(in)) < 0)
        return -CZ_EINVAL;
    int r = policy_path(p->id, p->perms, in, write, out);
    if (r == 0 && write && policy_own(p->id, out)) {
        char d[64];
        snprintf(d, sizeof(d), CZ_ELF_APP_DIR "/data/%s", p->id);
        cz_mkdir_p(d);
    }
    return r;
}

SYS(open)
{
    char path[CZ_PATH_MAX];
    int fl = (int)a[1] & (CZ_O_WRONLY | CZ_O_RDWR | CZ_O_CREAT | CZ_O_TRUNC | CZ_O_APPEND | CZ_O_EXCL);
    int r = path_arg(p, a[0], fl != CZ_O_RDONLY, path);
    cz_file_t *f;
    if (r < 0 || (r = cz_open(path, fl, &f)) < 0)
        return r;
    return h_new(p, H_FILE, f);
}

static i64 file_io(uproc_t *p, u64 h, u64 va, u64 n, bool wr)
{
    GET(e, h, H_FILE);
    i64 done = 0;
    while (n && !p->dying) {
        size_t k;
        u8 *b = uptr(p, va, CZ_MIN(n, 1u << 20), !wr, &k);
        ssize_t r = !b ? -CZ_EINVAL : wr ? cz_write(e->p, b, k) : cz_read(e->p, b, k);
        if (r <= 0) {
            if (!done)
                done = r;
            break;
        }
        done += r;
        va += (u64)r;
        n -= (u64)r;
        if ((size_t)r < k)
            break;
    }
    h_put(e);
    return done;
}
SYS(read) { return file_io(p, a[0], a[1], a[2], false); }
SYS(write) { return file_io(p, a[0], a[1], a[2], true); }

SYS(seek)
{
    GET(e, a[0], H_FILE);
    i64 r = a[2] <= CZ_SEEK_END ? cz_seek(e->p, (i64)a[1], (int)a[2]) : -CZ_EINVAL;
    h_put(e);
    return r;
}
SYS(fsize) { GET(e, a[0], H_FILE); i64 r = cz_fsize(e->p); h_put(e); return r; }
SYS(fsync) { GET(e, a[0], H_FILE); i64 r = cz_fsync(e->p); h_put(e); return r; }
SYS(ftruncate) { GET(e, a[0], H_FILE); i64 r = cz_ftruncate(e->p, a[1]); h_put(e); return r; }
SYS(close) { return h_close(p, a[0]); }

SYS(opendir)
{
    char path[CZ_PATH_MAX];
    int r = path_arg(p, a[0], false, path);
    cz_dir_t *d;
    if (r < 0 || (r = cz_opendir(path, &d)) < 0)
        return r;
    return h_new(p, H_DIR, d);
}

SYS(readdir)
{
    GET(e, a[0], H_DIR);
    cz_dirent_t de;
    memset(&de, 0, sizeof(de));
    i64 r = cz_readdir(e->p, &de);
    h_put(e);
    if (r == 1 && OUT(a[1], de) < 0)
        r = -CZ_EINVAL;
    return r;
}

SYS(stat)
{
    char path[CZ_PATH_MAX];
    int r = path_arg(p, a[0], false, path);
    cz_stat_t st;
    memset(&st, 0, sizeof(st));
    if (r < 0 || (r = cz_stat(path, &st)) < 0)
        return r;
    return OUT(a[1], st);
}

SYS(path_op)
{
    char path[CZ_PATH_MAX];
    int r = path_arg(p, a[1], true, path);
    if (r < 0)
        return r;
    return a[0] == PATH_OP_UNLINK ? cz_unlink(path) : a[0] == PATH_OP_MKDIR ? cz_mkdir(path) : -CZ_EINVAL;
}

SYS(rename)
{
    char from[CZ_PATH_MAX], to[CZ_PATH_MAX];
    int r = path_arg(p, a[0], true, from);
    if (r < 0 || (r = path_arg(p, a[1], true, to)) < 0)
        return r;
    /* a whole folder of the app's could hold scripts it may not put elsewhere */
    cz_stat_t st;
    if (policy_own(p->id, from) != policy_own(p->id, to) && (r = cz_stat(from, &st)) == 0 && st.is_dir)
        r = -CZ_EPERM;
    return r < 0 ? r : cz_rename(from, to);
}

SYS(statfs)
{
    u64 v[2] = { 0 };
    int r = cz_statfs("/sd", &v[0], &v[1]);
    return r < 0 ? r : OUT(a[0], v);
}

SYS(setting_get)
{
    char k[64], full[64];
    STR(k, a[0]);
    int r = policy_setting(p->id, k, false, full, sizeof(full));
    if (r < 0)
        return r;
    const char *v = cz_setting_get(full, NULL);
    if (!v)
        return -CZ_ENOENT;
    size_t n = strlen(v) + 1;
    return n > a[2] ? -CZ_ENOSPC : copy_out(p, a[1], v, n);
}

#define SETTINGS_MAX 64                 /* keys per app: the table is never freed */
SYS(setting_set)
{
    char k[64], full[64], v[256];
    STR(k, a[0]);
    STR(v, a[1]);
    int r = policy_setting(p->id, k, true, full, sizeof(full));
    if (r < 0)
        return r;
    if (!cz_setting_get(full, NULL)) {
        size_t pre = strcspn(full, "/") + 1;
        const char *kk;
        int n = 0;
        for (int i = 0; cz_setting_at(i, &kk, NULL); i++)
            n += !strncmp(kk, full, pre);
        if (n >= SETTINGS_MAX)
            return -CZ_ENOSPC;
    }
    return cz_setting_set(full, v);
}

SYS(clip_set)
{
    NEED(CZ_PERM_CLIPBOARD);
    if (a[1] > CZ_CLIPBOARD_MAX)
        return -CZ_ENOSPC;
    char *b = cz_malloc(a[1] + 1);
    if (!b)
        return -CZ_ENOMEM;
    int r = copy_in(p, b, a[0], a[1]);
    if (r == 0)
        r = cz_clipboard_set(b, a[1]);
    cz_free(b);
    return r;
}

/* the length; with room for it also the text */
SYS(clip_get)
{
    NEED(CZ_PERM_CLIPBOARD);
    size_t n = 0;
    char *b = cz_clipboard_dup(&n);
    i64 r = (i64)n;
    if (b && a[1] > n && copy_out(p, a[0], b, n + 1) < 0)
        r = -CZ_EINVAL;
    cz_free(b);
    return r;
}

/* --------------------------------------------------- sound, sensors, power -- */
#define SND_MAX 4
SYS(snd_open)
{
    int n = 0;
    for (int i = 0; i < PROC_HANDLES; i++)
        n += p->h[i].type == H_SND;
    if (n >= SND_MAX)
        return -CZ_EBUSY;                  /* 8 in the whole system */
    cz_audio_stream_t *s;
    int r = cz_audio_stream_open(&s, p->id, (u32)CZ_MIN(a[0], 1000000u), (int)CZ_MIN(a[1], 100u),
                                 a[2] & CZ_AUDIO_STREAM_DUCK);
    return r < 0 ? r : h_new(p, H_SND, s);
}

/* handle, frames, count, channels as libcz knows them */
SYS(snd_write)
{
    if (a[3] < 1 || a[3] > 2 || a[2] > (1u << 24))
        return -CZ_EINVAL;
    GET(e, a[0], H_SND);
    size_t fb = a[3] * 2;
    i16 *b = cz_malloc(2048 * fb);
    i64 done = b ? 0 : -CZ_ENOMEM;
    for (u64 left = a[2], va = a[1]; b && left && !p->dying && !e->closing;) {
        size_t k = CZ_MIN(left, 2048u);
        int w = copy_in(p, b, va, k * fb) < 0 ? -CZ_EINVAL : cz_audio_stream_write(e->p, b, k);
        if (w <= 0) {
            if (!done)
                done = w;
            break;
        }
        done += w;
        left -= (u64)w;
        va += (u64)w * fb;
        if ((size_t)w < k)
            break;
    }
    cz_free(b);
    h_put(e);
    return done;
}

SYS(snd_op)
{
    if (a[1] == SND_OP_MAIN_VOLUME)
        return cz_audio_get_volume();
    if (a[1] == SND_OP_PHONES)
        return cz_audio_headphones();
    if (a[1] == SND_OP_MIC)
        return a[2] <= CZ_MIC_BLUETOOTH && cz_mic_available((int)a[2]);
    GET(e, a[0], H_SND);
    i64 r = 0;
    switch (a[1]) {
    case SND_OP_QUEUED: r = (i64)cz_audio_stream_queued(e->p); break;
    case SND_OP_FORMAT:
        /* a writer has the old number of channels in its hands */
        r = e->busy > 1 ? -CZ_EBUSY : cz_audio_stream_format(e->p, (u32)CZ_MIN(a[2], 1000000u), (int)CZ_MIN(a[3], 100u));
        break;
    case SND_OP_FLUSH: r = cz_audio_stream_flush(e->p); break;
    case SND_OP_PAUSE: r = cz_audio_stream_pause(e->p, a[2] != 0); break;
    case SND_OP_VOLUME: cz_audio_stream_set_volume(e->p, (int)CZ_MIN(a[2], 100u)); break;
    default: r = -CZ_EINVAL;
    }
    h_put(e);
    return r;
}

SYS(mic_open_1)
{
    NEED(CZ_PERM_MIC);
    if (p->mic || a[1] > CZ_MIC_BLUETOOTH)
        return p->mic ? -CZ_EBUSY : -CZ_EINVAL;
    int r = cz_mic_open((u32)CZ_MIN(a[0], 1000000u), (int)a[1]);
    p->mic = r >= 0;
    return r;
}

SYS(mic_read_1)
{
    if (!p->mic)
        return -CZ_EINVAL;
    size_t n = CZ_MIN(a[1], 4096u);
    i16 *b = cz_malloc(n * 2 + 2);
    if (!b)
        return -CZ_ENOMEM;
    int r = cz_mic_read(b, n, slice(a[2]));
    if (r > 0 && copy_out(p, a[0], b, (size_t)r * 2) < 0)
        r = -CZ_EINVAL;
    cz_free(b);
    return r;
}

SYS(mic_close_1)
{
    if (p->mic)
        cz_mic_close();
    p->mic = false;
    return 0;
}

SYS(imu_info)
{
    cz_imu_info_t i;
    cz_imu_info(&i);
    us_imu_t o;
    memset(&o, 0, sizeof(o));
    o.present = i.present;
    strlcpy(o.name, i.name ? i.name : "", sizeof(o.name));
    strlcpy(o.mag, i.mag_name ? i.mag_name : "", sizeof(o.mag));
    o.accel_g = i.accel_range_g;
    o.gyro_dps = i.gyro_range_dps;
    o.odr_hz = i.odr_hz;
    return OUT(a[0], o);
}
SYS(imu_open_1)
{
    if (p->imu >= 16)
        return -CZ_EBUSY;
    int r = cz_imu_open();
    p->imu += r >= 0;
    return r;
}
SYS(imu_read_1)
{
    if (!p->imu)
        return -CZ_EINVAL;
    cz_imu_sample_t s;
    memset(&s, 0, sizeof(s));
    int r = cz_imu_read(&s);
    return r < 0 ? r : OUT(a[0], s);
}
SYS(imu_close_1)
{
    if (p->imu) {
        p->imu--;
        cz_imu_close();
    }
    return 0;
}

SYS(cam_info)
{
    cz_camera_info_t i;
    cz_camera_info(&i);
    us_cam_t o;
    memset(&o, 0, sizeof(o));
    o.present = i.present;
    o.streaming = i.streaming && p->cam;
    strlcpy(o.sensor, i.sensor ? i.sensor : "", sizeof(o.sensor));
    o.raw_w = i.raw_w;
    o.raw_h = i.raw_h;
    if (p->cam) {
        o.width = i.width;
        o.height = i.height;
        o.format = i.format;
        o.fps = i.fps;
    }
    return OUT(a[0], o);
}

SYS(cam_open_1)
{
    NEED(CZ_PERM_CAMERA);
    if (p->cam)
        return -CZ_EBUSY;
    cz_camera_config_t c = { .width = (u16)a[0], .height = (u16)a[1], .format = (u8)a[2], .fps = (u8)a[3],
                             .hflip = a[4] & 1, .vflip = (a[4] >> 1) & 1 };
    int r = cz_camera_open(&c);
    p->cam = r >= 0;
    return r;
}

/* us_frame_t (in/out), pixels, room, timeout */
SYS(cam_frame_1)
{
    us_frame_t u;
    IN(u, a[0]);
    if (!p->cam)
        return -CZ_EINVAL;
    cz_camera_frame_t f;
    memset(&f, 0, sizeof(f));
    int r = u.capture ? cz_camera_capture(u.want_w, u.want_h, u.want_format, &f, slice(a[3]))
                      : cz_camera_frame(&f, slice(a[3]));
    if (r < 0)
        return r;
    size_t n = (size_t)f.stride * f.height;
    if (n > a[2])
        return -CZ_ENOSPC;
    u.width = f.width;
    u.height = f.height;
    u.format = f.format;
    u.luma = f.luma;
    u.gain_x256 = f.gain_x256;
    u.stride = f.stride;
    u.exposure_us = f.exposure_us;
    u.seq = f.seq;
    u.time_us = f.time_us;
    return copy_out(p, a[1], f.data, n) < 0 || OUT(a[0], u) < 0 ? -CZ_EINVAL : 0;
}

SYS(cam_close_1)
{
    if (p->cam)
        cz_camera_close();
    p->cam = false;
    return 0;
}

/* one thread at a time: a close must not pull the device from under a read */
SYS(mic_open) { cz_mutex_lock(&p->mic_mx); i64 r = sys_mic_open_1(t, p, a); cz_mutex_unlock(&p->mic_mx); return r; }
SYS(mic_read) { cz_mutex_lock(&p->mic_mx); i64 r = sys_mic_read_1(t, p, a); cz_mutex_unlock(&p->mic_mx); return r; }
SYS(mic_close) { cz_mutex_lock(&p->mic_mx); i64 r = sys_mic_close_1(t, p, a); cz_mutex_unlock(&p->mic_mx); return r; }
SYS(imu_open) { cz_mutex_lock(&p->imu_mx); i64 r = sys_imu_open_1(t, p, a); cz_mutex_unlock(&p->imu_mx); return r; }
SYS(imu_read) { cz_mutex_lock(&p->imu_mx); i64 r = sys_imu_read_1(t, p, a); cz_mutex_unlock(&p->imu_mx); return r; }
SYS(imu_close) { cz_mutex_lock(&p->imu_mx); i64 r = sys_imu_close_1(t, p, a); cz_mutex_unlock(&p->imu_mx); return r; }
SYS(cam_open) { cz_mutex_lock(&p->cam_mx); i64 r = sys_cam_open_1(t, p, a); cz_mutex_unlock(&p->cam_mx); return r; }
SYS(cam_frame) { cz_mutex_lock(&p->cam_mx); i64 r = sys_cam_frame_1(t, p, a); cz_mutex_unlock(&p->cam_mx); return r; }
SYS(cam_close) { cz_mutex_lock(&p->cam_mx); i64 r = sys_cam_close_1(t, p, a); cz_mutex_unlock(&p->cam_mx); return r; }

SYS(battery)
{
    cz_battery_t b;
    memset(&b, 0, sizeof(b));
    int r = cz_battery_get(&b);
    return r < 0 ? r : OUT(a[0], b);
}

SYS(pm_op)
{
    int i = a[1] == CZ_PM_HOLD_DISPLAY;
    switch (a[0]) {
    case PM_OP_STATE: return cz_pm_state();
    case PM_OP_MHZ: return cz_pm_cpu_mhz();
    case PM_OP_BOOST: cz_pm_request_boost((int)CZ_MIN(a[1], 5000u)); return 0;
    case PM_OP_HOLD:
        if ((a[1] != CZ_PM_HOLD_CPU && a[1] != CZ_PM_HOLD_DISPLAY) || p->hold[i] >= 100)
            return -CZ_EINVAL;
        p->hold[i]++;
        cz_pm_hold((int)a[1]);
        return 0;
    case PM_OP_RELEASE:
        if ((a[1] != CZ_PM_HOLD_CPU && a[1] != CZ_PM_HOLD_DISPLAY) || !p->hold[i])
            return -CZ_EINVAL;
        p->hold[i]--;
        cz_pm_release((int)a[1]);
        return 0;
    default: return -CZ_EINVAL;
    }
}

void sys_close_devices(uproc_t *p)
{
    gpu_close(p);
    if (p->mic)
        cz_mic_close();
    if (p->cam)
        cz_camera_close();
    for (; p->imu; p->imu--)
        cz_imu_close();
    for (; p->hold[0]; p->hold[0]--)
        cz_pm_release(CZ_PM_HOLD_CPU);
    for (; p->hold[1]; p->hold[1]--)
        cz_pm_release(CZ_PM_HOLD_DISPLAY);
}

/* ----------------------------------------------------------------- network -- */
#define ADDRS 4
#define NET_TIMEOUT 30000               /* longest connection attempt */
static int net_ms(u64 v) { return (i64)v < 0 || v > NET_TIMEOUT ? NET_TIMEOUT : (int)v; }

/* The device's own services (the SSH server) are not for apps. */
static int addr_ok(const cz_ipaddr_t *ip) { return cz_net_is_own(ip) ? -CZ_EPERM : 0; }

/* A name, resolved and checked here once: what is checked is what is used. */
static int resolve(const char *host, int family, cz_ipaddr_t *ip, int max, int ms)
{
    int n = cz_dns_resolve_all(host, family, ip, max, ms);
    for (int i = 0; i < n; i++)
        if (addr_ok(&ip[i]) < 0)
            return -CZ_EPERM;
    return n ? n : -CZ_ENOENT;
}

SYS(net_info)
{
    NEED(CZ_PERM_NET);
    cz_netinfo_t i;
    cz_netinfo6_t i6;
    memset(&i, 0, sizeof(i));
    memset(&i6, 0, sizeof(i6));
    int r = cz_net_info(&i);
    memset(i.mac, 0, sizeof(i.mac));       /* the same everywhere: not for apps */
    if (a[1]) {
        r = cz_net_info6(&i6);
        return r < 0 ? r : OUT(a[1], i6);
    }
    return r < 0 ? r : OUT(a[0], i);
}

SYS(net_wait) { NEED(CZ_PERM_NET); return a[0] ? cz_net_wait_ip(slice(a[1])) : cz_net_wait_any(slice(a[1])); }

SYS(dns)
{
    NEED(CZ_PERM_NET);
    char host[256];
    STR(host, a[0]);
    cz_ipaddr_t ip[ADDRS];
    memset(ip, 0, sizeof(ip));
    int n = cz_dns_resolve_all(host, (int)a[1], ip, (int)CZ_CLAMP((i64)a[3], (i64)1, (i64)ADDRS), net_ms(a[4]));
    if (n > 0 && copy_out(p, a[2], ip, (size_t)n * sizeof(ip[0])) < 0)
        return -CZ_EINVAL;
    return n;
}

SYS(ping)
{
    NEED(CZ_PERM_NET);
    cz_ipaddr_t ip;
    IN(ip, a[0]);
    u32 rtt = 0;
    int r = cz_ping_ip(&ip, net_ms(a[1]), &rtt);
    return r < 0 ? r : OUT(a[2], rtt);
}

/* host or (host 0) one address, port, timeout */
SYS(tcp_connect)
{
    NEED(CZ_PERM_NET);
    cz_ipaddr_t ip[ADDRS];
    int n = 1, ms = net_ms(a[3]);
    u64 end = cz_time_ms() + (u64)ms;
    if (a[0]) {
        char host[256];
        STR(host, a[0]);
        n = resolve(host, 0, ip, ADDRS, ms);
    } else {
        IN(ip[0], a[1]);
        n = addr_ok(&ip[0]) < 0 ? -CZ_EPERM : 1;
    }
    if (n < 0 || !a[2] || a[2] > 65535)
        return n < 0 ? n : -CZ_EINVAL;
    int r = -CZ_ETIMEDOUT;
    cz_sock_t *s = NULL;
    for (int i = 0; i < n && !p->dying && cz_time_ms() < end; i++) {
        int left = (int)(end - cz_time_ms());
        r = cz_tcp_connect_ip(&ip[i], (u16)a[2], i + 1 < n ? CZ_MIN(left, 5000) : left, &s);
        if (r == 0)
            return h_new(p, H_SOCK, s);
    }
    return r;
}

SYS(tcp_listen)
{
    NEED(CZ_PERM_NET);
    if (a[0] < 1024 || a[0] > 65535)
        return a[0] && a[0] < 1024 ? -CZ_EPERM : -CZ_EINVAL;
    cz_sock_t *s;
    int r = cz_tcp_listen((u16)a[0], (int)CZ_CLAMP((i64)a[1], (i64)1, (i64)8), &s);
    return r < 0 ? r : h_new(p, H_SOCK, s);
}

SYS(tcp_accept)
{
    GET(e, a[0], H_SOCK);
    cz_sock_t *s;
    int r = cz_tcp_accept(e->p, &s, (int)(i64)a[1]);
    h_put(e);
    return r < 0 ? r : h_new(p, H_SOCK, s);
}

SYS(sock_read)
{
    size_t k;
    u8 *b = a[2] ? uptr(p, a[1], a[2], true, &k) : NULL;
    if (!b)
        return a[2] ? -CZ_EINVAL : 0;
    GET(e, a[0], H_SOCK);
    i64 r = cz_sock_read(e->p, b, k, (int)(i64)a[3]);
    h_put(e);
    return r;
}

SYS(sock_write)
{
    GET(e, a[0], H_SOCK);
    u64 left = a[2], va = a[1];
    i64 r = 0;
    while (left && r >= 0) {
        size_t k = 0;
        u8 *b = uptr(p, va, left, false, &k);
        r = !b ? -CZ_EINVAL : e->closing ? -CZ_ECLOSED : cz_sock_write(e->p, b, k);
        va += k;
        left -= CZ_MIN(k, left);
    }
    h_put(e);
    return r < 0 ? r : (i64)a[2];
}

SYS(sock_op)
{
    if (a[1] == SOCK_OP_ABORT) {
        GET(e, a[0], H_SOCK);
        cz_sock_t *s = e->p;
        e->p = NULL;
        e->closing = true;
        cz_sock_abort(s);
        h_put(e);
        return 0;
    }
    GET(e, a[0], H_SOCK);
    i64 r = -CZ_EINVAL;
    switch (a[1]) {
    case SOCK_OP_AVAIL: r = (i64)cz_sock_avail(e->p); break;
    case SOCK_OP_NODELAY: r = cz_sock_set_nodelay(e->p, a[2] != 0); break;
    case SOCK_OP_KEEPALIVE: r = cz_sock_set_keepalive(e->p, (int)CZ_MIN(a[2], 86400u)); break;
    case SOCK_OP_SHUTDOWN: r = cz_sock_shutdown(e->p); break;
    }
    h_put(e);
    return r;
}

SYS(sock_addr)
{
    GET(e, a[0], H_SOCK);
    us_addr_t o;
    memset(&o, 0, sizeof(o));
    int r = a[1] ? cz_sock_local_ip(e->p, &o.ip, &o.port) : cz_sock_peer_ip(e->p, &o.ip, &o.port);
    h_put(e);
    return r < 0 ? r : OUT(a[2], o);
}

SYS(udp_open)
{
    NEED(CZ_PERM_NET);
    if (a[0] > 65535 || (a[0] && a[0] < 1024))
        return a[0] < 1024 ? -CZ_EPERM : -CZ_EINVAL;
    cz_udp_t *u;
    int r = cz_udp_open((u16)a[0], &u);
    return r < 0 ? r : h_new(p, H_UDP, u);
}

SYS(udp_send)
{
    us_addr_t to;
    IN(to, a[1]);
    if (a[3] > 65507)
        return -CZ_EINVAL;
    if (addr_ok(&to.ip) < 0)
        return -CZ_EPERM;
    u8 *b = cz_malloc(a[3] + 1);
    if (!b)
        return -CZ_ENOMEM;
    i64 r = copy_in(p, b, a[2], a[3]);
    handle_t *e = r == 0 ? h_get(p, a[0], H_UDP) : NULL;
    if (e) {
        r = cz_udp_sendto_ip(e->p, &to.ip, to.port, b, a[3]);
        h_put(e);
    } else {
        r = -CZ_EINVAL;
    }
    cz_free(b);
    return r;
}

SYS(udp_recv)
{
    size_t n = CZ_MIN(a[2], 65536u);
    u8 *b = cz_malloc(n + 1);
    if (!b)
        return -CZ_ENOMEM;
    i64 r = -CZ_EINVAL;
    us_addr_t o;
    memset(&o, 0, sizeof(o));
    handle_t *e = h_get(p, a[0], H_UDP);
    if (e) {
        r = cz_udp_recvfrom_ip(e->p, b, n, &o.ip, &o.port, (int)(i64)a[4]);
        h_put(e);
    }
    if (r >= 0 && (copy_out(p, a[1], b, (size_t)r) < 0 || (a[3] && OUT(a[3], o) < 0)))
        r = -CZ_EINVAL;
    cz_free(b);
    return r;
}

/* host, port, flags, timeout, error text, its room */
static i64 tls_err(uproc_t *p, i64 r, const char *why, u64 va, u64 room)
{
    size_t n = strlen(why) + 1;
    if (va && n <= room)
        copy_out(p, va, why, n);
    return r;
}

SYS(tls_connect)
{
    NEED(CZ_PERM_NET);
    char host[256];
    STR(host, a[0]);
    if (!a[1] || a[1] > 65535)
        return -CZ_EINVAL;
    cz_ipaddr_t ip[ADDRS];
    int ms = net_ms(a[3]);
    int n = resolve(host, 0, ip, ADDRS, ms);
    if (n < 0)
        return tls_err(p, n, n == -CZ_EPERM ? "this device's own address" : "cannot resolve the name", a[4], a[5]);
    cz_tls_t *s = NULL;
    int fl = (int)a[2] & (CZ_TLS_INSECURE | CZ_TLS_NO_TIME | CZ_TLS_NO_13 | CZ_TLS_NO_12);
    int r = cz_tls_connect_ips(host, ip, n, (u16)a[1], fl, ms, &s);
    if (r < 0)
        return tls_err(p, r, cz_tls_last_error(), a[4], a[5]);
    return h_new(p, H_TLS, s);
}

/* One thread at a time may use a TLS connection. */
#define GET_TLS(e, h) GET(e, h, H_TLS); if (e->busy > 1) { h_put(e); return -CZ_EBUSY; }

SYS(tls_read)
{
    size_t k;
    u8 *b = a[2] ? uptr(p, a[1], a[2], true, &k) : NULL;
    if (!b)
        return a[2] ? -CZ_EINVAL : 0;
    GET_TLS(e, a[0]);
    i64 r = cz_tls_read(e->p, b, k, slice(a[3]));
    h_put(e);
    return r;
}

SYS(tls_write)
{
    GET_TLS(e, a[0]);
    u64 left = a[2], va = a[1];
    i64 r = 0;
    while (left && r >= 0 && !p->dying) {
        size_t k = 0;
        u8 *b = uptr(p, va, CZ_MIN(left, 16384u), false, &k);
        r = !b ? -CZ_EINVAL : cz_tls_write(e->p, b, k);
        va += k;
        left -= CZ_MIN(k, left);
    }
    h_put(e);
    return r < 0 ? r : (i64)a[2];
}

SYS(tls_flush) { GET_TLS(e, a[0]); i64 r = cz_tls_flush(e->p); h_put(e); return r; }

SYS(tls_info)
{
    GET_TLS(e, a[0]);
    cz_tls_info_t o;
    memset(&o, 0, sizeof(o));
    int r = cz_tls_info(e->p, &o);
    h_put(e);
    return r < 0 ? r : OUT(a[1], o);
}


/* ----------------------------------------------------------------- the V3D -- */
#define GPU(name) SYS(name) { NEED(CZ_PERM_GPU); return sys_gpu(p, USYS_##name, a); }
GPU(gpu_open) GPU(gpu_mem) GPU(gpu_draw) GPU(gpu_rt) GPU(gpu_shader) GPU(gpu_pass) GPU(gpu_tex) GPU(gpu_tex_write) GPU(gpu_show)
SYS(gpu_allowed) { NEED(CZ_PERM_GPU); return p->extended_gl; }
GPU(gpu_ssbo) GPU(gpu_link) GPU(gpu_linked)

/* ---------------------------------------------------------------- dispatch -- */
#define ROW_N(n) [USYS_##n] = { sys_##n, false },
#define ROW_B(n) [USYS_##n] = { sys_##n, true },
static const struct {
    i64 (*fn)(uthr_t *t, uproc_t *p, const u64 *a);
    bool blocks;
} table[USYS_COUNT] = { USYS_LIST(ROW_N, ROW_B) };

void sys_call(uthr_t *t)
{
    uproc_t *p = t->p;
    u64 nr = t->u.x[8];
    i64 r = -CZ_ENOSYS;
    if (nr < USYS_COUNT) {
        cz_user_call(&t->trip, table[nr].blocks, table[nr].blocks && nr != USYS_yield);
        u64 a[6];
        memcpy(a, t->u.x, sizeof(a));
        if (table[nr].blocks)
            cz_mutex_unlock(&p->run);
        r = table[nr].fn(t, p, a);
        if (table[nr].blocks)
            cz_mutex_lock(&p->run);
    }
    t->u.x[0] = (u64)r;
}
