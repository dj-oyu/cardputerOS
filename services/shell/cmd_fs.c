/* File commands: ls, cat, head, tail, hexdump, cp, mv, rm, mkdir, rmdir,
 * touch, df, stat.                                                          */
#include "sh_priv.h"

#define IOBUF 4096

static int resolve_arg(cz_tty_t *t, const char *cmd, const char *arg, char *out)
{
    if (cz_shell_path(t, arg, out, SH_PATH_MAX) < 0) {
        cz_tty_printf(t, "%s: %s: path too long\n", cmd, arg);
        return -1;
    }
    return 0;
}

/* stat that also accepts "/" (the VFS root may not be stat-able) */
static int stat_path(const char *path, cz_stat_t *st)
{
    int r = cz_stat(path, st);
    if (r < 0 && !strcmp(path, "/")) {
        memset(st, 0, sizeof(*st));
        st->is_dir = true;
        return 0;
    }
    return r;
}

/* ======================= ls ================================================ */
typedef struct {
    char *name;
    bool  is_dir;
    u64   size;
} ls_ent_t;

static int ls_cmp(const void *a, const void *b)
{
    return strcmp(((const ls_ent_t *)a)->name, ((const ls_ent_t *)b)->name);
}

static void ls_long(cz_tty_t *t, const char *dir, const ls_ent_t *e, bool human, bool color)
{
    char path[SH_PATH_MAX], date[20] = "-", size[24];
    cz_stat_t st;
    if (sh_path_join(path, sizeof(path), dir, e->name) == 0 && cz_stat(path, &st) == 0 && st.mtime > 0) {
        sh_time_format(st.mtime, date);
        date[16] = 0;                                /* drop seconds */
    }
    if (e->is_dir)
        strcpy(size, "-");
    else if (human)
        sh_human(e->size, size);
    else
        snprintf(size, sizeof(size), "%llu", (unsigned long long)e->size);
    cz_tty_printf(t, "%c %10s  %-16s  %s%s%s%s\n", e->is_dir ? 'd' : '-', size, date,
                  color && e->is_dir ? "\x1b[1;34m" : "", e->name, color && e->is_dir ? "\x1b[0m" : "",
                  e->is_dir ? "/" : "");
}

static void ls_columns(cz_tty_t *t, ls_ent_t *v, int n, bool color)
{
    int cols, rows;
    cz_tty_size(t, &cols, &rows);
    int w = 0;
    for (int i = 0; i < n; i++) {
        int l = (int)strlen(v[i].name) + (v[i].is_dir ? 1 : 0);
        if (l > w)
            w = l;
    }
    w += 2;
    int per = sh_is_terminal(t) ? cols / w : 1;
    if (per < 1)
        per = 1;
    int nrows = (n + per - 1) / per;
    for (int r = 0; r < nrows; r++) {
        for (int c = 0; c < per; c++) {
            int i = c * nrows + r;
            if (i >= n)
                break;
            int l = (int)strlen(v[i].name) + (v[i].is_dir ? 1 : 0);
            if (color && v[i].is_dir)
                cz_tty_printf(t, "\x1b[1;34m%s\x1b[0m/", v[i].name);
            else
                cz_tty_printf(t, "%s%s", v[i].name, v[i].is_dir ? "/" : "");
            if (c + 1 < per && i + nrows < n)
                cz_tty_printf(t, "%*s", w - l, "");
        }
        cz_tty_puts(t, "\n");
    }
}

