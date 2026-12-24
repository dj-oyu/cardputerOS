/* User apps on the SD card: the list of installed apps, loading, install and
 * remove (include/cz/appmod.h; docs/modules/appmod.md).
 *
 * Memory is never given back: list entries because the UI and the launcher
 * keep pointers to them, images because an app may have left a thread, a
 * timer or a callback behind.  So an app keeps its static data between two
 * starts, as a built-in one does.  Replacing an app that has been started
 * leaves its old image in RAM until the next boot. */
#include <cz/appmod.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>
#include "czapp.h"

#define TAG       "appmod"
#define MAX_APPS  32
#define MAX_BAD   16

/* made by tools/build.py from the public headers (tools/appsdk.py) */
extern const czapp_export_t cz__app_exports[];
extern const u64 cz__app_exports_count;

typedef struct image {
    struct image *next;           /* every image ever loaded */
    u32  crc, size;
    u8  *base;
    const char *id;
    void (*main)(void *arg);
    int  ncmds;
    struct { char name[24]; cz_shell_fn fn; } cmd[CZAPP_MAX_CMDS];
} image_t;

typedef struct {
    cz_app_t app;                 /* first: what the UI sees */
    bool present, seen;
    char id[24], title[32], version[16];
    char path[64];
    u32  crc, file_size, mem_size;
    u16 *icon;
    int  ncmds;
    cz_shell_cmd_t cmd[CZAPP_MAX_CMDS];
    image_t *image;
} entry_t;

static entry_t *entries[MAX_APPS];
static int nentries;
static u32 generation;
u32 cz_appmod_generation(void) { return generation; }
static image_t *images;
static cz_mutex_t lock = CZ_MUTEX_INIT(lock);     /* list and loading; all of them read the card */

extern const cz_app_t __app_start[], __app_end[];

/* ---- the list ---------------------------------------------------------------- */
int cz_appmod_count(void)
{
    int n = 0;
    for (int i = 0; i < nentries; i++)
        n += entries[i]->present;
    return n;
}

const cz_app_t *cz_appmod_get(int index)
{
    for (int i = 0; i < nentries; i++)
        if (entries[i]->present && index-- == 0)
            return &entries[i]->app;
    return NULL;
}

const cz_shell_cmd_t *cz_appmod_cmd(int index)
{
    for (int i = 0; i < nentries; i++) {
        if (!entries[i]->present)
            continue;
        if (index < entries[i]->ncmds)
            return index < 0 ? NULL : &entries[i]->cmd[index];
        index -= entries[i]->ncmds;
    }
    return NULL;
}

static entry_t *find(const char *id)
{
    for (int i = 0; i < nentries; i++)
        if (strcmp(entries[i]->id, id) == 0)
            return entries[i];
    return NULL;
}

int cz_appmod_info(const char *id, cz_appmod_info_t *out)
{
    entry_t *e = find(id);
    if (!e || !e->present)
        return -CZ_ENOENT;
    memset(out, 0, sizeof(*out));
    strlcpy(out->id, e->id, sizeof(out->id));
    strlcpy(out->version, e->version, sizeof(out->version));
    strlcpy(out->path, e->path, sizeof(out->path));
    out->file_size = e->file_size;
    out->mem_size = e->mem_size;
    out->loaded = e->image && e->image->crc == e->crc;
    out->base = out->loaded ? (uintptr_t)e->image->base : 0;
    return 0;
}

const char *cz_appmod_at(uintptr_t addr, u32 *off)
{
    for (const image_t *im = images; im; im = im->next)
        if (addr >= (uintptr_t)im->base && addr < (uintptr_t)im->base + im->size) {
            *off = (u32)(addr - (uintptr_t)im->base);
            return im->id;
        }
    return NULL;
}

static bool builtin(const char *id)
{
    for (const cz_app_t *a = __app_start; a < __app_end; a++)
        if (a->id && strcmp(a->id, id) == 0)
            return true;
    return false;
}

