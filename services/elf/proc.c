/* A running ELF app: its address space and threads, and its end.
 *
 * Isolation.  The app's code runs at EL0 with a translation table of its own
 * (kernel/arch/uspace.c).  Each thread of the app is a kernel thread that
 * loops in run_loop(): go to EL0, come back with a system call, a fault or an
 * interrupt, deal with it, go on.  Everything the app has hangs on uproc_t, so
 * when it ends, however it ends, all of it is given back.
 *
 * Threads.  The kernel's threads are cooperative and the API promises that to
 * apps too.  At EL0 a thread can be stopped anywhere (so that an app cannot
 * keep the CPU), therefore the threads of one app take turns: only the holder
 * of p->run is at EL0.  It gives it away in system calls that may block, never
 * when it is merely stopped.
 *
 * Cores.  A thread that computes for a while without a system call goes on on
 * a worker core (cz_user_go), and its kernel thread waits, with p->run.  So an
 * app is on one core at a time, but now while core 0 serves its other threads.
 *
 * Memory.  A region of the app is one block of kernel memory.  Regions are
 * given back only when the last thread is gone, so a kernel pointer from
 * uptr() stays good over a wait. */
#include "proc.h"
#include <cz/crypto.h>
#include <cz/mem.h>
#include <cz/net.h>
#include <cz/tls.h>
#include <cz/audio_stream.h>
#include <cz/ui.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#define TAG        "elf"
#define KSTACK     (48 * 1024)         /* of a helper thread: TLS handshakes run on it */
#define USTACK     (256 * 1024)        /* of main() */
#define USTACK_MAX (4u << 20)
#define HEAP_ZONE  (CZ_USER_BASE + 0x20000000UL)
#define PG_UP(x)   CZ_ALIGN_UP((size_t)(x), (size_t)CZ_PAGE)

extern const u8 cz_libcz_start[] CZ_WEAK, cz_libcz_end[] CZ_WEAK;   /* tools/build.py embeds it */
static size_t libcz_size(void) { return (uintptr_t)cz_libcz_end - (uintptr_t)cz_libcz_start; }   /* 0: not there */

static cz_list_t procs = CZ_LIST_INIT(procs);
static cz_group_t cores = { .quota = 2 };       /* for all apps together: the third is for the browser and cz_parallel_for() */
#define HOG_MS 100                     /* away without a wait: like a hog of core 0 (sched.c) */

/* ------------------------------------------------------------------ memory -- */
uintptr_t proc_map(uproc_t *p, uintptr_t va, size_t size, int prot, u8 **mem)
{
    size = PG_UP(size);
    cz_heap_stats_t hs;
    cz_heap_stats(&hs);
    if (!size || size > PROC_MEM_MAX || p->mem + size > PROC_MEM_MAX || p->nr == PROC_REGIONS ||
        hs.free < size + PROC_RESERVE)
        return 0;
    if (!va) {
        va = p->next_va;
        if (va + size > HEAP_ZONE)
            return 0;
        p->next_va = va + size + (16 + cz_random_u32() % 16) * CZ_PAGE;      /* a gap that faults */
    }
    u8 *m = mem && *mem ? *mem : cz_memalign(CZ_PAGE, size);
    if (!m)
        return 0;
    if (!mem || !*mem)
        memset(m, 0, size);
    if (cz_uspace_map(p->us, va, m, size, prot) < 0) {
        if (!mem || !*mem)
            cz_free(m);
        return 0;
    }
    p->r[p->nr++] = (region_t){ va, size, m, prot };
    p->mem += size;
    if (mem)
        *mem = m;
    return va;
}

u8 *uptr(uproc_t *p, u64 va, size_t n, bool w, size_t *avail)
{
    for (int i = p->nr - 1; i >= 0; i--) {
        const region_t *r = &p->r[i];
        if (va < r->va || va - r->va >= r->size)
            continue;
        if (w && !(r->prot & CZ_PROT_W))
            return NULL;
        size_t left = r->size - (size_t)(va - r->va);
        *avail = CZ_MIN(n, left);
        return r->mem + (va - r->va);
    }
    return NULL;
}

int copy_in(uproc_t *p, void *dst, u64 va, size_t n)
{
    for (size_t k; n; n -= k, va += k, dst = (u8 *)dst + k) {
        const u8 *s = uptr(p, va, n, false, &k);
        if (!s)
            return -CZ_EINVAL;
        memcpy(dst, s, k);
    }
    return 0;
}