static int ls_one(cz_tty_t *t, const char *arg, const sh_opt_t *o, bool header)
{
    char path[SH_PATH_MAX];
    if (resolve_arg(t, "ls", arg, path) < 0)
        return 1;
    bool color = sh_is_terminal(t);
    cz_stat_t st;
    int r = stat_path(path, &st);
    if (r < 0)
        return cz_shell_error(t, "ls", arg, r);
    if (!st.is_dir) {
        ls_ent_t e = { (char *)arg, false, st.size };
        if (o->on['l'])
            ls_long(t, "/", &e, o->on['h'], false);
        else
            cz_tty_printf(t, "%s\n", arg);
        return 0;
    }
    cz_dir_t *d;
    r = cz_opendir(path, &d);
    if (r < 0)
        return cz_shell_error(t, "ls", arg, r);
    cz_dirent_t *ent = cz_malloc(sizeof(*ent));
    ls_ent_t *v = NULL;
    int n = 0, cap = 0, rc = 0;
    while (ent && (r = cz_readdir(d, ent)) == 1) {
        if (ent->name[0] == '.' && !o->on['a'])
            continue;
        if (n == cap) {
            int nc = cap ? cap * 2 : 32;
            ls_ent_t *nv = cz_realloc(v, (size_t)nc * sizeof(*nv));
            if (!nv) {
                r = -CZ_ENOMEM;
                break;
            }
            v = nv;
            cap = nc;
        }
        v[n].name = strdup(ent->name);
        if (!v[n].name) {
            r = -CZ_ENOMEM;
            break;
        }
        v[n].is_dir = ent->is_dir;
        v[n].size = ent->size;
        n++;
        if ((n & 31) == 0)
            cz_yield();
    }
    cz_closedir(d);
    cz_free(ent);
    if (r < 0)
        rc = cz_shell_error(t, "ls", arg, r);
    if (n)
        qsort(v, (size_t)n, sizeof(*v), ls_cmp);
    if (header)
        cz_tty_printf(t, "%s:\n", arg);
    if (o->on['l']) {
        for (int i = 0; i < n; i++) {
            ls_long(t, path, &v[i], o->on['h'], color);
            if (cz_shell_interrupted(t)) {
                rc = 130;
                break;
            }
        }
    } else if (n) {
        ls_columns(t, v, n, color);
    }
    for (int i = 0; i < n; i++)
        cz_free(v[i].name);
    cz_free(v);
    return rc;
}

static int cmd_ls(cz_tty_t *t, int argc, char **argv)
{
    if (!sh_vfs_check(t, "ls"))
        return 1;
    sh_opt_t o;
    int i = sh_getopt(t, argc, argv, "lah1", &o);
    if (i < 0)
        return 2;
    if (i == argc)
        return ls_one(t, ".", &o, false);
    int rc = 0;
    for (int k = i; k < argc; k++) {
        if (k > i)
            cz_tty_puts(t, "\n");
        int r = ls_one(t, argv[k], &o, argc - i > 1);
        if (r)
            rc = r;
        if (r == 130)
            break;
    }
    return rc;
}
CZ_SHELL_CMD(ls, "ls [-l] [-a] [-h] [path...] - list directory contents", cmd_ls);

/* ======================= cat / head / tail / hexdump ========================== */
static int open_read(cz_tty_t *t, const char *cmd, const char *arg, cz_file_t **f)
{
    char path[SH_PATH_MAX];
    if (resolve_arg(t, cmd, arg, path) < 0)
        return -1;
    int r = cz_open(path, CZ_O_RDONLY, f);
    if (r < 0) {
        cz_shell_error(t, cmd, arg, r);
        return -1;
    }
    return 0;
}

/* Copies stdin (a pipe or < FILE) to the output, at most `lines` lines (<0 = all). */
static int copy_stdin(cz_tty_t *t, char *buf, long lines)
{
    for (;;) {
        int n = cz_shell_read_stdin(t, buf, IOBUF);
        if (n <= 0)
            return n < 0 ? 1 : 0;
        size_t k = (size_t)n;
        if (lines >= 0) {
            k = 0;
            while (k < (size_t)n && lines > 0)
                if (buf[k++] == '\n')
                    lines--;
        }
        if (cz_tty_write(t, buf, k) < 0)
            return 1;
        if (lines == 0)
            return 0;
        if (cz_shell_interrupted(t))
            return 130;
    }
}

static int cmd_cat(cz_tty_t *t, int argc, char **argv)
{
    bool in = cz_shell_stdin_redirected(t);
    if (argc < 2 && !in) {
        cz_tty_puts(t, "usage: cat FILE...  (or ... | cat, cat < FILE)\n");
        return 2;
    }
    if (argc >= 2 && !sh_vfs_check(t, "cat"))
        return 1;
    char *buf = cz_malloc(IOBUF);
    if (!buf)
        return cz_shell_error(t, "cat", NULL, -CZ_ENOMEM);
    int rc = argc < 2 ? copy_stdin(t, buf, -1) : 0;
    for (int i = 1; i < argc && rc != 130; i++) {
        cz_file_t *f;
        if (!strcmp(argv[i], "-")) {
            rc = copy_stdin(t, buf, -1);
            continue;
        }
        if (open_read(t, "cat", argv[i], &f) < 0) {
            rc = 1;
            continue;
        }
        for (;;) {
            ssize_t n = cz_read(f, buf, IOBUF);
            if (n < 0) {
                rc = cz_shell_error(t, "cat", argv[i], (int)n);
                break;
            }
            if (n == 0)
                break;
            if (cz_tty_write(t, buf, (size_t)n) < 0) {
                rc = 1;
                break;
            }
            if (cz_shell_interrupted(t)) {
                rc = 130;
                break;
            }
        }
        cz_close(f);
    }
    cz_free(buf);
    return rc;
}
CZ_SHELL_CMD(cat, "cat [FILE...] - print files (or stdin)", cmd_cat);

