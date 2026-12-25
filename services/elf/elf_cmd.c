/* `elf`: the ELF apps of /sd/apps, checking a file, what libcz
 * offers, permissions. */
#include "elf_priv.h"
#include <cz/fs_settings.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/vfs.h>
#include <string.h>
#include <stdio.h>

static void list(cz_tty_t *t)
{
    int n = 0;
    for (int i = 0; i < ELF_MAX_APPS; i++) {
        elf_app_t *e = elf_app_slot(i);
        if (!e->used)
            continue;
        n++;
        if (e->registered || e->running) {
            cz_tty_printf(t, "%-12s %-20s %s, %llu bytes%s", e->id, e->title, e->path, (unsigned long long)e->size,
                          e->icon ? ", icon" : "");
            if (e->proc)
                cz_tty_printf(t, ", running (%u KiB, %d thread%s)", (unsigned)(e->proc->mem >> 10), e->proc->refs - 1,
                              e->proc->refs == 2 ? "" : "s");
            if (e->gone)
                cz_tty_printf(t, ", file removed");
            cz_tty_printf(t, "\n");
            if (e->err[0])
                cz_tty_printf(t, "             last start failed: %s\n", e->err);
        } else {
            cz_tty_printf(t, "%-12s %-20s %s: %s\n", "-", "(not an app)", e->path, e->err);
        }
    }
    if (!n)
        cz_tty_printf(t, "no ELF apps in %s\n", CZ_ELF_APP_DIR);
}

static void perm_names(cz_tty_t *t, u32 p)
{
    for (u32 b = 1; b <= CZ_PERM_ALL; b <<= 1)
        if (p & b && cz_elfapp_perm_name(b))
            cz_tty_printf(t, " %s", cz_elfapp_perm_name(b));
    cz_tty_printf(t, p ? "\n" : " nothing\n");
}

static int info(cz_tty_t *t, const char *arg)
{
    char path[CZ_PATH_MAX];
    int r = cz_shell_path(t, arg, path, sizeof path);
    if (r < 0)
        return cz_shell_error(t, "elf", arg, r);
    u8 *buf;
    size_t len;
    r = elf_read_file(path, &buf, &len);
    if (r < 0)
        return cz_shell_error(t, "elf", path, r);
    cz_tty_printf(t, "%s: %u bytes\n", path, (unsigned)len);
    char err[160];
    cz_elf_app_info_t ai;
    int ri = elf_read_info(buf, len, &ai, err, sizeof err);
    if (ri == 0) {
        cz_tty_printf(t, "app:     id %s, title \"%s\", glyph '%c', colour 0x%04x, flags 0x%x, order %d, ABI %u\n", ai.id,
                      ai.title, ai.glyph ? ai.glyph : ' ', ai.color, (unsigned)ai.flags, (int)ai.order,
                      (unsigned)ai.abi);
        cz_tty_printf(t, "wants:  ");
        perm_names(t, ai.perms);
    } else
        cz_tty_printf(t, "app:     %s\n", err);
    elf_image_t im;
    r = proc_check(buf, len, &im, err, sizeof err);
    cz_free(buf);
    if (r < 0) {
        cz_tty_printf(t, "load:    FAILED: %s\n", err);
        return 1;
    }
    cz_tty_printf(t, "load:    OK, %u bytes of memory, %u dynamic symbols, %u relocations, %u symbols of libcz bound\n",
                  (unsigned)im.size, (unsigned)im.nsyms, (unsigned)im.nrela, (unsigned)im.nimports);
    return ri == 0 ? 0 : 1;
}

static int exports(cz_tty_t *t, const char *pat)
{
    const elf_image_t *lib = libcz_image();
    int n = 0, shown = 0;
    for (u32 i = 1; lib && i < lib->nsyms; i++) {
        const elf64_sym_t *s = &lib->syms[i];
        if (s->st_shndx == 0 || s->st_name >= lib->strsz)
            continue;
        n++;
        if (pat && strstr(lib->strtab + s->st_name, pat)) {
            cz_tty_printf(t, "%s\n", lib->strtab + s->st_name);
            shown++;
            if (cz_shell_interrupted(t))
                return 130;
        }
    }
    if (pat)
        cz_tty_printf(t, "%d of %d\n", shown, n);
    else
        cz_tty_printf(t, "libcz offers %d symbols to ELF apps (elf exports TEXT lists those containing TEXT)\n", n);
    return 0;
}

static elf_app_t *by_id(const char *id)
{
    for (int i = 0; i < ELF_MAX_APPS; i++) {
        elf_app_t *e = elf_app_slot(i);
        if (e->used && (e->registered || e->running) && !strcmp(e->id, id))
            return e;
    }
    return NULL;
}

static int perms(cz_tty_t *t, const char *id)
{
    int shown = 0;
    for (int i = 0; i < ELF_MAX_APPS; i++) {
        elf_app_t *e = elf_app_slot(i);
        if (!e->used || !e->registered || (id && strcmp(id, e->id)))
            continue;
        shown++;
        int p = cz_elfapp_perms(e->id);
        cz_tty_printf(t, "%s\n  wants:  ", e->id);
        perm_names(t, e->perms);
        cz_tty_printf(t, "  may:    ");
        if (p < 0 && e->perms)
            cz_tty_printf(t, "(not asked yet)\n");
        else
            perm_names(t, p < 0 ? 0 : (u32)p & e->perms);
    }
    if (!shown)
        cz_tty_printf(t, id ? "elf: no app %s\n" : "no ELF apps\n", id);
    return shown ? 0 : 1;
}