int copy_out(uproc_t *p, u64 va, const void *src, size_t n)
{
    for (size_t k; n; n -= k, va += k, src = (const u8 *)src + k) {
        u8 *d = uptr(p, va, n, true, &k);
        if (!d)
            return -CZ_EINVAL;
        memcpy(d, src, k);
    }
    return 0;
}

int copy_str(uproc_t *p, char *dst, u64 va, size_t max)
{
    for (size_t i = 0; i < max;) {
        size_t k;
        const char *s = (const char *)uptr(p, va + i, max - i, false, &k);
        if (!s)
            return -CZ_EINVAL;
        for (size_t j = 0; j < k; j++, i++)
            if (!(dst[i] = s[j]))
                return (int)i;
    }
    return -CZ_EINVAL;
}

/* ----------------------------------------------------------------- handles -- */
static void h_destroy(int type, void *o)
{
    switch (type) {
    case H_FILE: cz_close(o); break;
    case H_DIR: cz_closedir(o); break;
    case H_SOCK: cz_sock_close(o); break;
    case H_UDP: cz_udp_close(o); break;
    case H_TLS: cz_tls_close(o); break;
    case H_SND: cz_audio_stream_close(o); break;
    }
}

int h_new(uproc_t *p, int type, void *obj)
{
    for (int i = 0; i < PROC_HANDLES && !p->dying; i++)
        if (p->h[i].type == H_FREE) {
            p->h[i] = (handle_t){ .type = type, .p = obj };
            return i + 1;
        }
    h_destroy(type, obj);
    return -CZ_ENOSPC;
}

handle_t *h_get(uproc_t *p, u64 h, int type)
{
    handle_t *e = h >= 1 && h <= PROC_HANDLES ? &p->h[h - 1] : NULL;
    if (!e || e->type != type || e->closing)
        return NULL;
    e->busy++;
    return e;
}

static void h_free(handle_t *e)
{
    int type = e->type;
    void *o = e->p;
    e->closing = true;                 /* the close may block: nobody else takes the slot */
    if (o)
        h_destroy(type, o);
    memset(e, 0, sizeof(*e));
}

void h_put(handle_t *e)
{
    if (--e->busy == 0 && e->closing)
        h_free(e);
}

static int h_shut(handle_t *e)
{
    if (e->type == H_FREE || e->closing)
        return -CZ_EINVAL;
    e->closing = true;
    if (e->busy) {
        /* sockets wake whoever waits in them, and take care of them */
        if (e->type == H_SOCK || e->type == H_UDP) {
            h_destroy(e->type, e->p);
            e->p = NULL;
        }
        return 0;
    }
    h_free(e);
    return 0;
}

int h_close(uproc_t *p, u64 h) { return h >= 1 && h <= PROC_HANDLES ? h_shut(&p->h[h - 1]) : -CZ_EINVAL; }

/* ------------------------------------------------------------------ ending -- */
void proc_kill(uproc_t *p, int why, const char *fmt, ...)
{
    if (!p->dying) {
        p->dying = true;
        p->why = why;
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(p->msg, sizeof(p->msg), fmt, ap);
        va_end(ap);
    }
    cz_thread_t *me = cz_thread_self();
    for (int i = 0; i < PROC_THREADS; i++)
        if (p->th[i] && p->th[i]->kt && p->th[i]->kt != me) {
            cz_thread_abort(p->th[i]->kt, false);
            cz_user_cancel(&p->th[i]->trip);
        }
    for (int i = 0; i < PROC_HANDLES; i++)       /* waits in sockets end now */
        if (p->h[i].type == H_SOCK || p->h[i].type == H_UDP)
            h_shut(&p->h[i]);
}

bool proc_abort(uproc_t *p, bool hogs_only)
{
    if (hogs_only) {
        bool hog = false;
        for (int i = 0; i < PROC_THREADS && !hog; i++)
            hog = p->th[i] && p->th[i]->kt && (cz_user_hog(&p->th[i]->trip, HOG_MS) || cz_thread_abort(p->th[i]->kt, true));
        if (!hog)
            return false;
    }
    proc_kill(p, -CZ_ECANCELED, "did not respond, ended");
    return true;
}

bool cz_elfapp_abort(cz_thread_t *t, bool hogs_only)
{
    cz_list_t *pos;
    cz_list_for_each(pos, &procs) {
        uproc_t *p = CZ_CONTAINER_OF(pos, uproc_t, node);
        for (int i = 0; i < PROC_THREADS; i++)
            if (p->th[i] && p->th[i]->kt == t)
                return proc_abort(p, hogs_only);
    }
    return false;
}