static int lines_opt(cz_tty_t *t, int argc, char **argv, int *first, long *lines)
{
    /* the traditional short form: head -20 FILE = head -n 20 FILE */
    if (argc > 1 && argv[1][0] == '-' && argv[1][1] >= '0' && argv[1][1] <= '9') {
        char *end;
        long v = strtol(argv[1] + 1, &end, 10);
        if (!*end) {
            *lines = v;
            if (argc <= 2 && !cz_shell_stdin_redirected(t)) {
                cz_tty_printf(t, "usage: %s [-n N] FILE...\n", argv[0]);
                return -1;
            }
            *first = 2;
            return 0;
        }
    }
    sh_opt_t o;
    int i = sh_getopt(t, argc, argv, "n:", &o);
    if (i < 0)
        return -1;
    *lines = o.arg['n'] ? strtol(o.arg['n'], NULL, 10) : 10;
    if (*lines < 0)
        *lines = 0;
    if (i >= argc && !cz_shell_stdin_redirected(t)) {
        cz_tty_printf(t, "usage: %s [-n N] FILE...\n", argv[0]);
        return -1;
    }
    *first = i;
    return 0;
}

static int cmd_head(cz_tty_t *t, int argc, char **argv)
{
    int first;
    long lines;
    if (lines_opt(t, argc, argv, &first, &lines) < 0)
        return 2;
    if (first < argc && !sh_vfs_check(t, "head"))
        return 1;
    char *buf = cz_malloc(IOBUF);
    if (!buf)
        return 1;
    int rc = first >= argc ? copy_stdin(t, buf, lines) : 0;
    for (int i = first; i < argc; i++) {
        cz_file_t *f;
        if (argc - first > 1)
            cz_tty_printf(t, "%s==> %s <==\n", i > first ? "\n" : "", argv[i]);
        if (open_read(t, "head", argv[i], &f) < 0) {
            rc = 1;
            continue;
        }
        long left = lines;
        while (left > 0) {
            ssize_t n = cz_read(f, buf, IOBUF);
            if (n <= 0) {
                if (n < 0)
                    rc = cz_shell_error(t, "head", argv[i], (int)n);
                break;
            }
            ssize_t k = 0;
            while (k < n && left > 0)
                if (buf[k++] == '\n')
                    left--;
            cz_tty_write(t, buf, (size_t)k);
            if (cz_shell_interrupted(t)) {
                rc = 130;
                break;
            }
        }
        cz_close(f);
        if (rc == 130)
            break;
    }
    cz_free(buf);
    return rc;
}
CZ_SHELL_CMD(head, "head [-n N] [FILE...] - print the first N (10) lines", cmd_head);

/* tail of stdin: keeps the end of the data (at most TAIL_KEEP bytes) and
 * prints its last `lines` lines. */
#define TAIL_KEEP (1024 * 1024)
static int tail_stdin(cz_tty_t *t, long lines)
{
    char *keep = cz_malloc(TAIL_KEEP);
    if (!keep)
        return cz_shell_error(t, "tail", NULL, -CZ_ENOMEM);
    size_t n = 0;
    int rc = 0;
    for (;;) {
        if (n == TAIL_KEEP) {                  /* drop the older half */
            memmove(keep, keep + TAIL_KEEP / 2, TAIL_KEEP / 2);
            n = TAIL_KEEP / 2;
        }
        int r = cz_shell_read_stdin(t, keep + n, TAIL_KEEP - n);
        if (r <= 0) {
            rc = r < 0 ? 1 : 0;
            break;
        }
        n += (size_t)r;
        if (cz_shell_interrupted(t)) {
            rc = 130;
            break;
        }
    }
    if (rc != 130) {
        size_t start = n;
        long cnt = 0;
        while (start > 0 && lines > 0) {
            if (keep[start - 1] == '\n' && start != n && ++cnt == lines)
                break;
            start--;
        }
        if (lines == 0)
            start = n;
        cz_tty_write(t, keep + start, n - start);
    }
    cz_free(keep);
    return rc;
}