/* ---- scanning the card ----------------------------------------------------------- */
/* The launcher scans every time it opens: complain about a file only once. */
static void complain(const char *name, const char *why)
{
    static u64 bad[MAX_BAD];
    static int nbad;
    u64 h = czapp_hash(name) ^ czapp_hash(why);
    for (int i = 0; i < MAX_BAD; i++)
        if (bad[i] == h)
            return;
    bad[nbad++ % MAX_BAD] = h;
    CZ_LOGW(TAG, "%s: %s", name, why);
}

static int read_at(cz_file_t *f, u32 off, void *buf, size_t n)
{
    i64 at = cz_seek(f, off, CZ_SEEK_SET);
    if (at < 0)
        return (int)at;
    ssize_t r = cz_read(f, buf, n);
    return r < 0 ? (int)r : (size_t)r == n ? 0 : -CZ_EIO;
}

static int app_cmd(cz_tty_t *tty, int argc, char **argv);

/* Fill e from a file whose header is h.  0 or -CZ_E*; e is only changed on
 * success, and without blocking, so nobody sees half of it. */
static int read_entry(cz_file_t *f, const czapp_hdr_t *h, entry_t *e)
{
    czapp_cmd_t cmd[CZAPP_MAX_CMDS];
    u16 *icon = NULL;
    char *str = NULL;
    int r = read_at(f, h->cmd_off, cmd, h->cmd_count * sizeof(cmd[0]));
    if (r == 0 && h->cmd_count) {
        str = cz_malloc(h->str_size);           /* kept: the names of the commands */
        r = str ? read_at(f, h->str_off, str, h->str_size) : -CZ_ENOMEM;
        if (r == 0)
            str[h->str_size - 1] = 0;
        for (u32 i = 0; r == 0 && i < h->cmd_count; i++)
            if (cmd[i].name >= h->str_size || cmd[i].help >= h->str_size)
                r = -CZ_EIO;
    }
    if (r == 0 && h->icon_off) {
        icon = cz_malloc(CZAPP_ICON_SIZE);
        r = icon ? read_at(f, h->icon_off, icon, CZAPP_ICON_SIZE) : -CZ_ENOMEM;
    }
    if (r < 0) {
        cz_free(str);
        cz_free(icon);
        return r;
    }
    strlcpy(e->id, h->id, sizeof(e->id));
    strlcpy(e->title, h->title, sizeof(e->title));
    strlcpy(e->version, h->version, sizeof(e->version));
    e->crc = h->crc;
    e->file_size = h->file_size;
    e->mem_size = h->mem_size;
    if (icon && e->icon) {
        memcpy(e->icon, icon, CZAPP_ICON_SIZE);
        cz_free(icon);
    } else if (icon) {
        e->icon = icon;
    }
    e->ncmds = (int)h->cmd_count;
    for (int i = 0; i < e->ncmds; i++)
        e->cmd[i] = (cz_shell_cmd_t){ str + cmd[i].name, str + cmd[i].help, app_cmd };
    e->app = (cz_app_t){
        .id = e->id, .title = e->title, .icon = h->icon_off ? e->icon : NULL, .glyph = h->glyph,
        .color = h->color, .flags = h->flags | CZ_APP_F_EXTERNAL, .order = h->order,
    };
    return 0;
}

static bool scan_file(const char *name)
{
    char path[sizeof(((entry_t *)0)->path)];
    if (snprintf(path, sizeof(path), CZ_APPS_DIR "/%s", name) >= (int)sizeof(path)) {
        complain(name, "file name too long");
        return false;
    }
    cz_file_t *f;
    if (cz_open(path, CZ_O_RDONLY, &f) < 0)
        return false;
    czapp_hdr_t h;
    const char *why = read_at(f, 0, &h, sizeof(h)) < 0 ? "not an app package"
                                                       : czapp_check_header(&h, (u64)cz_fsize(f), CZ_APP_ABI);
    entry_t *e = why ? NULL : find(h.id);
    bool changed = false;
    if (!why && builtin(h.id))
        why = "an app with this id is built in";
    else if (e && e->seen)
        why = "another file has the same id";
    if (!why && !e) {                 /* a new one: in the list, but not present yet */
        if (nentries == MAX_APPS)
            why = "too many apps";
        else if (!(e = cz_calloc(1, sizeof(*e))))
            why = "out of memory";
        else
            entries[nentries++] = e;
    }
    if (!why) {
        changed = !e->present || e->crc != h.crc || e->file_size != h.file_size;
        if (changed && read_entry(f, &h, e) < 0) {
            why = "read error";
            changed = false;
        } else {
            strlcpy(e->path, path, sizeof(e->path));
            e->present = true;
        }
        e->seen = true;
    }
    cz_close(f);
    if (why)
        complain(name, why);
    return changed;
}