/* The last thread is gone. */
static void proc_free(uproc_t *p)
{
    if (p->trips)
        CZ_LOGI(TAG, "%s was on a worker core %u times", p->id, (unsigned)p->trips);
    cz_list_del(&p->node);
    for (int i = 0; i < PROC_HANDLES; i++)
        if (p->h[i].type != H_FREE)
            h_free(&p->h[i]);
    sys_close_devices(p);
    cz_uspace_destroy(p->us);
    /* After an ambiguous linked draw timeout the GPU could still access
     * these two allocations. The process mappings have already gone. */
    for (int i = p->nimg; i < p->nr; i++) {
        if (p->gpu.link_fault && (&p->r[i] == p->gpu.link_input || &p->r[i] == p->gpu.link_output))
            continue;
        cz_free(p->r[i].mem);
    }
    for (int i = 0; i < PROC_IMAGES; i++)
        cz_free(p->imgmem[i]);
    cz_free(p);
}

static void proc_put(uproc_t *p)
{
    cz_waitq_wake_all(&p->gone);
    if (--p->refs == 0)
        proc_free(p);
}

/* ------------------------------------------------------------- the EL0 loop -- */
static void where(uproc_t *p, u64 a, char *buf, size_t n)
{
    for (int i = 0; i < PROC_IMAGES; i++)
        if (p->img[i].size && a >= p->img[i].run && a - p->img[i].run < p->img[i].size) {
            snprintf(buf, n, "%s+0x%llx", p->img[i].name, (unsigned long long)(a - p->img[i].run));
            return;
        }
    snprintf(buf, n, "0x%llx", (unsigned long long)a);
}

static void fault(uthr_t *t, int kind)
{
    uproc_t *p = t->p;
    const cz_uctx_t *u = &t->u;
    u32 ec = (u32)(u->esr >> 26) & 0x3f;
    char pc[48], what[64];
    where(p, u->pc, pc, sizeof(pc));
    if (kind == CZ_UEXIT_SERROR)
        snprintf(what, sizeof(what), "system error");
    else if (ec == 0x24)
        snprintf(what, sizeof(what), "bad %s at 0x%llx", u->esr & (1u << 6) ? "write" : "read",
                 (unsigned long long)u->far);
    else if (ec == 0x20)
        snprintf(what, sizeof(what), "jump to 0x%llx", (unsigned long long)u->far);
    else if (ec == 0x3c)
        snprintf(what, sizeof(what), "breakpoint (__builtin_trap)");
    else if (ec == 0x26 || ec == 0x22)
        snprintf(what, sizeof(what), "misaligned %s", ec == 0x22 ? "PC" : "stack");
    else
        snprintf(what, sizeof(what), "illegal instruction (EC %02x)", (unsigned)ec);
    CZ_LOGE(TAG, "%s: %s in thread %s at %s", p->id, what, t->name, pc);
    CZ_LOGE(TAG, "pc  %016llx = %s  sp %016llx  esr %08x", (unsigned long long)u->pc, pc,
            (unsigned long long)u->sp, (unsigned)u->esr);
    for (int i = 0; i < 28; i += 4)
        CZ_LOGE(TAG, "x%-2d %016llx %016llx %016llx %016llx", i, (unsigned long long)u->x[i],
                (unsigned long long)u->x[i + 1], (unsigned long long)u->x[i + 2], (unsigned long long)u->x[i + 3]);
    u64 fr[2] = { u->x[29], u->x[30] };
    for (int i = 0; i < 12 && fr[1]; i++) {
        where(p, fr[1], pc, sizeof(pc));
        CZ_LOGE(TAG, "called from %s", pc);
        if ((fr[0] & 7) || copy_in(p, fr, fr[0], sizeof(fr)) < 0)
            break;
    }
    proc_kill(p, -CZ_EIO, "crashed: %s", what);
}

static void run_loop(uthr_t *t)
{
    uproc_t *p = t->p;
    cz_thread_set_user(t);
    cz_mutex_lock(&p->run);
    while (!p->dying && cz_thread_user_resched() && !p->dying) {
        int kind = cz_user_go(&t->trip, &t->u, &cores);
        if (kind == CZ_UEXIT_IRQ || kind == CZ_UEXIT_FIQ)
            continue;
        if (kind == CZ_UEXIT_SYNC && (t->u.esr >> 26) == 0x15)
            sys_call(t);
        else
            fault(t, kind);
    }
    cz_mutex_unlock(&p->run);
    cz_user_end(&t->trip);
    p->trips += t->trip.trips;
    cz_thread_set_user(NULL);
}