static int cmd_tail(cz_tty_t *t, int argc, char **argv)
{
    int first;
    long lines;
    if (lines_opt(t, argc, argv, &first, &lines) < 0)
        return 2;
    if (first >= argc)
        return tail_stdin(t, lines);
    if (!sh_vfs_check(t, "tail"))
        return 1;
    char *buf = cz_malloc(IOBUF);
    if (!buf)
        return 1;
    int rc = 0;
    for (int i = first; i < argc && rc != 130; i++) {
        cz_file_t *f;
        if (argc - first > 1)
            cz_tty_printf(t, "%s==> %s <==\n", i > first ? "\n" : "", argv[i]);
        if (open_read(t, "tail", argv[i], &f) < 0) {
            rc = 1;
            continue;
        }
        i64 size = cz_fsize(f);
        i64 pos = size, start = 0;
        long cnt = 0;
        bool found = lines == 0, err = false;
        if (found)
            start = size;
        /* scan backwards for the (lines+1)-th newline (a final '\n' does not count) */
        while (!found && pos > 0) {
            size_t chunk = pos > IOBUF ? IOBUF : (size_t)pos;
            pos -= (i64)chunk;
            if (cz_seek(f, pos, CZ_SEEK_SET) < 0 || cz_read(f, buf, chunk) != (ssize_t)chunk) {
                rc = cz_shell_error(t, "tail", argv[i], -CZ_EIO);
                err = true;
                break;
            }
            for (size_t k = chunk; k-- > 0;) {
                if (buf[k] != '\n' || pos + (i64)k == size - 1)
                    continue;
                if (++cnt == lines) {
                    start = pos + (i64)k + 1;
                    found = true;
                    break;
                }
            }
            cz_yield();
        }
        if (!err) {
            cz_seek(f, start, CZ_SEEK_SET);
            for (;;) {
                ssize_t n = cz_read(f, buf, IOBUF);
                if (n <= 0)
                    break;
                cz_tty_write(t, buf, (size_t)n);
                if (cz_shell_interrupted(t)) {
                    rc = 130;
                    break;
                }
            }
        }
        cz_close(f);
    }
    cz_free(buf);
    return rc;
}
CZ_SHELL_CMD(tail, "tail [-n N] [FILE...] - print the last N (10) lines", cmd_tail);

static int cmd_hexdump(cz_tty_t *t, int argc, char **argv)
{
    if (!sh_vfs_check(t, "hexdump"))
        return 1;
    sh_opt_t o;
    int i = sh_getopt(t, argc, argv, "Cn:s:", &o);
    if (i < 0)
        return 2;
    if (i >= argc) {
        cz_tty_puts(t, "usage: hexdump [-C] [-s offset] [-n length] FILE\n");
        return 2;
    }
    u64 skip = o.arg['s'] ? strtoull(o.arg['s'], NULL, 0) : 0;
    u64 limit = o.arg['n'] ? strtoull(o.arg['n'], NULL, 0) : ~0ULL;
    cz_file_t *f;
    if (open_read(t, "hexdump", argv[i], &f) < 0)
        return 1;
    if (skip)
        cz_seek(f, (i64)skip, CZ_SEEK_SET);
    u8 buf[16];
    u64 off = skip;
    int rc = 0;
    char line[96];
    while (limit > 0) {
        size_t want = limit < 16 ? (size_t)limit : 16;
        size_t got = 0;
        while (got < want) {
            ssize_t n = cz_read(f, buf + got, want - got);
            if (n <= 0)
                break;
            got += (size_t)n;
        }
        if (got == 0)
            break;
        int p = snprintf(line, sizeof(line), "%08llx  ", (unsigned long long)off);
        for (size_t k = 0; k < 16; k++) {
            if (k < got)
                p += snprintf(line + p, sizeof(line) - (size_t)p, "%02x ", buf[k]);
            else
                p += snprintf(line + p, sizeof(line) - (size_t)p, "   ");
            if (k == 7)
                line[p++] = ' ';
        }
        line[p++] = ' ';
        line[p++] = '|';
        for (size_t k = 0; k < got; k++)
            line[p++] = (buf[k] >= 0x20 && buf[k] < 0x7f) ? (char)buf[k] : '.';
        line[p++] = '|';
        line[p++] = '\n';
        cz_tty_write(t, line, (size_t)p);
        off += got;
        limit -= got;
        if (got < want)
            break;
        if (cz_shell_interrupted(t)) {
            rc = 130;
            break;
        }
    }
    if (rc == 0)
        cz_tty_printf(t, "%08llx\n", (unsigned long long)off);
    cz_close(f);
    return rc;
}
CZ_SHELL_CMD(hexdump, "hexdump [-C] [-s off] [-n len] FILE - hex + ASCII dump", cmd_hexdump);