int cz_appmod_rescan(void)
{
    if (!cz_is_mounted("/sd"))
        return -CZ_ENODEV;            /* e.g. exported over USB: keep the list */
    cz_mutex_lock(&lock);
    bool changed = false;
    for (int i = 0; i < nentries; i++)
        entries[i]->seen = false;
    cz_dir_t *d;
    int r = cz_opendir(CZ_APPS_DIR, &d);
    if (r == 0) {
        cz_dirent_t ent;
        while ((r = cz_readdir(d, &ent)) > 0) {
            size_t n = strlen(ent.name);
            if (!ent.is_dir && ent.name[0] != '.' && n > 4 && strcasecmp(ent.name + n - 4, ".app") == 0)
                changed |= scan_file(ent.name);
        }
        cz_closedir(d);
    } else if (r == -CZ_ENOENT) {
        r = 0;                        /* no directory: no apps */
    }
    for (int i = 0; r == 0 && i < nentries; i++)
        if (entries[i]->present && !entries[i]->seen) {
            entries[i]->present = false;
            changed = true;
        }
    generation += changed;
    cz_mutex_unlock(&lock);
    return r < 0 ? r : changed;
}

/* ---- loading ------------------------------------------------------------------------ */
/* Read and check a whole package.  The buffer is the caller's to free. */
static u8 *read_package(const char *path, size_t *len, char *err, size_t errlen)
{
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r < 0 || st.is_dir || st.size > CZAPP_MAX_FILE) {
        snprintf(err, errlen, "%s", r < 0 ? "cannot read the file" : "not an app package");
        return NULL;
    }
    char *data;
    if (cz_read_file(path, &data, len) < 0) {
        snprintf(err, errlen, "cannot read the file");
        return NULL;
    }
    const char *why = czapp_check((const u8 *)data, *len, CZ_APP_ABI);
    const char *sym = why ? NULL : czapp_missing((const u8 *)data, cz__app_exports, cz__app_exports_count);
    if (why)
        snprintf(err, errlen, "%s", why);
    else if (sym)
        snprintf(err, errlen, "needs another CardputerOS version (no %s)", sym);
    if (!why && !sym)
        return (u8 *)data;
    cz_free(data);
    return NULL;
}

static image_t *load(entry_t *e, char *err, size_t errlen)
{
    cz_mutex_lock(&lock);
    image_t *im = e->image;
    if (im && im->crc == e->crc)
        goto out;
    im = NULL;
    u64 t0 = cz_time_us();
    size_t len;
    u8 *file = read_package(e->path, &len, err, errlen);
    if (!file)
        goto out;
    const czapp_hdr_t *h = (const czapp_hdr_t *)file;
    if (strcmp(h->id, e->id) != 0) {
        snprintf(err, errlen, "the file changed: run app rescan");
        cz_free(file);
        goto out;
    }
    im = cz_calloc(1, sizeof(*im));
    u8 *mem = cz_memalign(CZAPP_ALIGN, h->mem_size);
    if (!im || !mem) {
        snprintf(err, errlen, "out of memory");
        cz_free(im);
        cz_free(mem);
        cz_free(file);
        im = NULL;
        goto out;
    }
    czapp_link(file, mem, cz__app_exports, cz__app_exports_count);
    cz_icache_sync(mem, h->img_size);
    cz_exec_add(mem, h->img_size);          /* for good: images are never freed */
    im->crc = h->crc;
    im->size = h->mem_size;
    im->base = mem;
    im->id = e->id;
    im->main = (void (*)(void *))(mem + h->main);
    im->ncmds = (int)h->cmd_count;
    const czapp_cmd_t *c = (const czapp_cmd_t *)(file + h->cmd_off);
    for (int i = 0; i < im->ncmds; i++) {
        strlcpy(im->cmd[i].name, (const char *)file + h->str_off + c[i].name, sizeof(im->cmd[i].name));
        im->cmd[i].fn = (cz_shell_fn)(mem + c[i].fn);
    }
    im->next = images;
    images = im;
    e->image = im;
    cz_free(file);
    CZ_LOGI(TAG, "%s %s loaded at %p (%u KiB, %u ms)", e->id, e->version, (void *)mem, im->size >> 10,
            (unsigned)((cz_time_us() - t0) / 1000));
out:
    cz_mutex_unlock(&lock);
    return im;
}