static void thread_main(void *arg)
{
    uthr_t *t = arg;
    uproc_t *p = t->p;
    run_loop(t);
    p->th[t->tid - 1] = NULL;
    cz_free(t);
    proc_put(p);
}

int proc_thread(uproc_t *p, u64 entry, u64 arg, size_t stack, int prio, const char *name, bool main)
{
    int slot = 0;
    while (slot < PROC_THREADS && p->th[slot])
        slot++;
    if (slot == PROC_THREADS || p->dying)
        return -CZ_ENOSPC;
    stack = PG_UP(CZ_CLAMP(stack, (size_t)16384, (size_t)USTACK_MAX));
    region_t *s = &p->stack[slot];
    if (s->size < stack) {
        u8 *mem = NULL;
        uintptr_t va = proc_map(p, 0, stack, CZ_PROT_R | CZ_PROT_W, &mem);
        if (!va)
            return -CZ_ENOMEM;
        *s = (region_t){ va, stack, mem, 0 };
    }
    uthr_t *t = cz_calloc(1, sizeof(*t));
    if (!t)
        return -CZ_ENOMEM;
    t->p = p;
    t->tid = slot + 1;
    cz_waitq_init(&t->wq);
    cz_waitq_init(&t->zzz);
    strlcpy(t->name, name, sizeof(t->name));
    cz_user_init(&t->u, p->us, entry, s->va + s->size, arg);
    p->th[slot] = t;
    p->refs++;
    if (main) {
        t->kt = cz_thread_self();
        return t->tid;
    }
    char kn[24];
    snprintf(kn, sizeof(kn), "%.10s:%.12s", p->id, name);
    t->kt = cz_thread_create(kn, thread_main, t, KSTACK, CZ_CLAMP(prio, CZ_PRIO_LOW, CZ_PRIO_NORMAL));
    if (!t->kt) {
        p->th[slot] = NULL;
        p->refs--;
        cz_free(t);
        return -CZ_ENOMEM;
    }
    return t->tid;
}

/* ----------------------------------------------------------------- loading -- */
static void *k_alloc(size_t align, size_t size) { return cz_memalign(align, size); }
static void k_free(void *p) { cz_free(p); }
static const void *none(const char *name, void *ctx) { return NULL; }

const elf_image_t *libcz_image(void)
{
    static elf_image_t im;
    static const elf_env_t env = { none, NULL, k_alloc, k_free, NULL };
    char err[96];
    if (im.mem || !libcz_size())
        return im.mem ? &im : NULL;
    if (elf_load(&im, cz_libcz_start, libcz_size(), &env, err, sizeof(err)) < 0) {
        CZ_LOGE(TAG, "libcz: %s", err);
        return NULL;
    }
    return &im;
}

static const void *look(const char *name, void *ctx) { return elf_sym(ctx, name); }

int proc_check(const u8 *file, size_t len, elf_image_t *im, char *err, size_t errlen)
{
    const elf_image_t *lib = libcz_image();
    if (!lib) {
        snprintf(err, errlen, "this kernel has no libcz");
        return -CZ_ENODEV;
    }
    elf_env_t env = { look, (void *)lib, k_alloc, k_free, NULL };
    int r = elf_load(im, file, len, &env, err, errlen);
    if (r == 0)
        cz_free(im->mem);
    return r;
}

typedef struct { uproc_t *p; const elf_image_t *lib; } load_ctx_t;

/* Old binaries expect cz_gl_create to allocate the full V3D object-space
 * stream, including the hardware transform and timing counters. Keep this
 * historical list fixed. New GL entry points opt into the shared frontend.
 * This is a routing hint only. Permission checks still apply on every syscall. */