/* ======================= cp / mv / rm ========================================= */
static int copy_file(cz_tty_t *t, const char *src, const char *dst)
{
    cz_file_t *in, *out;
    int r = cz_open(src, CZ_O_RDONLY, &in);
    if (r < 0)
        return cz_shell_error(t, "cp", src, r);
    r = cz_open(dst, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &out);
    if (r < 0) {
        cz_close(in);
        return cz_shell_error(t, "cp", dst, r);
    }
    char *buf = cz_malloc(IOBUF);
    int rc = buf ? 0 : cz_shell_error(t, "cp", NULL, -CZ_ENOMEM);
    while (rc == 0) {
        ssize_t n = cz_read(in, buf, IOBUF);
        if (n < 0) {
            rc = cz_shell_error(t, "cp", src, (int)n);
            break;
        }
        if (n == 0)
            break;
        ssize_t w = cz_write(out, buf, (size_t)n);
        if (w != n) {
            rc = cz_shell_error(t, "cp", dst, w < 0 ? (int)w : -CZ_ENOSPC);
            break;
        }
        if (cz_shell_interrupted(t))
            rc = 130;
    }
    cz_free(buf);
    cz_close(in);
    r = cz_close(out);
    if (rc == 0 && r < 0)
        rc = cz_shell_error(t, "cp", dst, r);
    return rc;
}

static int copy_tree(cz_tty_t *t, const char *src, const char *dst, bool recursive)
{
    cz_stat_t st;
    int r = cz_stat(src, &st);
    if (r < 0)
        return cz_shell_error(t, "cp", src, r);
    if (!st.is_dir)
        return copy_file(t, src, dst);
    if (!recursive) {
        cz_tty_printf(t, "cp: %s: is a directory (use -r)\n", src);
        return 1;
    }
    size_t sl = strlen(src);
    if (!strncmp(dst, src, sl) && (dst[sl] == '/' || !dst[sl])) {
        cz_tty_printf(t, "cp: cannot copy %s into itself\n", src);
        return 1;
    }
    r = cz_mkdir(dst);
    if (r < 0 && r != -CZ_EEXIST)
        return cz_shell_error(t, "cp", dst, r);
    cz_dir_t *d;
    r = cz_opendir(src, &d);
    if (r < 0)
        return cz_shell_error(t, "cp", src, r);
    cz_dirent_t *ent = cz_malloc(sizeof(*ent));
    char *s2 = cz_malloc(SH_PATH_MAX), *d2 = cz_malloc(SH_PATH_MAX);
    int rc = (ent && s2 && d2) ? 0 : 1;
    while (rc == 0 && cz_readdir(d, ent) == 1) {
        if (!strcmp(ent->name, ".") || !strcmp(ent->name, ".."))
            continue;
        if (sh_path_join(s2, SH_PATH_MAX, src, ent->name) < 0 ||
            sh_path_join(d2, SH_PATH_MAX, dst, ent->name) < 0) {
            rc = cz_shell_error(t, "cp", ent->name, -CZ_EINVAL);
            break;
        }
        rc = copy_tree(t, s2, d2, true);
    }
    cz_closedir(d);
    cz_free(ent);
    cz_free(s2);
    cz_free(d2);
    return rc;
}

/* dst is a directory -> dst/basename(src) */
static void target_path(const char *src, const char *dst, char *out)
{
    cz_stat_t st;
    if (cz_stat(dst, &st) == 0 && st.is_dir && sh_path_join(out, SH_PATH_MAX, dst, sh_basename(src)) == 0)
        return;
    strlcpy(out, dst, SH_PATH_MAX);
}

