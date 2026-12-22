/* ELF apps, kernel side (owner: services/elf): the apps found in /sd/apps
 * (elf_apps.c) and the `elf` shell command (elf_cmd.c). */
#pragma once
#include "elf_load.h"
#include <cz/elfapp.h>
#include <cz/ui.h>

#define ELF_TAG       "elf"
#define ELF_MAX_APPS  32
#define ELF_MAX_FILE  (8u << 20)       /* bigger files are refused */

typedef struct {
    cz_app_t  app;                     /* what the launcher sees (run = elf_run) */
    bool      used, registered, seen, gone;
    char      path[96];
    char      id[24], title[32];
    u16      *icon;                    /* the file's cz_app_icon, copied (or NULL) */
    u64       size;
    i64       mtime;
    int       running;                 /* instances whose main() has not returned */
    cz_thread_t *thread;               /* the one that runs main() (while running) */
    uintptr_t base;                    /* where the running copy is loaded (0: not) */
    size_t    memsize;
    char      err[96];                 /* why it is not registered / failed last */
} elf_app_t;

extern const elf_env_t elf_kernel_env;  /* binds to the kernel's exports */

/* the table, for `elf` (thread context; do not keep the pointer across yields) */
elf_app_t *elf_app_slot(int i);
/* read a whole file (at most ELF_MAX_FILE bytes) */
int  elf_read_file(const char *path, u8 **buf, size_t *len);
/* descriptor (+ icon) of an app file, checked */
int  elf_read_info(const u8 *buf, size_t len, cz_elf_app_info_t *info, char *err, size_t errlen);
