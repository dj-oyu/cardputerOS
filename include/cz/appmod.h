/* User apps: programs that are not part of the kernel image.  They live on
 * the SD card as /sd/apps/<id>.app, are listed next to the built-in apps and
 * are loaded into RAM when they are first started.  See docs/modules/appmod.md.
 *
 * An app is built from the same sources as a built-in one (CZ_APP(),
 * CZ_SHELL_CMD()) with tools/buildapp.py.  It calls the kernel through the
 * public headers; the symbols it needs are looked up by name while it loads. */
#pragma once
#include <cz/types.h>
#include <cz/ui.h>
#include <cz/tty.h>

#define CZ_APPS_DIR "/sd/apps"

/* The binary interface between the kernel and user apps.  Functions are bound
 * by name, so adding one needs nothing.  Add 1 when a change breaks apps that
 * are already built: a signature, a constant, or the size or layout of a
 * struct they allocate or read (services/appmod/abi.c checks the usual ones).
 * Apps built for another number are refused. */
#define CZ_APP_ABI 2

/* Bring the list up to date with the card.  Returns 1 if anything changed, 0
 * if not, or a negative error (-CZ_ENODEV: no card; the list is kept). */
int cz_appmod_rescan(void);

/* Changes whenever the list does. */
u32 cz_appmod_generation(void);

/* The installed apps.  Entries stay valid (and at the same address) for ever,
 * also after the app was removed or replaced. */
int cz_appmod_count(void);
const cz_app_t *cz_appmod_get(int index);
/* Their shell commands: index 0.., NULL past the end. */
const cz_shell_cmd_t *cz_appmod_cmd(int index);

/* Load app if necessary and run its main() on the calling thread.  0, or a
 * negative error with the reason in err (main was not called). */
int cz_appmod_run(const cz_app_t *app, void *arg, char *err, size_t errlen);

/* Check the package at path completely and copy it into CZ_APPS_DIR,
 * replacing an older version.  The app's id is stored in id (24 bytes). */
int cz_appmod_install(const char *path, char *id, char *err, size_t errlen);
int cz_appmod_remove(const char *id);

typedef struct {
    char      id[24], version[16], path[64];
    u32       file_size, mem_size;
    bool      loaded;             /* the version on the card is in RAM */
    uintptr_t base;               /* where, if loaded                  */
} cz_appmod_info_t;
int cz_appmod_info(const char *id, cz_appmod_info_t *out);     /* 0 or -CZ_ENOENT */

/* Which user app does addr belong to?  NULL: none.  *off: offset in its image,
 * the address in build/<dir>/apps/<id>.elf.  Usable from a crash dump. */
const char *cz_appmod_at(uintptr_t addr, u32 *off);
