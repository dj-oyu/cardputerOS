/* ELF apps: apps loaded from the SD card at run time (owner: services/elf).
 *
 * An ELF app is an AArch64 position-independent shared object (ET_DYN) in
 * /sd/apps/NAME.elf.  It runs at EL0 in an address space of its own: it cannot
 * read or change the memory of the kernel or of other apps, nor touch the
 * hardware.  What it calls (cz_*, the appkit's ak_*, the C library) is libcz
 * (lib/libcz), a library that is loaded beside it into the same space and asks
 * the kernel through system calls, which check every argument.  The loader
 * binds the app to libcz by name when it starts the app.  tools/build.py
 * builds the apps of the tree (module.json "elfapp": true, e.g.
 * sdk/examples/hello), the SDK (tools/mksdk.py, sdk/README.md) builds them
 * outside it, and tools/mkelfapp.py builds one from any sources;
 * docs/modules/elf.md.
 *
 * An app declares itself once, in one of its .c files:
 *
 *     static void hello_main(void *arg) { ... the usual app loop ... }
 *     CZ_ELF_APP("hello", .title = "Hello", .glyph = 'H',
 *                .color = CZ_RGB(40, 160, 255), .main = hello_main,
 *                .perms = CZ_PERM_NET | CZ_PERM_FILES_READ);
 *
 * and may add a 32x32 RGB565 launcher icon (0xF81F = transparent):
 *
 *     CZ_ELF_APP_ICON = { 0xF81F, ... };      (32 * 32 pixels, row by row)
 *
 * perms: what the app wants beyond its window, sound, its own settings and
 * its own folder (/sd/apps/data/ID, where relative paths lead).  The user is
 * asked when the app starts for the first time.  Without the permission the
 * calls return -CZ_EPERM.
 *
 * The launcher lists the apps of /sd/apps without loading them (it reads the
 * descriptor and the icon from the file).  Starting one loads it into fresh
 * memory and runs main() in the app's thread; every start begins with fresh
 * globals.  When main() returns, or the app crashes or is ended, everything
 * it had goes: memory, threads, files, sockets, sound.
 */
#pragma once
#include <cz/types.h>
#include <cz/kernel.h>

#define CZ_ELF_APP_MAGIC 0x31505041u          /* "APP1" */
/* Bumped whenever a change in the headers breaks apps built before it (a
 * struct layout, a function's meaning).  The loader refuses apps built for
 * another version.  2: apps run at EL0 with permissions. */
#define CZ_ELF_ABI       2

enum {
    CZ_PERM_NET        = 1 << 0,    /* TCP, UDP, TLS, HTTP, ping */
    CZ_PERM_FILES_READ = 1 << 1,    /* read the files of the card (not /sd/system or other apps') */
    CZ_PERM_FILES      = 1 << 2,    /* read, change and delete them */
    CZ_PERM_MIC        = 1 << 3,
    CZ_PERM_CAMERA     = 1 << 4,
    CZ_PERM_CLIPBOARD  = 1 << 5,
    /* The 3D graphics chip (cz/v3d.h, cz/v3d_tex.h, cz/gl.h).  It has no memory
     * protection of its own: the kernel gives it every address, and looks through
     * a shader program once, when it comes.  What the app computes there (vertices,
     * pictures) is its own memory and nobody's business. */
    CZ_PERM_GPU        = 1 << 16,
    CZ_PERM_ALL        = CZ_PERM_NET | CZ_PERM_FILES_READ | CZ_PERM_FILES | CZ_PERM_MIC | CZ_PERM_CAMERA |
                         CZ_PERM_CLIPBOARD | CZ_PERM_GPU,
};

/* The descriptor.  Strings are inline (not pointers) so that the launcher
 * can read them from the file without loading the app. */
typedef struct cz_elf_app_info {
    u32  magic;                 /* CZ_ELF_APP_MAGIC */
    u32  abi;                   /* CZ_ELF_ABI */
    char id[24];                /* "hello": unique, also `app hello` */
    char title[32];             /* launcher title; empty = id */
    char glyph;                 /* tile letter when there is no icon */
    u8   reserved;
    u16  color;                 /* tile colour (RGB565), 0 = from the id */
    u32  flags;                 /* CZ_APP_F_* (cz/ui.h) */
    i32  order;                 /* launcher sort order (0: after the built-in apps) */
    void (*main)(void *arg);    /* the app's thread runs it (arg is NULL) */
    u32  perms;                 /* CZ_PERM_* the app asks for */
    u32  rsv[3];                /* 0 */
} cz_elf_app_info_t;

#define CZ_ELF_APP(ident, ...)                                                  \
    __attribute__((visibility("default"), used))                               \
    const cz_elf_app_info_t cz_app_info = { .magic = CZ_ELF_APP_MAGIC,         \
                                            .abi = CZ_ELF_ABI, .id = ident, __VA_ARGS__ }
#define CZ_ELF_APP_ICON \
    __attribute__((visibility("default"), used)) const u16 cz_app_icon[32 * 32]

/* ---- kernel side ------------------------------------------------------------ */
#define CZ_ELF_APP_DIR "/sd/apps"

/* (Re)read /sd/apps: register new and changed apps with the launcher, drop
 * the ones whose file is gone.  Cheap when nothing changed (a directory
 * listing and a stat per app).  Returns the number of ELF apps registered. */
int  cz_elfapp_scan(void);

/* End the app that thread t belongs to, now, whatever it does; hogs_only:
 * only when it keeps the CPU.  false: t runs no ELF app (or no hog). */
bool cz_elfapp_abort(cz_thread_t *t, bool hogs_only);

/* What the user has allowed an app (setting perm.ID); -1: not asked yet. */
int  cz_elfapp_perms(const char *id);
int  cz_elfapp_set_perms(const char *id, u32 perms);
/* Forget the permissions and the settings of an app (also one that is gone); its folder stays.
 * Returns how many there were. */
int  cz_elfapp_forget(const char *id);
/* "net", "files-read", ... of one CZ_PERM_ bit; NULL: no such permission */
const char *cz_elfapp_perm_name(u32 bit);
/* The i-th app of /sd/apps: id, title, the permissions it asks for.  false: none. */
bool cz_elfapp_get(int i, char id[24], char title[32], u32 *wants);