static bool extended_gl_import(const char *name)
{
    if (!strncmp(name, "cz_gl_", 6))
        return !strcmp(name, "cz_gl_create_layer") || !strcmp(name, "cz_gl_present_layer") ||
               !strcmp(name, "cz_gl_create_cached") || !strcmp(name, "cz_gl_submit") || !strcmp(name, "cz_gl_fence_wait") ||
               !strcmp(name, "cz_gl_begin_frame_wait") || !strcmp(name, "cz_gl_context_lost") ||
               !strcmp(name, "cz_gl_buffers_only") || !strcmp(name, "cz_gl_set_limits");
    if (strncmp(name, "gl", 2) || name[2] < 'A' || name[2] > 'Z') return false;
    static const char *const legacy[] = {
        "glBegin", "glClear", "glClearColor", "glColor3f", "glColor3ub", "glDisable",
        "glEnable", "glEnd", "glFrustum", "glLightfv", "glLoadIdentity", "glLoadMatrixf",
        "glMatrixMode", "glMultMatrixf", "glNormal3f", "glOrtho", "glPopMatrix", "glPushMatrix",
        "glRotatef", "glScalef", "glTranslatef", "glVertex2f", "glVertex3f", "glViewport"
    };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(legacy); ++i)
        if (!strcmp(name, legacy[i])) return false;
    return true;
}

static const void *bind(const char *name, void *ctx)
{
    const load_ctx_t *c = ctx;
    if (c->lib && !c->p->extended_gl && extended_gl_import(name)) c->p->extended_gl = true;
    return c->lib ? (const void *)elf_sym_run(c->lib, name) : NULL;
}

static uintptr_t place(void *ctx, size_t size)
{
    uproc_t *p = ((load_ctx_t *)ctx)->p;
    uintptr_t va = p->next_va;
    if (size > PROC_MEM_MAX || va + size > HEAP_ZONE)
        return 0;
    p->next_va = va + size + (16 + cz_random_u32() % 64) * CZ_PAGE;
    return va;
}

/* The library template lives for the kernel's lifetime. Only the app's own
 * image and the private part of libcz are freed when its last thread exits. */
static int load(uproc_t *p, int idx, const char *name, const u8 *file, size_t len, const elf_image_t *lib,
                elf_image_t *im, char *err, size_t errlen)
{
    load_ctx_t ctx = { p, lib };
    elf_env_t env = { bind, &ctx, k_alloc, k_free, place };
    int r;
    if (lib) {
        r = elf_load(im, file, len, &env, err, errlen);
    } else {
        const elf_image_t *src = libcz_image();
        if (!src) {
            snprintf(err, errlen, "cannot load libcz");
            return -CZ_ENOMEM;
        }
        r = elf_clone_library(im, src, &env, err, errlen);
    }
    if (r < 0)
        return r;
    for (int i = 0; i < im->nseg && r == 0; i++) {
        int prot = CZ_PROT_R | (im->seg[i].prot & ELF_W ? CZ_PROT_W : 0) | (im->seg[i].prot & ELF_X ? CZ_PROT_X : 0);
        if (p->nr == PROC_REGIONS || p->mem + im->size > PROC_MEM_MAX)
            r = -CZ_ENOMEM;
        else
            r = cz_uspace_map(p->us, im->run + im->seg[i].off, im->seg[i].data, im->seg[i].size, prot);
        if (r == 0)
            p->r[p->nr++] = (region_t){ im->run + im->seg[i].off, im->seg[i].size, im->seg[i].data, prot };
        if (prot & CZ_PROT_X)
            cz_uspace_code_sync(im->seg[i].data, im->seg[i].size);
    }
    p->mem += im->size;
    if (r < 0)
        snprintf(err, errlen, "cannot map it (%d)", r);
    strlcpy(p->img[idx].name, name, sizeof(p->img[idx].name));
    p->img[idx].run = im->run;
    p->img[idx].size = im->size;
    return r;
}