int cz_appmod_run(const cz_app_t *app, void *arg, char *err, size_t errlen)
{
    entry_t *e = find(app->id);
    if (!e || &e->app != app) {
        snprintf(err, errlen, "not a user app");
        return -CZ_EINVAL;
    }
    image_t *im = load(e, err, errlen);
    if (!im)
        return -CZ_EIO;
    im->main(arg);
    return 0;
}

/* Every shell command of every user app: argv[0] says which one. */
static int app_cmd(cz_tty_t *tty, int argc, char **argv)
{
    for (int i = 0; i < nentries; i++) {
        entry_t *e = entries[i];
        for (int k = 0; e->present && k < e->ncmds; k++) {
            if (strcmp(e->cmd[k].name, argv[0]) != 0)
                continue;
            char err[96] = "";
            image_t *im = load(e, err, sizeof(err));
            for (int c = 0; im && c < im->ncmds; c++)
                if (strcmp(im->cmd[c].name, argv[0]) == 0)
                    return im->cmd[c].fn(tty, argc, argv);
            cz_tty_printf(tty, "%s: cannot load %s: %s\n", argv[0], e->path, err);
            return 126;
        }
    }
    cz_tty_printf(tty, "%s: the app was removed\n", argv[0]);
    return 127;
}

/* ---- install / remove ------------------------------------------------------------------ */
int cz_appmod_install(const char *path, char *id, char *err, size_t errlen)
{
    size_t len;
    u8 *file = read_package(path, &len, err, errlen);
    if (!file)
        return -CZ_EINVAL;
    const czapp_hdr_t *h = (const czapp_hdr_t *)file;
    strlcpy(id, h->id, 24);
    char dst[64], tmp[64];
    snprintf(dst, sizeof(dst), CZ_APPS_DIR "/%s.app", id);
    entry_t *e = find(id);
    if (e && e->present)              /* whatever its file is called */
        strlcpy(dst, e->path, sizeof(dst));
    snprintf(tmp, sizeof(tmp), CZ_APPS_DIR "/%s.new", id);
    int r = -CZ_EEXIST;
    if (builtin(id)) {
        snprintf(err, errlen, "an app with this id is built in");
    } else {
        /* a full card or a power cut leaves the old version in place */
        r = cz_mkdir_p(CZ_APPS_DIR);
        if (r == 0)
            r = cz_write_file(tmp, file, len);
        if (r >= 0)
            r = cz_rename(tmp, dst);
        if (r < 0) {
            cz_unlink(tmp);
            snprintf(err, errlen, "cannot write %s (error %d)", dst, r);
        }
    }
    cz_free(file);
    if (r >= 0)
        r = cz_appmod_rescan();
    return r < 0 ? r : 0;
}

int cz_appmod_remove(const char *id)
{
    entry_t *e = find(id);
    if (!e || !e->present)
        return -CZ_ENOENT;
    int r = cz_unlink(e->path);
    if (r == 0)
        cz_appmod_rescan();
    return r;
}

static int appmod_init(void)          /* before the UI (init calls of a level run by name) */
{
    if (cz_appmod_rescan() >= 0 && nentries)
        CZ_LOGI(TAG, "%d user apps in " CZ_APPS_DIR, cz_appmod_count());
    return 0;
}
CZ_INIT(appmod_init, CZ_INIT_APP);