static int cp_mv(cz_tty_t *t, int argc, char **argv, bool move)
{
    const char *cmd = move ? "mv" : "cp";
    if (!sh_vfs_check(t, cmd))
        return 1;
    sh_opt_t o;
    int i = sh_getopt(t, argc, argv, move ? "f" : "rRf", &o);
    if (i < 0)
        return 2;
    if (argc - i < 2) {
        cz_tty_printf(t, "usage: %s %sSRC... DST\n", cmd, move ? "" : "[-r] ");
        return 2;
    }
    char dst[SH_PATH_MAX], src[SH_PATH_MAX], tgt[SH_PATH_MAX];
    if (resolve_arg(t, cmd, argv[argc - 1], dst) < 0)
        return 1;
    cz_stat_t st;
    if (argc - i > 2 && !(cz_stat(dst, &st) == 0 && st.is_dir)) {
        cz_tty_printf(t, "%s: target %s is not a directory\n", cmd, argv[argc - 1]);
        return 1;
    }
    int rc = 0;
    for (int k = i; k < argc - 1; k++) {
        if (resolve_arg(t, cmd, argv[k], src) < 0) {
            rc = 1;
            continue;
        }
        target_path(src, dst, tgt);
        if (!strcmp(src, tgt)) {
            cz_tty_printf(t, "%s: %s and %s are the same file\n", cmd, argv[k], argv[argc - 1]);
            rc = 1;
            continue;
        }
        int r;
        if (move) {
            r = cz_rename(src, tgt);
            if (r == -CZ_EEXIST) {               /* replace an existing file */
                if (cz_stat(tgt, &st) == 0 && !st.is_dir && cz_unlink(tgt) == 0)
                    r = cz_rename(src, tgt);
            }
            if (r < 0 && r != -CZ_ENOENT) {
                /* e.g. across file systems: copy + delete */
                if (cz_stat(src, &st) == 0 && !st.is_dir && copy_file(t, src, tgt) == 0)
                    r = cz_unlink(src);
            }
            if (r < 0)
                rc = cz_shell_error(t, "mv", argv[k], r);
        } else {
            r = copy_tree(t, src, tgt, o.on['r'] || o.on['R']);
            if (r)
                rc = r;
        }
        if (rc == 130)
            break;
    }
    return rc;
}

static int cmd_cp(cz_tty_t *t, int argc, char **argv) { return cp_mv(t, argc, argv, false); }
CZ_SHELL_CMD(cp, "cp [-r] SRC... DST - copy files (and directories with -r)", cmd_cp);
static int cmd_mv(cz_tty_t *t, int argc, char **argv) { return cp_mv(t, argc, argv, true); }
CZ_SHELL_CMD(mv, "mv SRC... DST - move / rename files", cmd_mv);

static int remove_tree(cz_tty_t *t, const char *path, int depth)
{
    if (depth > 32)
        return cz_shell_error(t, "rm", path, -CZ_EINVAL);
    /* collect names first: deleting while iterating is not safe on FAT */
    cz_dir_t *d;
    int r = cz_opendir(path, &d);
    if (r < 0)
        return cz_shell_error(t, "rm", path, r);
    cz_dirent_t *ent = cz_malloc(sizeof(*ent));
    char **names = NULL;
    bool *isdir = NULL;
    int n = 0, cap = 0, rc = ent ? 0 : 1;
    while (rc == 0 && cz_readdir(d, ent) == 1) {
        if (!strcmp(ent->name, ".") || !strcmp(ent->name, ".."))
            continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            char **nn = cz_realloc(names, (size_t)cap * sizeof(*nn));
            bool *nd = nn ? cz_realloc(isdir, (size_t)cap * sizeof(*nd)) : NULL;
            if (nn)
                names = nn;
            if (nd)
                isdir = nd;
            if (!nn || !nd) {
                rc = cz_shell_error(t, "rm", NULL, -CZ_ENOMEM);
                break;
            }
        }
        if (!(names[n] = strdup(ent->name))) {
            rc = 1;
            break;
        }
        isdir[n++] = ent->is_dir;
    }
    cz_closedir(d);
    cz_free(ent);
    char *sub = cz_malloc(SH_PATH_MAX);
    for (int i = 0; i < n; i++) {
        if (rc == 0 && sub && sh_path_join(sub, SH_PATH_MAX, path, names[i]) == 0) {
            if (isdir[i]) {
                rc = remove_tree(t, sub, depth + 1);
            } else if ((r = cz_unlink(sub)) < 0) {
                rc = cz_shell_error(t, "rm", sub, r);
            }
            if (rc == 0 && cz_shell_interrupted(t))
                rc = 130;
        }
        cz_free(names[i]);
    }
    cz_free(sub);
    cz_free(names);
    cz_free(isdir);
    if (rc == 0 && (r = cz_unlink(path)) < 0)
        rc = cz_shell_error(t, "rm", path, r);
    return rc;
}