int proc_run(const cz_elf_app_info_t *info, const char *path, const u8 *file, size_t len, u32 perms,
             uproc_t **slot, char *err, size_t errlen)
{
    if (!libcz_size()) {
        snprintf(err, errlen, "this kernel has no libcz");
        return -CZ_ENODEV;
    }
    uproc_t *p = cz_calloc(1, sizeof(*p));
    if (!p || !(p->us = cz_uspace_create())) {
        cz_free(p);
        snprintf(err, errlen, "out of memory");
        return -CZ_ENOMEM;
    }
    strlcpy(p->id, info->id, sizeof(p->id));
    strlcpy(p->title, info->title[0] ? info->title : info->id, sizeof(p->title));
    const char *f = strrchr(path, '/');
    p->perms = perms;
    p->next_va = CZ_USER_BASE + (256 + cz_random_u32() % 4096) * (uintptr_t)CZ_PAGE;
    p->heap = p->heap_end = HEAP_ZONE + (cz_random_u32() % 4096) * (uintptr_t)CZ_PAGE;
    cz_mutex_init(&p->run);
    cz_mutex_init(&p->mic_mx);
    cz_mutex_init(&p->cam_mx);
    cz_mutex_init(&p->imu_mx);
    cz_waitq_init(&p->gone);
    cz_list_add_tail(&procs, &p->node);
    p->refs = 1;

    elf_image_t lib = { 0 }, app = { 0 };
    int r = load(p, 1, "libcz.so", NULL, 0, NULL, &lib, err, errlen);
    if (r == 0) {
        cz_yield();
        r = load(p, 0, f ? f + 1 : path, file, len, &lib, &app, err, errlen);
    }
    /* Each image owns at most one block. Shared regions are borrowed. */
    p->imgmem[0] = lib.mem;
    p->imgmem[1] = app.mem;
    p->nimg = p->nr;
    uthr_t *t = NULL;
    if (r == 0) {
        const cz_elf_app_info_t *ai = elf_sym(&app, "cz_app_info");
        if (ai && (size_t)((const u8 *)ai - app.mem) > app.size - sizeof(*ai))
            ai = NULL;
        ustart_t st = {
            .init = app.init ? app.run + (app.init - app.lo) : 0, .fini = app.fini ? app.run + (app.fini - app.lo) : 0,
            .init_array = app.run + (app.init_array - app.lo), .init_n = app.init_arraysz / 8,
            .fini_array = app.run + (app.fini_array - app.lo), .fini_n = app.fini_arraysz / 8,
            .linit = lib.init ? lib.run + (lib.init - lib.lo) : 0, .lfini = lib.fini ? lib.run + (lib.fini - lib.lo) : 0,
            .linit_array = lib.run + (lib.init_array - lib.lo), .linit_n = lib.init_arraysz / 8,
            .lfini_array = lib.run + (lib.fini_array - lib.lo), .lfini_n = lib.fini_arraysz / 8,
        };
        st.main = ai && ai->magic == CZ_ELF_APP_MAGIC && ai->abi == CZ_ELF_ABI ? (u64)(uintptr_t)ai->main : 0;
        strlcpy(st.id, p->id, sizeof(st.id));
        strlcpy(st.title, p->title, sizeof(st.title));
        p->entry = elf_sym_run(&lib, "cz__ustart");
        p->thread_entry = elf_sym_run(&lib, "cz__uthread");
        u8 *mem = NULL;
        p->start = proc_map(p, 0, sizeof(st), CZ_PROT_R, &mem);
        r = -CZ_ENOMEM;
        if (!st.main || !p->entry || !p->thread_entry)
            snprintf(err, errlen, "no main() in its CZ_ELF_APP descriptor");
        else if (!p->start || (memcpy(mem, &st, sizeof(st)), r = proc_thread(p, p->entry, p->start, USTACK, 1, "main", true)) < 0)
            snprintf(err, errlen, "out of memory");
        else
            t = p->th[r - 1];
    }
    if (t) {
        *slot = p;
        CZ_LOGI(TAG, "%s loaded at 0x%lx (%u bytes, %u relocations, %u symbols of libcz)", p->id,
                (unsigned long)app.run, (unsigned)app.size, (unsigned)app.nrela, (unsigned)app.nimports);
        CZ_LOGI(TAG, "%s libcz at 0x%lx shared=%u private=%u bytes", p->id,
                (unsigned long)lib.run, (unsigned)lib.shared_bytes, (unsigned)lib.private_bytes);
        run_loop(t);
        *slot = NULL;
        proc_kill(p, 0, "%s", "");
        p->th[t->tid - 1] = NULL;
        cz_free(t);
        p->refs--;
        r = p->why;
        if (r)
            strlcpy(err, p->msg, errlen);
        /* The helper threads leave at their next system call or interrupt.  One in a longer
         * wait (a connection attempt) finishes that first, and frees the rest then. */
        u64 end = cz_time_ms() + 2 * US_SLICE_MS;
        while (p->refs > 1 && cz_time_ms() < end)
            cz_waitq_wait(&p->gone, (int)(end - cz_time_ms()));
        if (p->refs > 1)
            CZ_LOGW(TAG, "%s: %d thread%s still on the way out", p->id, p->refs - 1, p->refs > 2 ? "s" : "");
    }
    proc_put(p);
    return r;
}
