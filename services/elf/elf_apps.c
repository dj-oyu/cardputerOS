/* ELF apps from /sd/apps: the scan that registers them with the launcher,
 * and the run that loads one, starts it and frees it again (include/cz/elfapp.h). */
#include "elf_priv.h"
#include <cz/fs_settings.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/vfs.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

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
    if ((size_t)n < offsetof(cz_elf_app_info_t, id) || info->magic != CZ_ELF_APP_MAGIC) {
        snprintf(err, errlen, "cz_app_info is not a CZ_ELF_APP descriptor");
        return -CZ_EINVAL;
    }
    if (info->abi != CZ_ELF_ABI) {
        snprintf(err, errlen, "built for app ABI %u, this kernel has %u: rebuild it", (unsigned)info->abi,
                 (unsigned)CZ_ELF_ABI);
        return -CZ_EINVAL;
    }
    if ((size_t)n < sizeof(*info)) {
        snprintf(err, errlen, "cz_app_info is cut short");
        return -CZ_EINVAL;
    }
    info->id[sizeof(info->id) - 1] = 0;
    info->title[sizeof(info->title) - 1] = 0;
    info->perms &= CZ_PERM_ALL;
    for (char *c = info->title; *c; c++)
        if ((u8)*c < ' ' || *c == 0x7f)
            *c = ' ';
    if (!policy_id_ok(info->id)) {
        snprintf(err, errlen, "bad id (a-z, 0-9, then also . _ -)");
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
    e->perms = info.perms;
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

/* ------------------------------------------------------------ permissions -- */
static const struct { u32 bit; const char *name, *what; } perm_tab[] = {
    { CZ_PERM_NET, "net", "the network" },
    { CZ_PERM_FILES_READ, "files-read", "your files (read)" },
    { CZ_PERM_FILES, "files", "your files (read, change, delete)" },
    { CZ_PERM_MIC, "mic", "the microphone" },
    { CZ_PERM_CAMERA, "camera", "the camera" },
    { CZ_PERM_CLIPBOARD, "clipboard", "the clipboard" },
    { CZ_PERM_GPU, "gpu", "the 3D graphics chip" },
};

const char *cz_elfapp_perm_name(u32 bit)
{
    for (size_t i = 0; i < CZ_ARRAY_SIZE(perm_tab); i++)
        if (perm_tab[i].bit == bit)
            return perm_tab[i].name;
    return NULL;
}

/* setting perm.ID = "asked,granted" */
static void perms_get(const char *id, u32 *asked, u32 *granted)
{
    char k[CZ_SETTING_KEY_MAX], *e;
    snprintf(k, sizeof k, "perm.%s", id);
    const char *v = cz_setting_get(k, "0,0");
    *asked = (u32)strtoul(v, &e, 0) & CZ_PERM_ALL;
    *granted = *e == ',' ? (u32)strtoul(e + 1, NULL, 0) & *asked : 0;
}

static int perms_put(const char *id, u32 asked, u32 granted)
{
    char k[CZ_SETTING_KEY_MAX], v[32];
    snprintf(k, sizeof k, "perm.%s", id);
    snprintf(v, sizeof v, "%u,%u", (unsigned)asked, (unsigned)granted);
    return cz_setting_set(k, v);
}

int cz_elfapp_perms(const char *id)
{
    u32 asked, granted;
    perms_get(id, &asked, &granted);
    return asked ? (int)granted : -1;
}

int cz_elfapp_set_perms(const char *id, u32 perms)
{
    if (!policy_id_ok(id) || (perms & ~(u32)CZ_PERM_ALL))
        return -CZ_EINVAL;
    u32 asked = CZ_PERM_ALL, had, granted;
    for (int k = 0; k < ELF_MAX_APPS; k++)     /* what a later version adds is still asked about */
        if (tab[k].used && tab[k].registered && !strcmp(tab[k].id, id)) {
            perms_get(id, &had, &granted);
            asked = had | tab[k].perms | perms;
        }
    return perms_put(id, asked, perms);
}

int cz_elfapp_forget(const char *id)
{
    if (!policy_id_ok(id) || strlen(id) >= sizeof(tab[0].id))
        return -CZ_EINVAL;
    char k[CZ_SETTING_KEY_MAX], pre[CZ_SETTING_KEY_MAX];
    snprintf(k, sizeof k, "perm.%s", id);
    snprintf(pre, sizeof pre, "app.%s/", id);
    int n = cz_setting_unset(k) == 0;
    const char *key;
    for (int i = 0; cz_setting_at(i, &key, NULL) == 1;) {
        if (strncmp(key, pre, strlen(pre))) {
            i++;
            continue;
        }
        strlcpy(k, key, sizeof k);
        if (cz_setting_unset(k) < 0)
            i++;
        else
            n++;
    }
    return n;
}

bool cz_elfapp_get(int i, char id[24], char title[32], u32 *wants)
{
    for (int k = 0; k < ELF_MAX_APPS; k++)
        if (tab[k].used && tab[k].registered && i-- == 0) {
            strlcpy(id, tab[k].id, 24);
            strlcpy(title, tab[k].title, 32);
            *wants = tab[k].perms;
            return true;
        }
    return false;
}

/* What the app may do: asks the user about what they were not asked before.
 * false: the app was told to quit meanwhile. */
static bool ask_perms(const elf_app_t *e, u32 want, u32 *granted)
{
    u32 asked;
    perms_get(e->id, &asked, granted);
    u32 ask = want & ~asked;
    if (ask) {
        char m[256];                       /* all of it has to fit on the LCD: five lines */
        size_t n = (size_t)snprintf(m, sizeof m, "%s (%s) wants to use", e->title, e->id);
        const char *sep = " ";
        for (size_t i = 0; i < CZ_ARRAY_SIZE(perm_tab); i++)
            if (ask & perm_tab[i].bit && !(perm_tab[i].bit == CZ_PERM_FILES_READ && (ask & CZ_PERM_FILES))) {
                n += (size_t)snprintf(m + n, sizeof m - n, "%s%s", sep, perm_tab[i].what);
                sep = ", ";
            }
        bool yes = cz_ui_confirm_no("Allow access?", m);
        if (cz_ui_should_quit())
            return false;
        if (yes)
            *granted |= ask;
        perms_put(e->id, asked | ask, *granted);
        CZ_LOGI(ELF_TAG, "%s: permissions 0x%x %s", e->id, (unsigned)ask, yes ? "allowed" : "refused");
    }
    *granted &= want;
    return true;
}

/* -------------------------------------------------------------------- run -- */
static int load_and_run(elf_app_t *e, char *err, size_t errlen)
{
    u8 *buf;
    size_t len;
    int r = elf_read_file(e->path, &buf, &len);
    if (r < 0) {
        snprintf(err, errlen, "cannot read it (%d)", r);
        return r;
    }
    /* the file may have changed since the scan: what counts is what runs */
    cz_elf_app_info_t info;
    u32 perms = 0;
    r = elf_read_info(buf, len, &info, err, errlen);
    if (r == 0 && strcmp(info.id, e->id)) {
        snprintf(err, errlen, "the file changed; try again");
        r = -CZ_EAGAIN;
    }
    if (r == 0 && ask_perms(e, info.perms, &perms))
        r = proc_run(&info, e->path, buf, len, perms, &e->proc, err, errlen);
    cz_free(buf);
    if (r == 0)
        CZ_LOGI(ELF_TAG, "%s ended", e->id);
    return r;
}

static void elf_run(const cz_app_t *self, void *arg)
{
    elf_app_t *e = CZ_CONTAINER_OF(self, elf_app_t, app);
    e->running++;
    char err[160] = "";
    int r = load_and_run(e, err, sizeof err);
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
