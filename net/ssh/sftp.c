/* File transfer over SSH:
 *  - an SFTP version 3 server (draft-ietf-secsh-filexfer-02, as OpenSSH speaks
 *    it, with the posix-rename, statvfs and fsync @openssh.com extensions),
 *    run as the "sftp" subsystem of a session channel; OpenSSH's scp (9.0 and
 *    later) uses it too;
 *  - the classic scp protocol ("scp -t" sink / "scp -f" source, what
 *    `scp -O` and older clients run as a remote command).
 * Both speak binary on the channel's byte stream (tty->read / tty->write).
 * Portable: files go through ssh_os_f* (os_cz.c: the VFS;
 * tests/host/ssh/os_posix.c: POSIX, for the OpenSSH interop tests).
 *
 * Paths: the client sees absolute '/' paths; `root` is prepended to get the
 * real path ("" on the device, a sandbox directory in the host tests), and
 * relative paths start at `home` (the shell's /sd on the device).        */
#include "ssh_int.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FXP_INIT = 1, FXP_VERSION, FXP_OPEN, FXP_CLOSE, FXP_READ, FXP_WRITE, FXP_LSTAT, FXP_FSTAT,
    FXP_SETSTAT, FXP_FSETSTAT, FXP_OPENDIR, FXP_READDIR, FXP_REMOVE, FXP_MKDIR, FXP_RMDIR,
    FXP_REALPATH, FXP_STAT, FXP_RENAME, FXP_READLINK, FXP_SYMLINK,
    FXP_STATUS = 101, FXP_HANDLE, FXP_DATA, FXP_NAME, FXP_ATTRS,
    FXP_EXTENDED = 200, FXP_EXTENDED_REPLY,
};
enum { FX_OK, FX_EOF, FX_NO_SUCH_FILE, FX_PERMISSION_DENIED, FX_FAILURE, FX_BAD_MESSAGE,
       FX_NO_CONNECTION, FX_CONNECTION_LOST, FX_OP_UNSUPPORTED };
enum { ATTR_SIZE = 1, ATTR_UIDGID = 2, ATTR_PERMISSIONS = 4, ATTR_ACMODTIME = 8 };
#define ATTR_EXTENDED 0x80000000u
enum { PF_READ = 1, PF_WRITE = 2, PF_APPEND = 4, PF_CREAT = 8, PF_TRUNC = 0x10, PF_EXCL = 0x20 };

#define SFTP_MAX_PKT  (256 * 1024 + 1024)   /* OpenSSH's limit too */
#define SFTP_MAX_READ (64 * 1024)
#define SFTP_HANDLES  16
#define SFTP_PATH     512
#define MODE_DIR      0040755u
#define MODE_FILE     0100644u