/* elf allow ID [all | none | ask | NAME...]: what it may do from its next start on */
static int allow(cz_tty_t *t, int argc, char **argv)
{
    const char *id = argv[0];
    if (!by_id(id)) {
        cz_tty_printf(t, "elf: no app %s\n", id);
        return 1;
    }
    u32 p = 0;
    for (int i = 1; i < argc; i++) {
        u32 bit = 0;
        for (u32 b = 1; b <= CZ_PERM_ALL; b <<= 1)
            if (cz_elfapp_perm_name(b) && !strcmp(argv[i], cz_elfapp_perm_name(b)))
                bit = b;
        if (!strcmp(argv[i], "ask") && argc == 2) {
            char k[CZ_SETTING_KEY_MAX];
            snprintf(k, sizeof k, "perm.%s", id);
            cz_setting_unset(k);
            return 0;
        }
        if (!strcmp(argv[i], "all"))
            bit = CZ_PERM_ALL;
        else if (!bit && strcmp(argv[i], "none")) {
            cz_tty_printf(t, "elf: no permission \"%s\" (net files-read files mic camera clipboard gpu, all, none, ask)\n",
                          argv[i]);
            return 2;
        }
        p |= bit;
    }
    int r = cz_elfapp_set_perms(id, p);
    return r < 0 ? cz_shell_error(t, "elf", id, r) : 0;
}

/* The app from PATH (a registered one), or NULL. */
static elf_app_t *by_path(const char *path)
{
    for (int i = 0; i < ELF_MAX_APPS; i++) {
        elf_app_t *e = elf_app_slot(i);
        if (e->used && e->registered && !strcasecmp(e->path, path))
            return e;
    }
    return NULL;
}

/* Start an app.  A copy that is running already is quit first, so that what
 * the file holds now starts (`make run` after a rebuild), not the old one. */
static int run(cz_tty_t *t, const char *arg)
{
    char path[CZ_PATH_MAX] = "", id[24];
    if (strchr(arg, '/') || strstr(arg, ".elf")) {     /* a file: the app that came from it */
        int r = cz_shell_path(t, arg, path, sizeof path);
        if (r < 0)
            return cz_shell_error(t, "elf", arg, r);
        cz_elfapp_scan();
        elf_app_t *e = by_path(path);
        if (!e) {
            cz_tty_printf(t, "elf: %s is not an app in %s (see `elf`)\n", path, CZ_ELF_APP_DIR);
            return 1;
        }
        strlcpy(id, e->id, sizeof id);
    } else {
        strlcpy(id, arg, sizeof id);
    }
    for (int i = 0; i < ELF_MAX_APPS; i++) {
        elf_app_t *e = elf_app_slot(i);
        if (e->used && e->running && !strcmp(e->id, id)) {
            int r = cz_app_quit(id);
            if (r == -CZ_ETIMEDOUT) {
                cz_tty_printf(t, "elf: %s is running and did not quit\n", id);
                return 1;
            }
            if (path[0]) {                              /* the new file's descriptor: its id may differ */
                cz_elfapp_scan();
                if (!(e = by_path(path))) {
                    cz_tty_printf(t, "elf: %s is no longer an app (see `elf`)\n", path);
                    return 1;
                }
                strlcpy(id, e->id, sizeof id);
            }
            break;
        }
    }
    int r = cz_app_launch(id, NULL);
    if (r < 0)
        return cz_shell_error(t, "elf", id, r);
    return 0;
}

/* End an app: ask, then by force. */
static int kill_app(cz_tty_t *t, const char *id)
{
    int r = cz_app_quit(id);                    /* ends an ELF app by force after 3 s */
    if (r != -CZ_ETIMEDOUT)
        return r ? cz_shell_error(t, "elf", id, r) : 0;
    elf_app_t *e = by_id(id);
    if (e && e->proc)
        proc_abort(e->proc, false);
    for (int ms = 0; e && ms < 3000 && e->running; ms += 50)
        cz_sleep_ms(50);
    if (!e || !e->running)
        return 0;
    cz_tty_printf(t, "elf: %s is still in a system call\n", id);
    return 1;
}

static int cmd_elf(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "list";
    if (!strcmp(sub, "list") || !strcmp(sub, "ls")) {
        list(t);
        return 0;
    }
    if (!strcmp(sub, "scan")) {
        int n = cz_elfapp_scan();
        cz_tty_printf(t, "%d app%s in %s\n", n, n == 1 ? "" : "s", CZ_ELF_APP_DIR);
        list(t);
        return 0;
    }
    if (!strcmp(sub, "info") && argc > 2)
        return info(t, argv[2]);
    if (!strcmp(sub, "exports"))
        return exports(t, argc > 2 ? argv[2] : NULL);
    if (!strcmp(sub, "run") && argc > 2)
        return run(t, argv[2]);
    if (!strcmp(sub, "kill") && argc > 2)
        return kill_app(t, argv[2]);
    if (!strcmp(sub, "perms"))
        return perms(t, argc > 2 ? argv[2] : NULL);
    if (!strcmp(sub, "allow") && argc > 3)
        return allow(t, argc - 2, argv + 2);
    if (!strcmp(sub, "reset") && argc > 2) {
        int r = cz_elfapp_forget(argv[2]);
        cz_tty_printf(t, r < 0 ? "elf: bad id %s\n" : "%s: permissions and settings forgotten\n", argv[2]);
        return r < 0;
    }
    cz_tty_printf(t, "usage: elf [list] | elf scan | elf info FILE | elf run ID|FILE | elf kill ID | elf exports [TEXT]\n"
                     "       elf perms [ID] | elf allow ID all|none|ask|PERMISSION... | elf reset ID\n");
    return 2;
}
CZ_SHELL_CMD(elf, "elf [list|scan|info FILE|run ID|kill ID|perms|allow ID ...|reset ID|exports [TEXT]] - apps loaded from /sd/apps", cmd_elf);
