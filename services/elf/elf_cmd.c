/* `elf`: the ELF apps of /sd/apps, checking a file, the kernel's exports. */
#include "elf_priv.h"
#include <cz/kernel.h>
#include <cz/mem.h>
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
            if (e->base)
                cz_tty_printf(t, ", running at 0x%lx (%u bytes)", (unsigned long)e->base, (unsigned)e->memsize);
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
    if (ri == 0)
        cz_tty_printf(t, "app:     id %s, title \"%s\", glyph '%c', colour 0x%04x, flags 0x%x, order %d, ABI %u\n", ai.id,
                      ai.title, ai.glyph ? ai.glyph : ' ', ai.color, (unsigned)ai.flags, (int)ai.order,
                      (unsigned)ai.abi);
    else
        cz_tty_printf(t, "app:     %s\n", err);
    elf_image_t im;
    r = elf_load(&im, buf, len, &elf_kernel_env, err, sizeof err);
    cz_free(buf);
    if (r < 0) {
        cz_tty_printf(t, "load:    FAILED: %s\n", err);
        return 1;
    }
    cz_tty_printf(t, "load:    OK, %u bytes of memory, %u dynamic symbols, %u relocations, %u kernel symbols bound\n",
                  (unsigned)im.size, (unsigned)im.nsyms, (unsigned)im.nrela, (unsigned)im.nimports);
    elf_unload(&im, &elf_kernel_env);              /* nothing of it ran */
    return ri == 0 ? 0 : 1;
}

static int exports(cz_tty_t *t, const char *pat)
{
    int n = cz_export_count(), shown = 0;
    if (!pat) {
        cz_tty_printf(t, "%d kernel symbols are exported to ELF apps (elf exports TEXT lists those containing TEXT)\n", n);
        return 0;
    }
    for (int i = 0; i < n; i++) {
        const cz_export_t *x = cz_export_get(i);
        if (strstr(x->name, pat)) {
            cz_tty_printf(t, "%-40s 0x%lx\n", x->name, (unsigned long)(uintptr_t)x->addr);
            shown++;
            if (cz_shell_interrupted(t))
                return 130;
        }
    }
    cz_tty_printf(t, "%d of %d\n", shown, n);
    return 0;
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

/* End an app that does not quit: ask, then stop its threads in its own code. */
static int kill_app(cz_tty_t *t, const char *id)
{
    int r = cz_app_quit(id);
    if (r == 0)
        return 0;
    if (r != -CZ_ETIMEDOUT)
        return cz_shell_error(t, "elf", id, r);
    for (int i = 0; i < ELF_MAX_APPS; i++) {
        elf_app_t *e = elf_app_slot(i);
        if (!e->used || !e->running || strcmp(e->id, id) || !cz_thread_abort(e->thread, false))
            continue;
        for (int ms = 0; ms < 2000 && e->running; ms += 50)
            cz_sleep_ms(50);
        if (!e->running)
            return 0;
    }
    cz_tty_printf(t, "elf: %s waits inside the kernel and cannot be ended\n", id);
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
    cz_tty_printf(t, "usage: elf [list] | elf scan | elf info FILE | elf run ID|FILE | elf kill ID | elf exports [TEXT]\n");
    return 2;
}
CZ_SHELL_CMD(elf, "elf [list|scan|info FILE|run ID|kill ID|exports [TEXT]] - apps loaded from /sd/apps", cmd_elf);