static int cmd_rm(cz_tty_t *t, int argc, char **argv)
{
    if (!sh_vfs_check(t, "rm"))
        return 1;
    sh_opt_t o;
    int i = sh_getopt(t, argc, argv, "rRf", &o);
    if (i < 0)
        return 2;
    bool rec = o.on['r'] || o.on['R'], force = o.on['f'];
    if (i >= argc && !force) {
        cz_tty_puts(t, "usage: rm [-r] [-f] PATH...\n");
        return 2;
    }
    int rc = 0;
    for (; i < argc; i++) {
        char path[SH_PATH_MAX];
        if (resolve_arg(t, "rm", argv[i], path) < 0) {
            rc = 1;
            continue;
        }
        if (!strcmp(path, "/") || cz_is_mounted(path)) {
            cz_tty_printf(t, "rm: refusing to remove %s\n", path);
            rc = 1;
            continue;
        }
        cz_stat_t st;
        int r = cz_stat(path, &st);
        if (r < 0) {
            if (!force)
                rc = cz_shell_error(t, "rm", argv[i], r);
            continue;
        }
        if (st.is_dir) {
            if (!rec) {
                cz_tty_printf(t, "rm: %s: is a directory (use -r)\n", argv[i]);
                rc = 1;
                continue;
            }
            r = remove_tree(t, path, 0);
            if (r)
                rc = r;
            if (r == 130)
                break;
            continue;
        }
        r = cz_unlink(path);
        if (r < 0)
            rc = cz_shell_error(t, "rm", argv[i], r);
    }
    return rc;
}
CZ_SHELL_CMD(rm, "rm [-r] [-f] PATH... - remove files (and directories with -r)", cmd_rm);

/* ======================= mkdir / rmdir / touch =================================== */
static int cmd_mkdir(cz_tty_t *t, int argc, char **argv)
{
    if (!sh_vfs_check(t, "mkdir"))
        return 1;
    sh_opt_t o;
    int i = sh_getopt(t, argc, argv, "p", &o);
    if (i < 0)
        return 2;
    if (i >= argc) {
        cz_tty_puts(t, "usage: mkdir [-p] DIR...\n");
        return 2;
    }
    int rc = 0;
    for (; i < argc; i++) {
        char path[SH_PATH_MAX];
        if (resolve_arg(t, "mkdir", argv[i], path) < 0) {
            rc = 1;
            continue;
        }
        int r;
        if (o.on['p']) {
            r = 0;
            for (char *s = path + 1;; s++) {
                if (*s != '/' && *s)
                    continue;
                char save = *s;
                *s = 0;
                cz_stat_t st;
                if (cz_stat(path, &st) < 0)
                    r = cz_mkdir(path);
                else if (!st.is_dir)
                    r = -CZ_ENOTDIR;
                *s = save;
                if (r < 0 || !save)
                    break;
            }
        } else {
            r = cz_mkdir(path);
        }
        if (r < 0)
            rc = cz_shell_error(t, "mkdir", argv[i], r);
    }
    return rc;
}
CZ_SHELL_CMD(mkdir, "mkdir [-p] DIR... - create directories", cmd_mkdir);

