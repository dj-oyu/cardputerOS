/* A running ELF app: address space, threads, handles (owner: services/elf).
 * proc.c makes, runs and ends it, sys.c has its system calls, policy.c says
 * what it may touch. */
#pragma once
#include <cz/kernel.h>
#include <cz/uspace.h>
#include <cz/elfapp.h>
#include <cz/vfs.h>
#include <cz/v3d_tex.h>
#include <cz/v3d_linked.h>
#include "elf_load.h"
#include "usys.h"

#define PROC_THREADS  16
#define PROC_HANDLES  64
#define PROC_REGIONS  96
#define PROC_MEM_MAX  (64u << 20)
#define PROC_RESERVE  (32u << 20)      /* free kernel heap an app cannot take */
#define PROC_IMAGES   2                /* the app and libcz */
#define PROC_GPU_MAX  (8u << 20)       /* pictures, vertices and textures: the DMA pool has 16 MiB for everybody */
#define PROC_GPU_KEEP (3u << 20)       /* of it that an app cannot take */

typedef struct { uintptr_t va; size_t size; u8 *mem; int prot; } region_t;

enum { H_FREE = 0, H_FILE, H_DIR, H_SOCK, H_UDP, H_TLS, H_SND };
typedef struct {
    int   type;
    void *p;
    int   busy;                        /* threads using it */
    bool  closing;                     /* closed by the app; freed by the last user */
} handle_t;

typedef struct uproc uproc_t;
typedef struct uthr {
    cz_uctx_t    u;
    uproc_t     *p;
    cz_thread_t *kt;
    int          tid;                  /* slot + 1 */
    bool         token;                /* unpark came */
    cz_user_trip_t trip;               /* to another core and back */
    cz_waitq_t   wq, zzz;
    char         name[24];
} uthr_t;

struct uproc {
    cz_list_t    node;
    char         id[24], title[32], file[48];
    u32          perms;                /* allowed */
    cz_uspace_t *us;
    region_t     r[PROC_REGIONS];
    int          nr, nimg;             /* r[0..nimg) belong to imgmem[] or the permanent library */
    u8          *imgmem[PROC_IMAGES];
    size_t       mem;                  /* virtual bytes charged, including shared library pages */
    uintptr_t    next_va, heap, heap_end;
    struct { char name[24]; uintptr_t run; size_t size; } img[PROC_IMAGES];
    region_t     stack[PROC_THREADS];  /* kept for the next thread in the slot */
    uthr_t      *th[PROC_THREADS];
    u32          trips;                /* of its threads to a worker core */
    int          refs;                 /* threads that still use p */
    cz_waitq_t   gone;                 /* a thread left */
    cz_mutex_t   run;                  /* held by the one thread that is at EL0 */
    bool         dying;
    int          why;                  /* 0: main returned / exit(); else -CZ_E* */
    char         msg[128];             /* what went wrong */
    handle_t     h[PROC_HANDLES];
    bool         mic, cam;
    bool         extended_gl;          /* imports beyond the original TinyGL ABI */
    cz_mutex_t   mic_mx, cam_mx, imu_mx;   /* its threads take turns with a device */
    int          imu, hold[2];
    /* the V3D, under cz_v3d_lock() (gpu.c) */
    struct {
        u64     *code;                 /* its program, as it came: checked, but not what runs */
        u32      words, inputs, lookups;
        u8       units[CZ_V3D_USER_MAX_LOOKUPS];
        u32      tex[CZ_V3D_TEX_MAX / 32];     /* bit i: texture i + 1 is the app's */
        size_t   mem;                  /* GPU quota: DMA and cached allocations */
        cz_v3d_gl_vertex_t *verts;
        uintptr_t verts_va;
        u32      nverts;
        u8       kind[PROC_REGIONS];   /* 1 + GPU_MEM_* or zero for non-GPU mappings */
        sl_native_t *linked;           /* kernel-compiled, single current link */
        u8       vwords, fwords;        /* trusted uniform spans */
        u32      link_id;              /* never recycled in this process */
        bool     link_fault;           /* uncertain completion, quarantine DMA */
        const region_t *link_input, *link_output;
        bool     shown;                /* a picture of its memory went to the display */
    } gpu;
    uintptr_t    entry, thread_entry;  /* in libcz */
    uintptr_t    start;                /* ustart_t for the main thread */
};

/* Run the app in file[0..len) in the calling thread until it ends.  0, or
 * -CZ_E* with a message. */
int  proc_run(const cz_elf_app_info_t *info, const char *path, const u8 *file, size_t len, u32 perms,
              uproc_t **slot, char *err, size_t errlen);
int  proc_thread(uproc_t *p, u64 entry, u64 arg, size_t stack, int prio, const char *name, bool main);
void proc_kill(uproc_t *p, int why, const char *fmt, ...) CZ_PRINTF(3, 4);
bool proc_abort(uproc_t *p, bool hogs_only);
/* libcz's exports (the shared object in the kernel image, loaded for a look); NULL: not linked in */
const elf_image_t *libcz_image(void);
/* does the file load?  (elf info) */
int  proc_check(const u8 *file, size_t len, elf_image_t *im, char *err, size_t errlen);

/* memory */
uintptr_t proc_map(uproc_t *p, uintptr_t va, size_t size, int prot, u8 **mem);
/* n bytes at user address va, for reading or (w) writing: a kernel pointer and how many of them lie
 * there in one piece (at most n), or NULL.  Valid until the app ends. */
u8  *uptr(uproc_t *p, u64 va, size_t n, bool w, size_t *avail);
int  copy_in(uproc_t *p, void *dst, u64 va, size_t n);
int  copy_out(uproc_t *p, u64 va, const void *src, size_t n);
/* a NUL-terminated string; -CZ_EINVAL when it is longer than max - 1 */
int  copy_str(uproc_t *p, char *dst, u64 va, size_t max);

/* handles */
int       h_new(uproc_t *p, int type, void *obj);        /* > 0, or -CZ_ENOSPC (obj is closed) */
handle_t *h_get(uproc_t *p, u64 h, int type);            /* busy until h_put */
void      h_put(handle_t *h);
int       h_close(uproc_t *p, u64 h);

/* system calls */
void sys_call(uthr_t *t);
void sys_close_devices(uproc_t *p);                      /* mic, camera, IMU, power holds */

/* gpu.c */
i64  sys_gpu(uproc_t *p, int nr, const u64 *a);
void gpu_close(uproc_t *p);                              /* before its memory goes */
void gpu_picture_end(uproc_t *p);                        /* before the app draws as usual */

/* policy.c (portable part: tests/host/elf) */
/* The path an app means, made absolute, and whether it may go there. */
int  policy_path(const char *id, u32 perms, const char *path, bool write, char out[CZ_PATH_MAX]);
bool policy_own(const char *id, const char *path);       /* in its own folder */
int  policy_setting(const char *id, const char *key, bool write, char *out, size_t n);
bool policy_id_ok(const char *id);
