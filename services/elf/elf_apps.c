/* ELF apps from /sd/apps: the scan that registers them with the launcher,
 * and the run that loads one, starts it and frees it again (include/cz/elfapp.h). */
#include "elf_priv.h"
#include <cz/kernel.h>
#include <cz/audio_stream.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <setjmp.h>
#include <string.h>
#include <stdio.h>

/* ---------------------------------------------------------------- exports -- */
extern const cz_export_t cz_exports[] CZ_WEAK;          /* tools/build.py writes them */
extern const u32 cz_exports_count CZ_WEAK;

int cz_export_count(void) { return &cz_exports_count ? (int)cz_exports_count : 0; }

const cz_export_t *cz_export_get(int i)
{
    return i >= 0 && i < cz_export_count() ? &cz_exports[i] : NULL;
}

const void *cz_export_find(const char *name)
{
    int lo = 0, hi = cz_export_count() - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = strcmp(name, cz_exports[mid].name);
        if (!c)
            return cz_exports[mid].addr;
        if (c < 0)
            hi = mid - 1;
        else
            lo = mid + 1;
    }
    return NULL;
}

static const void *k_resolve(const char *name, void *ctx)
{
    (void)ctx;
    return cz_export_find(name);
}
static void *k_alloc(size_t align, size_t size) { return cz_memalign(align, size); }
static void k_free(void *p) { cz_free(p); }

const elf_env_t elf_kernel_env = { k_resolve, NULL, k_alloc, k_free };

/* ------------------------------------------------------------------ files -- */
int elf_read_file(const char *path, u8 **buf, size_t *len)
{
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r < 0)
        return r;
    if (st.is_dir)
        return -CZ_EISDIR;
    if (st.size > ELF_MAX_FILE)
        return -CZ_ENOMEM;
    char *data;
    r = cz_read_file(path, &data, len);
    if (r < 0)
        return r;
    *buf = (u8 *)data;
    return 0;
}

