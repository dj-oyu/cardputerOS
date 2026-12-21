/* The picker returns an absolute path on the virtual SD, or no selection. */
#ifdef CZ_ZCODE
#include <cz/ui.h>
#include <cz/vfs.h>
#include <cz/mem.h>
#include <cz/kernel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

size_t cz_zcode_heap(void)
{
    cz_heap_stats_t stats;
    cz_heap_stats(&stats);
    return stats.used;
}

#define MAX_ITEMS 512

static int compare_names(const void *a, const void *b)
{
    const char *x = *(const char *const *)a;
    const char *y = *(const char *const *)b;
    int xd = x[strlen(x)-1] == '/', yd = y[strlen(y)-1] == '/';
    return xd == yd ? strcasecmp(x, y) : yd - xd;
}

static bool editable(const char *name)
{
    const char *ext = strrchr(name, '.');
    return ext && (!strcasecmp(ext, ".md") || !strcasecmp(ext, ".markdown") ||
                   !strcasecmp(ext, ".js") || !strcasecmp(ext, ".mjs") ||
                   !strcasecmp(ext, ".ts") || !strcasecmp(ext, ".tsx") || !strcasecmp(ext, ".jsx"));
}

static int choose_entry(const char *dir, char *name)
{
    cz_dir_t *d;
    if (cz_opendir(dir, &d)) return -1;
    const char **items = cz_calloc(MAX_ITEMS + 1, sizeof(*items));
    if (!items) {
        cz_closedir(d);
        return -1;
    }
    int first = strcmp(dir, "/sd") != 0;
    int count = first;
    if (first) items[0] = "../";
    cz_dirent_t ent;
    int r;
    while ((r = cz_readdir(d, &ent)) > 0) {
        if (!strcmp(ent.name, ".") || !strcmp(ent.name, "..")) continue;
        if (!ent.is_dir && !editable(ent.name)) continue;
        if (count - first >= MAX_ITEMS) {
            r = -2;
            break;
        }
        size_t n = strlen(ent.name);
        if (n == 0 || n == sizeof(ent.name)-1) continue; /* potentially truncated */
        char *item = cz_malloc(n + 2);
        if (!item) {
            r = -1;
            break;
        }
        memcpy(item, ent.name, n);
        if (ent.is_dir) item[n++] = '/';
        item[n] = 0;
        items[count++] = item;
        if (count % 32 == 0) cz_yield();
    }
    cz_closedir(d);
    if (r == 0) {
        qsort(items + first, count - first, sizeof(*items), compare_names);
        int i = cz_ui_menu(dir, items, count, 0);
        if (i >= 0) {
            strlcpy(name, items[i], 256);
            r = 1;
        }
    }
    for (int i = first; i < count; i++) cz_free((void *)items[i]);
    cz_free(items);
    return r;
}

int cz_zcode_pick(char *out, size_t cap)
{
    char dir[CZ_PATH_MAX] = "/sd", name[256];
    for (;;) {
        int rc = choose_entry(dir, name);
        if (rc <= 0) return rc;
        if (cz_path_join(out, cap, dir, name) < 0) return -1;
        if (name[strlen(name)-1] != '/') return 1;
        strlcpy(dir, out, sizeof(dir));
    }
}

/* The temporary and backup names are siblings. Never truncate either path. */
static bool siblings(const char *path, char *tmp, char *bak)
{
    const char *base = strrchr(path, '/');
    if (!base || strlen(base + 1) > 250 || strlen(path) + 4 >= CZ_PATH_MAX)
        return false;
    snprintf(tmp, CZ_PATH_MAX, "%s.tmp", path);
    snprintf(bak, CZ_PATH_MAX, "%s.bak", path);
    cz_stat_t st;
    return cz_stat(tmp, &st) == -CZ_ENOENT && cz_stat(bak, &st) == -CZ_ENOENT;
}

int cz_zcode_source(const char *path, cz_file_t **out, size_t limit)
{
    char tmp[CZ_PATH_MAX], bak[CZ_PATH_MAX];
    if (!siblings(path, tmp, bak)) return -2;
    cz_file_t *f;
    int err = cz_open(path, CZ_O_RDONLY, &f);
    if (err == -CZ_ENOENT) return -1;
    if (err) return -2;
    i64 size = cz_fsize(f);
    if (size < 0 || size > (i64)limit) {
        cz_close(f);
        return -2;
    }
    *out = f;
    return (int)size;
}

/* The context is borrowed only for this call. Rust supplies bounded chunks. */
extern int cz_zcode_stream(void *context, cz_file_t *file);

static int write_new(const char *path, void *context)
{
    cz_file_t *f;
    if (cz_open(path, CZ_O_CREAT | CZ_O_EXCL | CZ_O_WRONLY, &f)) return -1;
    bool ok = !cz_zcode_stream(context, f) && !cz_fsync(f);
    if (cz_close(f) || !ok) {
        cz_unlink(path);
        return -1;
    }
    return 0;
}

int cz_zcode_save(const char *path, void *context, int create)
{
    char tmp[CZ_PATH_MAX], bak[CZ_PATH_MAX];
    if (!siblings(path, tmp, bak)) return -1;
    if (create) return write_new(path, context);
    cz_stat_t st;
    if (cz_stat(path, &st) || st.is_dir || write_new(tmp, context)) return -1;
    if (cz_rename(path, bak)) return -1;
    if (cz_rename(tmp, path)) {
        cz_rename(bak, path);
        return -1;
    }
    return cz_unlink(bak) ? -1 : 0;
}
#endif