/* ---- shared helpers ------------------------------------------------------------------ */
static int rd_full(cz_tty_t *t, void *buf, size_t n)
{
    u8 *p = buf;
    while (n) {
        int r = t->read(t, p, n, -1);
        if (r < 0)
            return r;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int wr(cz_tty_t *t, const void *buf, size_t n)
{
    return n ? (t->write(t, buf, n) < 0 ? -CZ_ECLOSED : 0) : 0;
}

/* Normalise `p` (relative to `base` unless absolute) into an absolute path
 * without ".", ".." or empty components.  false if it does not fit. */
static bool norm_path(const char *base, const char *p, char *out, size_t outlen)
{
    char tmp[SFTP_PATH * 2];
    if (p[0] == '/')
        snprintf(tmp, sizeof(tmp), "%s", p);
    else if (snprintf(tmp, sizeof(tmp), "%s/%s", base, p) >= (int)sizeof(tmp))
        return false;
    size_t o = 0;
    out[o] = 0;
    for (char *s = tmp; *s;) {
        while (*s == '/')
            s++;
        char *e = s;
        while (*e && *e != '/')
            e++;
        size_t n = (size_t)(e - s);
        if (n == 0 || (n == 1 && s[0] == '.')) {
            /* skip */
        } else if (n == 2 && s[0] == '.' && s[1] == '.') {
            while (o > 0 && out[o - 1] != '/')
                o--;
            if (o > 0)
                o--;
            out[o] = 0;
        } else {
            if (o + 1 + n + 1 > outlen)
                return false;
            out[o++] = '/';
            memcpy(out + o, s, n);
            o += n;
            out[o] = 0;
        }
        s = e;
    }
    if (o == 0) {
        if (outlen < 2)
            return false;
        out[0] = '/';
        out[1] = 0;
    }
    return true;
}

static bool real_path(const char *root, const char *abs, char *out, size_t outlen)
{
    if (!root[0])
        return snprintf(out, outlen, "%s", abs) < (int)outlen;
    return snprintf(out, outlen, "%s%s", root, strcmp(abs, "/") ? abs : "") < (int)outlen;
}

static const char *err_text(int e)
{
    switch (-e) {
    case CZ_ENOENT: return "No such file or directory";
    case CZ_EEXIST: return "File exists";
    case CZ_EISDIR: return "Is a directory";
    case CZ_ENOTDIR: return "Not a directory";
    case CZ_EPERM: return "Permission denied";
    case CZ_ENOSPC: return "No space left on device";
    case CZ_EBUSY: return "Directory not empty or busy";
    case CZ_EINVAL: return "Invalid argument";
    case CZ_ENOMEM: return "Out of memory";
    case CZ_ENOSYS: return "Operation not supported";
    default: return "Input/output error";
    }
}

/* "2026-12-22 03:30" (UTC) */
static void fmt_time(char *out, size_t len, i64 t)
{
    if (t <= 0) {
        snprintf(out, len, "%-16s", "-");
        return;
    }
    i64 days = t / 86400, sec = t % 86400;
    /* civil_from_days (H. Hinnant) */
    i64 z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    i64 doe = z - era * 146097;
    i64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    i64 y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    i64 mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    snprintf(out, len, "%04d-%02d-%02d %02d:%02d", (int)(y + (m <= 2)), (int)m, (int)d, (int)(sec / 3600),
             (int)(sec / 60 % 60));
}

/* ======================================================================================
 * SFTP
 * ====================================================================================== */
typedef struct {
    bool used, dir;
    u8   gen;
    ssh_ofile_t *f;
    ssh_odir_t  *d;
    char path[SFTP_PATH];       /* real path (fsetstat by path) */
} hnd_t;

typedef struct {
    cz_tty_t *t;
    const char *root;
    char home[SFTP_PATH];
    ssh_buf_t out;
    size_t hdr;                 /* where the current reply started */
    u32 id;
    hnd_t h[SFTP_HANDLES];
    u64 rx, tx;
    u32 files_in, files_out;
} sftp_t;

static void begin(sftp_t *s, u8 type)
{
    s->out.len = 0;
    s->out.err = false;
    ssh_put_u32(&s->out, 0);
    ssh_put_u8(&s->out, type);
    if (type != FXP_VERSION)
        ssh_put_u32(&s->out, s->id);
}

static void put_u64(ssh_buf_t *b, u64 v)
{
    ssh_put_u32(b, (u32)(v >> 32));
    ssh_put_u32(b, (u32)v);
}

static u64 get_u64(ssh_rd_t *r)
{
    u64 hi = ssh_get_u32(r);
    return hi << 32 | ssh_get_u32(r);
}

static int send_reply(sftp_t *s)
{
    if (s->out.err)
        return -CZ_ENOMEM;
    u32 n = (u32)(s->out.len - 4);
    s->out.p[0] = (u8)(n >> 24);
    s->out.p[1] = (u8)(n >> 16);
    s->out.p[2] = (u8)(n >> 8);
    s->out.p[3] = (u8)n;
    return wr(s->t, s->out.p, s->out.len);
}

static int status(sftp_t *s, u32 code, const char *msg)
{
    static const char *const def[] = { "Success", "End of file", "No such file", "Permission denied",
                                       "Failure", "Bad message", "No connection", "Connection lost",
                                       "Operation unsupported" };
    begin(s, FXP_STATUS);
    ssh_put_u32(&s->out, code);
    ssh_put_cstr(&s->out, msg ? msg : code < 9 ? def[code] : "");
    ssh_put_cstr(&s->out, "en");
    return send_reply(s);
}

static int status_err(sftp_t *s, int e)
{
    if (e >= 0)
        return status(s, FX_OK, NULL);
    u32 code = e == -CZ_ENOENT ? FX_NO_SUCH_FILE : e == -CZ_EPERM ? FX_PERMISSION_DENIED
             : e == -CZ_ENOSYS ? FX_OP_UNSUPPORTED : FX_FAILURE;
    return status(s, code, err_text(e));
}

static void put_attrs(ssh_buf_t *b, const ssh_fattr_t *a)
{
    ssh_put_u32(b, ATTR_SIZE | ATTR_UIDGID | ATTR_PERMISSIONS | ATTR_ACMODTIME);
    put_u64(b, a->size);
    ssh_put_u32(b, 0);
    ssh_put_u32(b, 0);
    ssh_put_u32(b, a->is_dir ? MODE_DIR : MODE_FILE);
    ssh_put_u32(b, (u32)a->mtime);
    ssh_put_u32(b, (u32)a->mtime);
}

typedef struct {
    u32 flags;
    u64 size;
    u32 mtime;
} attrs_in_t;

static bool get_attrs(ssh_rd_t *r, attrs_in_t *a)
{
    memset(a, 0, sizeof(*a));
    a->flags = ssh_get_u32(r);
    if (a->flags & ATTR_SIZE)
        a->size = get_u64(r);
    if (a->flags & ATTR_UIDGID) {
        ssh_get_u32(r);
        ssh_get_u32(r);
    }
    if (a->flags & ATTR_PERMISSIONS)
        ssh_get_u32(r);
    if (a->flags & ATTR_ACMODTIME) {
        ssh_get_u32(r);
        a->mtime = ssh_get_u32(r);
    }
    if (a->flags & ATTR_EXTENDED) {
        u32 n = ssh_get_u32(r);
        size_t l;
        for (u32 i = 0; i < n && !r->err; i++) {
            ssh_get_str(r, &l);
            ssh_get_str(r, &l);
        }
    }
    return !r->err;
}

/* Reads a path string and gives the client-visible absolute path and the real one. */
static bool get_path(sftp_t *s, ssh_rd_t *r, char *abs, char *real)
{
    size_t n;
    const u8 *p = ssh_get_str(r, &n);
    if (r->err || n >= SFTP_PATH || memchr(p, 0, n))
        return false;
    char tmp[SFTP_PATH];
    memcpy(tmp, p, n);
    tmp[n] = 0;
    return norm_path(s->home, n ? tmp : ".", abs, SFTP_PATH) && real_path(s->root, abs, real, SFTP_PATH);
}

static hnd_t *get_handle(sftp_t *s, ssh_rd_t *r, bool dir)
{
    size_t n;
    const u8 *p = ssh_get_str(r, &n);
    if (r->err || n != 4)
        return NULL;
    u32 idx = (u32)p[0] << 8 | p[1];
    if (idx >= SFTP_HANDLES || !s->h[idx].used || s->h[idx].gen != p[2] || p[3] != 'h' || s->h[idx].dir != dir)
        return NULL;
    return &s->h[idx];
}

static int new_handle(sftp_t *s, bool dir, const char *real, void *obj)
{
    for (int i = 0; i < SFTP_HANDLES; i++) {
        hnd_t *h = &s->h[i];
        if (h->used)
            continue;
        h->used = true;
        h->dir = dir;
        h->gen++;
        h->f = dir ? NULL : obj;
        h->d = dir ? obj : NULL;
        snprintf(h->path, sizeof(h->path), "%s", real);
        u8 id[4] = { (u8)(i >> 8), (u8)i, h->gen, 'h' };
        begin(s, FXP_HANDLE);
        ssh_put_str(&s->out, id, 4);
        return send_reply(s);
    }
    if (dir)
        ssh_os_closedir(obj);
    else
        ssh_os_fclose(obj);
    return status(s, FX_FAILURE, "Too many open files");
}

static int close_handle(hnd_t *h)
{
    int r = 0;
    if (h->dir)
        ssh_os_closedir(h->d);
    else
        r = ssh_os_fclose(h->f);
    h->used = false;
    h->f = NULL;
    h->d = NULL;
    return r;
}

static int apply_attrs(const char *real, ssh_ofile_t *f, const attrs_in_t *a)
{
    int r = 0;
    if (a->flags & ATTR_SIZE) {
        if (f) {
            r = ssh_os_ftruncate(f, a->size);
        } else {
            ssh_ofile_t *g;
            r = ssh_os_fopen(real, SSH_FO_WRITE, &g);
            if (r == 0) {
                r = ssh_os_ftruncate(g, a->size);
                ssh_os_fclose(g);
            }
        }
        if (r < 0)
            return r;
    }
    if (a->flags & ATTR_ACMODTIME) {
        r = ssh_os_set_mtime(real, (i64)a->mtime);
        if (r == -CZ_ENOSYS)        /* FAT via the VFS keeps its own times */
            r = 0;
    }
    /* permissions and owners: the file systems have none; accepted */
    return r;
}

static void longname(char *out, size_t len, const char *name, const ssh_fattr_t *a)
{
    char tm[24];
    fmt_time(tm, sizeof(tm), a->mtime);
    snprintf(out, len, "%s    1 user     user     %10llu %s %s", a->is_dir ? "drwxr-xr-x" : "-rw-r--r--",
             (unsigned long long)a->size, tm, name);
}

static int do_readdir(sftp_t *s, hnd_t *h)
{
    begin(s, FXP_NAME);
    size_t count_at = s->out.len;
    ssh_put_u32(&s->out, 0);
    u32 count = 0;
    char *name = malloc(256 + 320);
    if (!name)
        return status(s, FX_FAILURE, "Out of memory");
    char *ln = name + 256;
    while (count < 64 && s->out.len < 16 * 1024) {
        ssh_fattr_t a;
        int r = ssh_os_readdir(h->d, name, 256, &a);
        if (r < 0) {
            free(name);
            return count ? send_reply(s) : status_err(s, r);
        }
        if (r == 0)
            break;
        ssh_put_cstr(&s->out, name);
        longname(ln, 320, name, &a);
        ssh_put_cstr(&s->out, ln);
        put_attrs(&s->out, &a);
        count++;
    }
    free(name);
    if (!count)
        return status(s, FX_EOF, NULL);
    s->out.p[count_at] = (u8)(count >> 24);
    s->out.p[count_at + 1] = (u8)(count >> 16);
    s->out.p[count_at + 2] = (u8)(count >> 8);
    s->out.p[count_at + 3] = (u8)count;
    return send_reply(s);
}

static int do_read(sftp_t *s, hnd_t *h, u64 off, u32 len)
{
    if (len > SFTP_MAX_READ)
        len = SFTP_MAX_READ;
    begin(s, FXP_DATA);
    size_t at = s->out.len;
    ssh_put_u32(&s->out, 0);
    if (!ssh_buf_reserve(&s->out, len))
        return status(s, FX_FAILURE, "Out of memory");
    int n = ssh_os_fread(h->f, off, s->out.p + s->out.len, len);
    if (n < 0)
        return status_err(s, n);
    if (n == 0)
        return status(s, FX_EOF, NULL);
    s->out.len += (size_t)n;
    s->out.p[at] = (u8)((u32)n >> 24);
    s->out.p[at + 1] = (u8)((u32)n >> 16);
    s->out.p[at + 2] = (u8)((u32)n >> 8);
    s->out.p[at + 3] = (u8)n;
    s->tx += (u64)n;
    return send_reply(s);
}

static int do_extended(sftp_t *s, ssh_rd_t *r)
{
    size_t n;
    const u8 *name = ssh_get_str(r, &n);
    if (r->err)
        return status(s, FX_BAD_MESSAGE, NULL);
    char a1[SFTP_PATH], r1[SFTP_PATH], a2[SFTP_PATH], r2[SFTP_PATH];
    if (ssh_str_is(name, n, "posix-rename@openssh.com")) {
        if (!get_path(s, r, a1, r1) || !get_path(s, r, a2, r2))
            return status(s, FX_BAD_MESSAGE, NULL);
        ssh_fattr_t a;
        if (ssh_os_stat(r2, &a) == 0 && strcmp(r1, r2)) {
            if (a.is_dir)
                return status_err(s, -CZ_EISDIR);
            int e = ssh_os_remove(r2);
            if (e < 0)
                return status_err(s, e);
        }
        return status_err(s, strcmp(r1, r2) ? ssh_os_rename(r1, r2) : 0);
    }
    if (ssh_str_is(name, n, "statvfs@openssh.com")) {
        if (!get_path(s, r, a1, r1))
            return status(s, FX_BAD_MESSAGE, NULL);
        u64 total, avail;
        int e = ssh_os_statfs(r1, &total, &avail);
        if (e < 0)
            return status_err(s, e);
        begin(s, FXP_EXTENDED_REPLY);
        const u64 bs = 4096;
        u64 v[11] = { bs, bs, total / bs, avail / bs, avail / bs, 0, 0, 0, 0, 0, 255 };
        for (int i = 0; i < 11; i++)
            put_u64(&s->out, v[i]);
        return send_reply(s);
    }
    if (ssh_str_is(name, n, "fsync@openssh.com")) {
        hnd_t *h = get_handle(s, r, false);
        return h ? status_err(s, ssh_os_fsync(h->f)) : status(s, FX_FAILURE, "Invalid handle");
    }
    return status(s, FX_OP_UNSUPPORTED, NULL);
}

static int dispatch(sftp_t *s, u8 type, ssh_rd_t *r)
{
    char abs[SFTP_PATH], real[SFTP_PATH], abs2[SFTP_PATH], real2[SFTP_PATH];
    attrs_in_t at;
    ssh_fattr_t fa;
    hnd_t *h;
    int e;
    switch (type) {
    case FXP_OPEN: {
        if (!get_path(s, r, abs, real))
            return status(s, FX_BAD_MESSAGE, NULL);
        u32 pf = ssh_get_u32(r);
        if (!get_attrs(r, &at))
            return status(s, FX_BAD_MESSAGE, NULL);
        int fl = (pf & PF_READ ? SSH_FO_READ : 0) | (pf & PF_WRITE ? SSH_FO_WRITE : 0) |
                 (pf & PF_APPEND ? SSH_FO_APPEND : 0) | (pf & PF_CREAT ? SSH_FO_CREAT : 0) |
                 (pf & PF_TRUNC ? SSH_FO_TRUNC : 0) | (pf & PF_EXCL ? SSH_FO_EXCL : 0);
        if (!(fl & (SSH_FO_READ | SSH_FO_WRITE)))
            fl |= SSH_FO_READ;
        ssh_ofile_t *f;
        e = ssh_os_fopen(real, fl, &f);
        if (e < 0)
            return status_err(s, e);
        if (fl & SSH_FO_WRITE)
            s->files_in++;
        else
            s->files_out++;
        return new_handle(s, false, real, f);
    }
    case FXP_CLOSE: {
        size_t n;
        const u8 *p = ssh_get_str(r, &n);
        if (r->err || n != 4)
            return status(s, FX_FAILURE, "Invalid handle");
        u32 idx = (u32)p[0] << 8 | p[1];
        if (idx >= SFTP_HANDLES || !s->h[idx].used || s->h[idx].gen != p[2])
            return status(s, FX_FAILURE, "Invalid handle");
        return status_err(s, close_handle(&s->h[idx]));
    }
    case FXP_READ: {
        h = get_handle(s, r, false);
        u64 off = get_u64(r);
        u32 len = ssh_get_u32(r);
        if (!h || r->err)
            return status(s, FX_FAILURE, "Invalid handle");
        return do_read(s, h, off, len);
    }
    case FXP_WRITE: {
        h = get_handle(s, r, false);
        u64 off = get_u64(r);
        size_t n;
        const u8 *d = ssh_get_str(r, &n);
        if (!h || r->err)
            return status(s, FX_FAILURE, "Invalid handle");
        e = ssh_os_fwrite(h->f, off, d, n);
        if (e >= 0)
            s->rx += n;
        return status_err(s, e);
    }
    case FXP_LSTAT:
    case FXP_STAT:
        if (!get_path(s, r, abs, real))
            return status(s, FX_BAD_MESSAGE, NULL);
        e = ssh_os_stat(real, &fa);
        if (e < 0)
            return status_err(s, e);
        begin(s, FXP_ATTRS);
        put_attrs(&s->out, &fa);
        return send_reply(s);
    case FXP_FSTAT:
        h = get_handle(s, r, false);
        if (!h)
            return status(s, FX_FAILURE, "Invalid handle");
        e = ssh_os_fstat(h->f, &fa);
        if (e < 0)
            return status_err(s, e);
        begin(s, FXP_ATTRS);
        put_attrs(&s->out, &fa);
        return send_reply(s);
    case FXP_SETSTAT:
        if (!get_path(s, r, abs, real) || !get_attrs(r, &at))
            return status(s, FX_BAD_MESSAGE, NULL);
        e = ssh_os_stat(real, &fa);
        return status_err(s, e < 0 ? e : apply_attrs(real, NULL, &at));
    case FXP_FSETSTAT:
        h = get_handle(s, r, false);
        if (!h || !get_attrs(r, &at))
            return status(s, FX_FAILURE, "Invalid handle");
        return status_err(s, apply_attrs(h->path, h->f, &at));
    case FXP_OPENDIR: {
        if (!get_path(s, r, abs, real))
            return status(s, FX_BAD_MESSAGE, NULL);
        e = ssh_os_stat(real, &fa);
        if (e == 0 && !fa.is_dir)
            e = -CZ_ENOTDIR;
        ssh_odir_t *d = NULL;
        if (e == 0)
            e = ssh_os_opendir(real, &d);
        if (e < 0)
            return status_err(s, e);
        return new_handle(s, true, real, d);
    }
    case FXP_READDIR:
        h = get_handle(s, r, true);
        return h ? do_readdir(s, h) : status(s, FX_FAILURE, "Invalid handle");
    case FXP_REMOVE:
        if (!get_path(s, r, abs, real))
            return status(s, FX_BAD_MESSAGE, NULL);
        return status_err(s, ssh_os_remove(real));
    case FXP_MKDIR:
        if (!get_path(s, r, abs, real) || !get_attrs(r, &at))
            return status(s, FX_BAD_MESSAGE, NULL);
        return status_err(s, ssh_os_mkdir(real));
    case FXP_RMDIR:
        if (!get_path(s, r, abs, real))
            return status(s, FX_BAD_MESSAGE, NULL);
        return status_err(s, ssh_os_rmdir(real));
    case FXP_REALPATH:
        if (!get_path(s, r, abs, real))
            return status(s, FX_BAD_MESSAGE, NULL);
        begin(s, FXP_NAME);
        ssh_put_u32(&s->out, 1);
        ssh_put_cstr(&s->out, abs);
        ssh_put_cstr(&s->out, abs);
        ssh_put_u32(&s->out, 0);            /* no attributes */
        return send_reply(s);
    case FXP_RENAME:
        if (!get_path(s, r, abs, real) || !get_path(s, r, abs2, real2))
            return status(s, FX_BAD_MESSAGE, NULL);
        return status_err(s, ssh_os_rename(real, real2));
    case FXP_READLINK:
    case FXP_SYMLINK:
        return status(s, FX_OP_UNSUPPORTED, "No symbolic links on this file system");
    case FXP_EXTENDED:
        return do_extended(s, r);
    default:
        return status(s, FX_OP_UNSUPPORTED, NULL);
    }
}

int ssh_sftp_serve(cz_tty_t *t, const char *root, const char *home)
{
    sftp_t *s = calloc(1, sizeof(*s));
    u8 *pkt = malloc(SFTP_MAX_PKT);
    if (!s || !pkt) {
        free(s);
        free(pkt);
        return 1;
    }
    s->t = t;
    s->root = root ? root : "";
    if (!norm_path("/", home && home[0] ? home : "/", s->home, sizeof(s->home)))
        strcpy(s->home, "/");
    ssh_buf_init(&s->out);
    int st = 0;
    bool inited = false;
    for (;;) {
        u8 hdr[4];
        if (rd_full(t, hdr, 4) < 0)
            break;
        u32 len = (u32)hdr[0] << 24 | (u32)hdr[1] << 16 | (u32)hdr[2] << 8 | hdr[3];
        if (len < 1 || len > SFTP_MAX_PKT) {
            SSH_LOGW("sftp: bad packet length %u", len);
            st = 1;
            break;
        }
        if (rd_full(t, pkt, len) < 0)
            break;
        ssh_rd_t r;
        ssh_rd_init(&r, pkt + 1, len - 1);
        u8 type = pkt[0];
        int e;
        if (type == FXP_INIT) {
            ssh_get_u32(&r);                /* client version: we speak 3 */
            begin(s, FXP_VERSION);
            ssh_put_u32(&s->out, 3);
            ssh_put_cstr(&s->out, "posix-rename@openssh.com");
            ssh_put_cstr(&s->out, "1");
            ssh_put_cstr(&s->out, "statvfs@openssh.com");
            ssh_put_cstr(&s->out, "2");
            ssh_put_cstr(&s->out, "fsync@openssh.com");
            ssh_put_cstr(&s->out, "1");
            e = send_reply(s);
            inited = true;
        } else {
            s->id = ssh_get_u32(&r);
            if (r.err || !inited)
                e = status(s, FX_BAD_MESSAGE, NULL);
            else
                e = dispatch(s, type, &r);
        }
        if (e < 0)
            break;
    }
    for (int i = 0; i < SFTP_HANDLES; i++)
        if (s->h[i].used)
            close_handle(&s->h[i]);
    SSH_LOGI("sftp: done: %u file(s) in (%llu bytes), %u out (%llu bytes)", s->files_in,
             (unsigned long long)s->rx, s->files_out, (unsigned long long)s->tx);
    ssh_buf_free(&s->out);
    free(pkt);
    free(s);
    return st;
}

/* ======================================================================================
 * scp (rcp protocol)
 * ====================================================================================== */
#define SCP_CHUNK (16 * 1024)

typedef struct {
    cz_tty_t *t;
    const char *root;
    char cwd[SFTP_PATH];
    bool recursive, preserve;
    int errs;
    u8 *buf;
} scp_t;

/* An error message to the other side: 1 = warning (continue), 2 = fatal. */
static int scp_err(scp_t *c, int level, const char *fmt, ...) CZ_PRINTF(3, 4);
static int scp_err(scp_t *c, int level, const char *fmt, ...)
{
    char m[SFTP_PATH + 96];
    m[0] = (char)level;
    int n = snprintf(m + 1, sizeof(m) - 2, "scp: ");
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(m + 1 + n, sizeof(m) - 2 - (size_t)n, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(m) - 3)
        n = (int)sizeof(m) - 3;
    m[1 + n] = '\n';
    c->errs++;
    return wr(c->t, m, (size_t)n + 2);
}

/* Reads a line (without '\n').  <0 when closed; 0 at a clean EOF before any byte. */
static int scp_line(scp_t *c, char *out, size_t len, bool *eof)
{
    size_t n = 0;
    *eof = false;
    for (;;) {
        u8 ch;
        int r = c->t->read(c->t, &ch, 1, -1);
        if (r < 0) {
            if (n == 0)
                *eof = true;
            return r;
        }
        if (ch == '\n')
            break;
        if (n + 1 < len)
            out[n++] = (char)ch;
    }
    out[n] = 0;
    return (int)n;
}

/* The other side's answer: 0 ok, 1 = warning (printed by it), <0 fatal / closed. */
static int scp_response(scp_t *c)
{
    u8 ch;
    int r = rd_full(c->t, &ch, 1);
    if (r < 0)
        return r;
    if (ch == 0)
        return 0;
    char msg[SFTP_PATH];
    bool eof;
    scp_line(c, msg, sizeof(msg), &eof);
    SSH_LOGW("scp: peer: %s", msg);
    c->errs++;
    return ch == 1 ? 1 : -CZ_EPROTO;
}

static bool safe_name(const char *n)
{
    return n[0] && strcmp(n, ".") && strcmp(n, "..") && !strchr(n, '/');
}

static int sink(scp_t *c, const char *target, bool want_dir)
{
    char abs[SFTP_PATH], real[SFTP_PATH];
    if (!norm_path(c->cwd, target, abs, sizeof(abs)) || !real_path(c->root, abs, real, sizeof(real)))
        return scp_err(c, 2, "%s: path too long", target), 1;
    ssh_fattr_t ta;
    bool target_dir = ssh_os_stat(real, &ta) == 0 && ta.is_dir;
    if (want_dir && !target_dir)
        return scp_err(c, 2, "%s: Not a directory", target), 1;
    /* directory stack: the real paths of the directories entered with D */
    char stack[8][SFTP_PATH];
    int depth = 0;
    i64 mtime = 0;
    if (wr(c->t, "", 1) < 0)
        return 1;
    char line[SFTP_PATH + 64];
    for (;;) {
        bool eof;
        int n = scp_line(c, line, sizeof(line), &eof);
        if (n < 0)
            return eof && depth == 0 ? (c->errs ? 1 : 0) : 1;
        char kind = line[0];
        if (kind == 1 || kind == 2) {           /* the source's own error */
            SSH_LOGW("scp: peer: %s", line + 1);
            c->errs++;
            if (kind == 2)
                return 1;
            continue;
        }
        if (kind == 'E') {
            if (depth > 0)
                depth--;
            if (wr(c->t, "", 1) < 0)
                return 1;
            continue;
        }
        if (kind == 'T') {
            long long mt = 0;
            if (sscanf(line + 1, "%lld", &mt) != 1)
                return scp_err(c, 2, "protocol error: bad T line"), 1;
            mtime = (i64)mt;
            if (wr(c->t, "", 1) < 0)
                return 1;
            continue;
        }
        if (kind != 'C' && kind != 'D')
            return scp_err(c, 2, "protocol error: unexpected '%c'", kind), 1;
        unsigned mode;
        unsigned long long size;
        int off = 0;
        if (sscanf(line + 1, "%o %llu %n", &mode, &size, &off) < 2 || !off)
            return scp_err(c, 2, "protocol error: bad %c line", kind), 1;
        const char *name = line + 1 + off;
        if (!safe_name(name))
            return scp_err(c, 2, "%s: invalid name", name), 1;
        char dest[SFTP_PATH];
        const char *dir = depth ? stack[depth - 1] : real;
        int dl;
        if (depth == 0 && !target_dir)
            dl = snprintf(dest, sizeof(dest), "%s", real);           /* rename on copy */
        else
            dl = snprintf(dest, sizeof(dest), "%s%s%s", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", name);
        if (dl >= (int)sizeof(dest))
            return scp_err(c, 2, "%s: path too long", name), 1;
        if (kind == 'D') {
            if (depth >= 8)
                return scp_err(c, 2, "%s: directories nested too deeply", name), 1;
            ssh_fattr_t a;
            int e = ssh_os_stat(dest, &a) == 0 ? (a.is_dir ? 0 : -CZ_ENOTDIR) : ssh_os_mkdir(dest);
            if (e < 0)
                return scp_err(c, 2, "%s: %s", name, err_text(e)), 1;
            snprintf(stack[depth++], SFTP_PATH, "%s", dest);
            mtime = 0;
            if (wr(c->t, "", 1) < 0)
                return 1;
            continue;
        }
        ssh_ofile_t *f = NULL;
        int e = ssh_os_fopen(dest, SSH_FO_WRITE | SSH_FO_CREAT | SSH_FO_TRUNC, &f);
        if (e < 0) {
            if (scp_err(c, 1, "%s: %s", name, err_text(e)) < 0)
                return 1;
            continue;
        }
        if (wr(c->t, "", 1) < 0) {
            ssh_os_fclose(f);
            return 1;
        }
        u64 done = 0;
        int werr = 0;
        while (done < size) {
            size_t k = (size_t)CZ_MIN((u64)SCP_CHUNK, size - done);
            int r = rd_full(c->t, c->buf, k);
            if (r < 0) {
                ssh_os_fclose(f);
                return 1;
            }
            if (!werr) {
                int w = ssh_os_fwrite(f, done, c->buf, k);
                if (w < 0)
                    werr = w;
            }
            done += k;
        }
        int cl = ssh_os_fclose(f);
        if (!werr && cl < 0)
            werr = cl;
        int resp = scp_response(c);              /* the source's end-of-file byte */
        if (resp < 0)
            return 1;
        if (!werr && mtime && c->preserve)
            ssh_os_set_mtime(dest, mtime);
        mtime = 0;
        if (werr) {
            if (scp_err(c, 1, "%s: %s", name, err_text(werr)) < 0)
                return 1;
        } else if (wr(c->t, "", 1) < 0) {
            return 1;
        }
    }
}

static int send_file(scp_t *c, const char *real, const char *name, const ssh_fattr_t *a)
{
    char line[SFTP_PATH + 64];
    if (c->preserve && a->mtime > 0) {
        snprintf(line, sizeof(line), "T%lld 0 %lld 0\n", (long long)a->mtime, (long long)a->mtime);
        if (wr(c->t, line, strlen(line)) < 0)
            return -CZ_ECLOSED;
        int r = scp_response(c);
        if (r != 0)
            return r < 0 ? r : 0;
    }
    ssh_ofile_t *f;
    int e = ssh_os_fopen(real, SSH_FO_READ, &f);
    if (e < 0)
        return scp_err(c, 1, "%s: %s", name, err_text(e));
    snprintf(line, sizeof(line), "C%04o %llu %s\n", MODE_FILE & 07777, (unsigned long long)a->size, name);
    if (wr(c->t, line, strlen(line)) < 0) {
        ssh_os_fclose(f);
        return -CZ_ECLOSED;
    }
    int r = scp_response(c);
    if (r != 0) {
        ssh_os_fclose(f);
        return r < 0 ? r : 0;
    }
    u64 done = 0;
    int rerr = 0;
    while (done < a->size) {
        size_t k = (size_t)CZ_MIN((u64)SCP_CHUNK, a->size - done);
        int g = rerr ? 0 : ssh_os_fread(f, done, c->buf, k);
        if (g < 0 || (size_t)g < k) {       /* read error / file shrank: pad with zeros */
            if (!rerr)
                rerr = g < 0 ? g : -CZ_EIO;
            memset(c->buf + (g > 0 ? g : 0), 0, k - (size_t)(g > 0 ? g : 0));
        }
        if (wr(c->t, c->buf, k) < 0) {
            ssh_os_fclose(f);
            return -CZ_ECLOSED;
        }
        done += k;
    }
    ssh_os_fclose(f);
    if (rerr)
        r = scp_err(c, 1, "%s: %s", name, err_text(rerr));
    else
        r = wr(c->t, "", 1);
    if (r < 0)
        return r;
    r = scp_response(c);
    return r < 0 ? r : 0;
}

static int send_tree(scp_t *c, const char *real, const char *name, const ssh_fattr_t *a, int depth)
{
    if (!a->is_dir)
        return send_file(c, real, name, a);
    if (!c->recursive)
        return scp_err(c, 1, "%s: not a regular file", name);
    if (depth > 16)
        return scp_err(c, 1, "%s: directories nested too deeply", name);
    char line[SFTP_PATH + 64];
    if (c->preserve && a->mtime > 0) {
        snprintf(line, sizeof(line), "T%lld 0 %lld 0\n", (long long)a->mtime, (long long)a->mtime);
        if (wr(c->t, line, strlen(line)) < 0 || scp_response(c) < 0)
            return -CZ_ECLOSED;
    }
    snprintf(line, sizeof(line), "D%04o 0 %s\n", MODE_DIR & 07777, name);
    if (wr(c->t, line, strlen(line)) < 0)
        return -CZ_ECLOSED;
    int r = scp_response(c);
    if (r != 0)
        return r < 0 ? r : 0;
    ssh_odir_t *d;
    int e = ssh_os_opendir(real, &d);
    if (e == 0) {
        char *ent = malloc(256 + SFTP_PATH);
        if (!ent) {
            ssh_os_closedir(d);
            return -CZ_ENOMEM;
        }
        char *sub = ent + 256;
        ssh_fattr_t ea;
        while (ssh_os_readdir(d, ent, 256, &ea) == 1) {
            if (snprintf(sub, SFTP_PATH, "%s/%s", real, ent) >= SFTP_PATH)
                continue;
            r = send_tree(c, sub, ent, &ea, depth + 1);
            if (r < 0)
                break;
        }
        free(ent);
        ssh_os_closedir(d);
        if (r < 0)
            return r;
    } else {
        scp_err(c, 1, "%s: %s", name, err_text(e));
    }
    if (wr(c->t, "E\n", 2) < 0)
        return -CZ_ECLOSED;
    r = scp_response(c);
    return r < 0 ? r : 0;
}

static int source(scp_t *c, int n, char **paths)
{
    if (scp_response(c) < 0)                  /* the sink is ready */
        return 1;
    for (int i = 0; i < n; i++) {
        char abs[SFTP_PATH], real[SFTP_PATH];
        if (!norm_path(c->cwd, paths[i], abs, sizeof(abs)) || !real_path(c->root, abs, real, sizeof(real))) {
            if (scp_err(c, 1, "%s: path too long", paths[i]) < 0)
                return 1;
            continue;
        }
        ssh_fattr_t a;
        int e = ssh_os_stat(real, &a);
        if (e < 0) {
            if (scp_err(c, 1, "%s: %s", paths[i], err_text(e)) < 0)
                return 1;
            continue;
        }
        const char *base = strrchr(abs, '/');
        base = base && base[1] ? base + 1 : abs;
        if (send_tree(c, real, base, &a, 0) < 0)
            return 1;
    }
    return c->errs ? 1 : 0;
}

/* scp -t|-f [-r] [-p] [-d] [-v] [--] PATH...: the remote end of `scp -O`. */
int ssh_scp_main(cz_tty_t *t, int argc, char **argv, const char *root, const char *cwd)
{
    scp_t c;
    memset(&c, 0, sizeof(c));
    c.t = t;
    c.root = root ? root : "";
    if (!norm_path("/", cwd && cwd[0] ? cwd : "/", c.cwd, sizeof(c.cwd)))
        strcpy(c.cwd, "/");
    bool to = false, from = false, want_dir = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        for (const char *o = argv[i] + 1; *o; o++) {
            switch (*o) {
            case 't': to = true; break;
            case 'f': from = true; break;
            case 'r': c.recursive = true; break;
            case 'p': c.preserve = true; break;
            case 'd': want_dir = true; break;
            case 'v': case 'q': case 'O': break;
            default:
                return 1;
            }
        }
    }
    if (to == from || i >= argc || (to && argc - i != 1))
        return 1;
    c.buf = malloc(SCP_CHUNK);
    if (!c.buf)
        return 1;
    int st = to ? sink(&c, argv[i], want_dir) : source(&c, argc - i, argv + i);
    free(c.buf);
    SSH_LOGI("scp: %s done, %d error(s)", to ? "upload" : "download", c.errs);
    return st;
}