static bool id_ok(const char *id)
{
    if (!id[0])
        return false;
    for (const char *p = id; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-' || *p == '.'))
            return false;
    return true;
}

int elf_read_info(const u8 *buf, size_t len, cz_elf_app_info_t *info, char *err, size_t errlen)
{
    memset(info, 0, sizeof(*info));
    long n = elf_peek(buf, len, "cz_app_info", info, sizeof(*info));
    if (n == -CZ_ENOENT) {
        snprintf(err, errlen, "no cz_app_info (declare the app with CZ_ELF_APP)");
        return -CZ_EINVAL;
    }
    if (n < 0) {
        snprintf(err, errlen, "not an AArch64 ELF app (-fPIC -shared)");
        return -CZ_EINVAL;
    }
    if ((size_t)n < sizeof(*info) || info->magic != CZ_ELF_APP_MAGIC) {
        snprintf(err, errlen, "cz_app_info is not a CZ_ELF_APP descriptor");
        return -CZ_EINVAL;
    }
    if (info->abi != CZ_ELF_ABI) {
        snprintf(err, errlen, "built for app ABI %u, this kernel has %u: rebuild it", (unsigned)info->abi,
                 (unsigned)CZ_ELF_ABI);
        return -CZ_EINVAL;
    }
    info->id[sizeof(info->id) - 1] = 0;
    info->title[sizeof(info->title) - 1] = 0;
    if (!id_ok(info->id)) {
        snprintf(err, errlen, "bad id \"%s\" (a-z, 0-9, . _ -)", info->id);
        return -CZ_EINVAL;
    }
    return 0;
}

/* ------------------------------------------------------------------ table -- */
static elf_app_t tab[ELF_MAX_APPS];
static cz_mutex_t mx = CZ_MUTEX_INIT(mx);

elf_app_t *elf_app_slot(int i) { return i >= 0 && i < ELF_MAX_APPS ? &tab[i] : NULL; }

static void release(elf_app_t *e)
{
    if (e->registered)
        cz_app_unregister(&e->app);
    cz_free(e->icon);
    memset(e, 0, sizeof(*e));
}

static void elf_run(const cz_app_t *self, void *arg);

/* (re)read one file into its slot: registered if it is a good app */
static void load_entry(elf_app_t *e, const char *path, const cz_stat_t *st)
{
    if (e->registered) {
        cz_app_unregister(&e->app);
        e->registered = false;
    }
    cz_free(e->icon);
    e->icon = NULL;
    strlcpy(e->path, path, sizeof(e->path));
    e->size = st->size;
    e->mtime = st->mtime;
    e->err[0] = 0;
    u8 *buf;
    size_t len;
    int r = elf_read_file(path, &buf, &len);
    if (r < 0) {
        snprintf(e->err, sizeof(e->err), "cannot read it (%d)", r);
        CZ_LOGW(ELF_TAG, "%s: %s", path, e->err);
        return;
    }
    cz_elf_app_info_t info;
    r = elf_read_info(buf, len, &info, e->err, sizeof(e->err));
    if (r == 0) {
        u16 *icon = cz_malloc(32 * 32 * sizeof(u16));
        if (icon && elf_peek(buf, len, "cz_app_icon", icon, 32 * 32 * sizeof(u16)) == 32 * 32 * sizeof(u16))
            e->icon = icon;
        else
            cz_free(icon);
    }
    cz_free(buf);
    if (r < 0) {
        CZ_LOGW(ELF_TAG, "%s: %s", path, e->err);
        return;
    }
    strlcpy(e->id, info.id, sizeof(e->id));
    strlcpy(e->title, info.title[0] ? info.title : info.id, sizeof(e->title));
    memset(&e->app, 0, sizeof(e->app));
    e->app.id = e->id;
    e->app.title = e->title;
    e->app.icon = e->icon;
    char c0 = info.id[0];
    e->app.glyph = info.glyph ? info.glyph : (char)(c0 >= 'a' && c0 <= 'z' ? c0 - 'a' + 'A' : c0);
    e->app.color = info.color;
    e->app.flags = info.flags;
    e->app.order = info.order ? info.order : 100;
    e->app.run = elf_run;
    r = cz_app_register(&e->app);
    if (r == -CZ_EEXIST) {
        snprintf(e->err, sizeof(e->err), "the id \"%s\" is taken by another app", e->id);
        CZ_LOGW(ELF_TAG, "%s: %s", path, e->err);
        return;
    }
    if (r < 0) {
        snprintf(e->err, sizeof(e->err), "cannot register it (%d)", r);
        CZ_LOGW(ELF_TAG, "%s: %s", path, e->err);
        return;
    }
    e->registered = true;
    CZ_LOGI(ELF_TAG, "app %s (%s) from %s", e->id, e->title, path);
}

static bool elf_name(const char *n)
{
    size_t l = strlen(n);
    return n[0] != '.' && l > 4 && !strcasecmp(n + l - 4, ".elf");
}

int cz_elfapp_scan(void)
{
    cz_mutex_lock(&mx);
    for (int i = 0; i < ELF_MAX_APPS; i++)
        tab[i].seen = false;
    cz_dir_t *d = NULL;
    if (cz_is_mounted("/sd") && cz_opendir(CZ_ELF_APP_DIR, &d) == 0) {
        cz_dirent_t *de = cz_malloc(sizeof(*de));
        while (de && cz_readdir(d, de) == 1) {
            if (de->is_dir || !elf_name(de->name))
                continue;
            char path[96];
            if (snprintf(path, sizeof path, "%s/%s", CZ_ELF_APP_DIR, de->name) >= (int)sizeof path)
                continue;
            cz_stat_t st;
            if (cz_stat(path, &st) < 0)
                continue;
            elf_app_t *e = NULL, *free_slot = NULL;
            for (int i = 0; i < ELF_MAX_APPS; i++) {
                if (tab[i].used && !strcmp(tab[i].path, path))
                    e = &tab[i];
                else if (!tab[i].used && !free_slot)
                    free_slot = &tab[i];
            }
            if (e) {
                e->seen = true;
                e->gone = false;
                if ((e->size == st.size && e->mtime == st.mtime) || e->running)
                    continue;                  /* unchanged (or busy: later) */
            } else {
                if (!free_slot) {
                    CZ_LOGW(ELF_TAG, "more than %d apps in %s: %s left out", ELF_MAX_APPS, CZ_ELF_APP_DIR, path);
                    continue;
                }
                e = free_slot;
                e->used = e->seen = true;
            }
            load_entry(e, path, &st);
        }
        cz_free(de);
        cz_closedir(d);
    }
    int n = 0;
    for (int i = 0; i < ELF_MAX_APPS; i++) {
        elf_app_t *e = &tab[i];
        if (e->used && !e->seen) {
            if (e->running) {
                e->gone = true;                /* freed when it returns */
                if (e->registered) {
                    cz_app_unregister(&e->app);
                    e->registered = false;
                }
            } else {
                if (e->registered)             /* a refused file goes quietly */
                    CZ_LOGI(ELF_TAG, "app %s removed: %s is gone", e->id, e->path);
                release(e);
            }
        }
        n += e->registered;
    }
    cz_mutex_unlock(&mx);
    return n;
}

/* Called from the exception handler: reads the table, takes no lock. */
bool cz_elfapp_where(uintptr_t addr, char *buf, size_t n)
{
    for (int i = 0; i < ELF_MAX_APPS; i++) {
        const elf_app_t *e = &tab[i];
        if (e->used && e->base && addr >= e->base && addr - e->base < e->memsize) {
            const char *f = strrchr(e->path, '/');
            snprintf(buf, n, "%s+0x%lx", f ? f + 1 : e->path, (unsigned long)(addr - e->base));
            return true;
        }
    }
    return false;
}

/* -------------------------------------------------------------------- run -- */
static int load_and_run(elf_app_t *e, void *arg, char *err, size_t errlen)
{
    u8 *buf;
    size_t len;
    int r = elf_read_file(e->path, &buf, &len);
    if (r < 0) {
        snprintf(err, errlen, "cannot read %s (%d)", e->path, r);
        return r;
    }
    elf_image_t im;
    r = elf_load(&im, buf, len, &elf_kernel_env, err, errlen);
    cz_free(buf);
    if (r < 0)
        return r;
    const cz_elf_app_info_t *info = elf_sym(&im, "cz_app_info");
    uintptr_t m = info ? (uintptr_t)info->main : 0;
    if (!info || info->magic != CZ_ELF_APP_MAGIC || info->abi != CZ_ELF_ABI ||
        m < (uintptr_t)im.mem || m >= (uintptr_t)im.mem + im.size) {
        snprintf(err, errlen, "no main() in its CZ_ELF_APP descriptor");
        elf_unload(&im, &elf_kernel_env);
        return -CZ_EINVAL;
    }
    cz_icache_sync(im.mem, im.size);
    e->base = (uintptr_t)im.mem;
    e->memsize = im.size;
    CZ_LOGI(ELF_TAG, "%s loaded at %p (%u bytes, %u relocations, %u kernel symbols)", e->id, (void *)im.mem,
            (unsigned)im.size, (unsigned)im.nrela, (unsigned)im.nimports);
    uintptr_t lo = (uintptr_t)im.mem, hi = lo + im.size;
    jmp_buf unwind;
    int why = setjmp(unwind);
    if (why == 0) {
        cz_thread_image_enter(lo, hi, &unwind);
        elf_run_init(&im);
        info->main(arg);
        elf_run_fini(&im);
    }
    cz_thread_image_leave();
    cz_audio_stream_close_thread(cz_thread_self());  /* sound it left open */
    if (why) {
        /* Ended in the middle of its code, by a fault or because it kept the
         * CPU.  Whatever still points into the image (callbacks, helper
         * threads on their way out) must not hit freed memory, so the image
         * and what the app allocated stay until the next start of the system. */
        int left = cz_image_abandon(lo, hi);
        snprintf(err, errlen, "%s", why == CZ_UNWIND_FAULT ? "crashed" : "did not respond, ended");
        CZ_LOGE(ELF_TAG, "%s ended by force: %u bytes of it stay allocated, %d more thread%s to end", e->id,
                (unsigned)im.size, left, left == 1 ? "" : "s");
        return -CZ_EIO;
    }
    e->base = 0;
    elf_unload(&im, &elf_kernel_env);
    CZ_LOGI(ELF_TAG, "%s unloaded", e->id);
    return 0;
}

static void elf_run(const cz_app_t *self, void *arg)
{
    elf_app_t *e = CZ_CONTAINER_OF(self, elf_app_t, app);
    e->running++;
    e->thread = cz_thread_self();
    char err[128];
    int r = load_and_run(e, arg, err, sizeof err);
    if (r < 0) {
        CZ_LOGE(ELF_TAG, "%s: %s", e->path, err);
        strlcpy(e->err, err, sizeof(e->err));
        char msg[160];
        const char *u = strstr(err, "undefined symbol");
        if (u && (u = strchr(u, ':')))         /* the toast is one line: the names matter */
            snprintf(msg, sizeof msg, "%s needs%s", e->title, u + 1);
        else
            snprintf(msg, sizeof msg, "%s: %s", e->title, err);
        cz_ui_toast(msg, 4000);
    }
    cz_mutex_lock(&mx);
    if (--e->running == 0 && e->gone)
        release(e);
    cz_mutex_unlock(&mx);
}