static int cmd_rmdir(cz_tty_t *t, int argc, char **argv)
{
    if (!sh_vfs_check(t, "rmdir"))
        return 1;
    if (argc < 2) {
        cz_tty_puts(t, "usage: rmdir DIR...\n");
        return 2;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        char path[SH_PATH_MAX];
        cz_stat_t st;
        if (resolve_arg(t, "rmdir", argv[i], path) < 0) {
            rc = 1;
            continue;
        }
        int r = cz_stat(path, &st);
        if (r == 0 && !st.is_dir)
            r = -CZ_ENOTDIR;
        if (r == 0) {
            cz_dir_t *d;
            cz_dirent_t *ent = cz_malloc(sizeof(*ent));
            if (ent && cz_opendir(path, &d) == 0) {
                while (cz_readdir(d, ent) == 1) {
                    if (strcmp(ent->name, ".") && strcmp(ent->name, "..")) {
                        r = -39;          /* ENOTEMPTY */
                        break;
                    }
                }
                cz_closedir(d);
            }
            cz_free(ent);
        }
        if (r == 0)
            r = cz_unlink(path);
        if (r < 0)
            rc = cz_shell_error(t, "rmdir", argv[i], r);
    }
    return rc;
}
CZ_SHELL_CMD(rmdir, "rmdir DIR... - remove empty directories", cmd_rmdir);

static int cmd_touch(cz_tty_t *t, int argc, char **argv)
{
    if (!sh_vfs_check(t, "touch"))
        return 1;
    if (argc < 2) {
        cz_tty_puts(t, "usage: touch FILE...\n");
        return 2;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        char path[SH_PATH_MAX];
        if (resolve_arg(t, "touch", argv[i], path) < 0) {
            rc = 1;
            continue;
        }
        cz_file_t *f;
        int r = cz_open(path, CZ_O_WRONLY | CZ_O_CREAT, &f);
        if (r == 0)
            r = cz_close(f);
        if (r < 0)
            rc = cz_shell_error(t, "touch", argv[i], r);
    }
    return rc;
}
CZ_SHELL_CMD(touch, "touch FILE... - create empty files", cmd_touch);

/* ======================= df / stat =============================================== */
static int df_one(cz_tty_t *t, const char *path, const char *label)
{
    u64 total = 0, freeb = 0;
    int r = cz_statfs ? cz_statfs(path, &total, &freeb) : -CZ_ENOSYS;
    if (r < 0)
        return cz_shell_error(t, "df", label, r);
    char ts[16], us[16], fs[16];
    sh_human(total, ts);
    sh_human(total - freeb, us);
    sh_human(freeb, fs);
    unsigned pct = total ? (unsigned)((total - freeb) * 100 / total) : 0;
    cz_tty_printf(t, "%-12s %8s %8s %8s %4u%%\n", label, ts, us, fs, pct);
    return 0;
}

static int cmd_df(cz_tty_t *t, int argc, char **argv)
{
    if (!sh_vfs_check(t, "df"))
        return 1;
    cz_tty_printf(t, "%-12s %8s %8s %8s %5s\n", "Mounted on", "Size", "Used", "Avail", "Use%");
    int rc = 0;
    if (argc > 1) {
        for (int i = 1; i < argc; i++) {
            char path[SH_PATH_MAX];
            if (resolve_arg(t, "df", argv[i], path) < 0 || df_one(t, path, argv[i]))
                rc = 1;
        }
        return rc;
    }
    static const char *const mounts[] = { "/sd", "/tmp" };
    int shown = 0;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(mounts); i++) {
        if (!cz_is_mounted(mounts[i]))
            continue;
        shown++;
        if (df_one(t, mounts[i], mounts[i]))
            rc = 1;
    }
    if (!shown)
        cz_tty_puts(t, "(no file systems mounted)\n");
    return rc;
}
CZ_SHELL_CMD(df, "df [path...] - file system space usage", cmd_df);

static int cmd_stat(cz_tty_t *t, int argc, char **argv)
{
    if (!sh_vfs_check(t, "stat"))
        return 1;
    if (argc < 2) {
        cz_tty_puts(t, "usage: stat PATH...\n");
        return 2;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        char path[SH_PATH_MAX];
        cz_stat_t st;
        if (resolve_arg(t, "stat", argv[i], path) < 0) {
            rc = 1;
            continue;
        }
        int r = stat_path(path, &st);
        if (r < 0) {
            rc = cz_shell_error(t, "stat", argv[i], r);
            continue;
        }
        char date[20] = "unknown";
        if (st.mtime > 0)
            sh_time_format(st.mtime, date);
        cz_tty_printf(t, "  File: %s\n  Type: %s\n  Size: %llu\nModify: %s\n", path,
                      st.is_dir ? "directory" : "regular file", (unsigned long long)st.size, date);
    }
    return rc;
}
CZ_SHELL_CMD(stat, "stat PATH... - show file information", cmd_stat);
