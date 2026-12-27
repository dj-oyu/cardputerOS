#include <cz/update.h>
#ifdef CZ_SELFTEST_TAMAGO
#include <cz/board.h>
#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/pool.h>
#include <cz/proc.h>
#include <cz/resident.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <string.h>
#include "probe.h"

#if defined(CZ_OXIDE_SHELL) && !defined(CZ_OXIDE_METRICS)
#define TOOLCHAIN_RELEASE 1
#else
#define TOOLCHAIN_RELEASE 0
#endif

#if defined(CZ_SELFTEST_TSGO) || defined(CZ_SELFTEST_ESBUILD)
#define PROBE_SOURCE
#endif
#if defined(CZ_SELFTEST_TSGO_CHECK) || defined(CZ_SELFTEST_ESBUILD)
#define PROBE_HIGH_WATER
#endif
#if defined(CZ_SELFTEST_TSGO_EMIT) || defined(CZ_SELFTEST_ESBUILD)
#define PROBE_OUTPUT
#endif
#ifdef CZ_SELFTEST_ESBUILD
#include <cz/esbuild.h>
#ifdef CZ_OXIDE_CZC
#include <cz/czc.h>
/* Protected by the same single-owner lease as source and js. */
static cz_czc_info_t *building;
static const char *editor_kind, *editor_filter;
static u32 editor_position;
#endif
#define EMIT_PHASE "esbuild"
#else
#define EMIT_PHASE "G7"
#endif

extern int cz_go_enter(uintptr_t entry, u8 *base, u8 *top);
static cz_tty_t *console;
static bool interrupted(void)
{
    return cz_proc_stopping() || cz_shell_interrupted(console);
}
static cz_sem_t request, finished;
static volatile unsigned rounds;
static unsigned yields, switches, sleeps;
static bool stopping;

#ifdef CZ_POOL_RESIDENT
static cz_resident_t job;
static u64 entered, main_at, exited;
static u8 entropy[256], output[1024];
static unsigned consumed, written;
#ifdef PROBE_SOURCE
static char source_path[CZ_PATH_MAX], *source;
static size_t source_len;
static bool bind_source;
static int check_mode;

#ifdef CZ_SELFTEST_ESBUILD
static char destination[CZ_PATH_MAX];
static struct module_request {
    char name[CZ_PATH_MAX];
    char data[128*1024];
} *module_request;
static size_t module_result;

/* WAITING publishes the request. WAKE publishes the bytes and length + 1. */
static bool module_allowed(const char *name)
{
    if (strncmp(source_path,"/wt/",4)) return !strncmp(name,"/sd/",4);
    const char *end=strchr(source_path+4,'/');
    return end && !strncmp(name,source_path,(size_t)(end-source_path)+1) &&
        !strstr(name,"/../") && !strchr(name,'\\');
}

static size_t read_module(struct module_request *m)
{
    if (!memchr(m->name,0,sizeof(m->name))) return 0;
    if (m->name[0] == '?') {
        const char *name = m->name+1;
        cz_stat_t st;
        if (!strcmp(name,"/sd")) return 2;
        if (!module_allowed(name) || cz_stat(name,&st)) return 0;
        return st.is_dir ? 2 : 1;
    }
    if (!module_allowed(m->name) ||
        !strcasecmp(m->name,destination)) return 0;
    cz_file_t *f;
    if (cz_open(m->name,CZ_O_RDONLY,&f)) return 0;
    i64 n = cz_fsize(f);
    size_t pos = 0;
    if (n >= 0 && (u64)n <= sizeof(m->data)) {
        while (pos < (size_t)n) {
            ssize_t got = cz_read(f,m->data+pos,CZ_MIN(32768u,(size_t)n-pos));
            if (got <= 0) break;
            pos += got;
            cz_yield();
        }
    }
    return cz_close(f) || pos != (size_t)n ? 0 : pos+1;
}
#endif

#ifdef PROBE_OUTPUT
/* Single Go arena, with publication synchronized by the worker's EXITED. */
static struct {
    uintptr_t data;
    size_t size;
    bool ready;
} js;

static int save_js(cz_tty_t *tty, const char *path, char **memory)
{
    const uintptr_t limit = PROBE_BASE + ARENA_SIZE;
    if (!js.ready || (js.size && (js.data < PROBE_BASE || js.data >= limit ||
                                  js.size > limit-js.data))) return 2;
    if (interrupted()) return 130;
#ifdef CZ_OXIDE_CZC
    if (building) {
        if (cz_czc_publish(source_path,source,source_len,(const void *)js.data,js.size,building)) return 0;
        return interrupted() ? 130 : 4;
    }
#endif
    if (memory) {
        // Only the output must outlive the Go arena. Install reuses this copy.
        if (js.size > 1024*1024) return 2;
        char *data = cz_malloc(js.size+1);
        if (!data) return 2;
        if (js.size) memcpy(data,(const void *)js.data,js.size);
        data[js.size] = 0;
        *memory = data;
        return 0;
    }
    u64 start = cz_time_us();
    cz_stage_t *stage;
    int rc = cz_stage_begin(path,&stage);
    if (!rc) {
        for (size_t pos = 0; pos < js.size && !rc; pos += 16384) {
            if (interrupted()) rc = -CZ_ECANCELED;
            else rc = cz_stage_write(stage,(const void *)(js.data+pos),CZ_MIN(16384u,js.size-pos));
            cz_yield();
        }
        if (!rc && interrupted()) rc = -CZ_ECANCELED;
        int end = cz_stage_finish(stage,!rc,NULL);
        if (!rc) rc = end;
    }
    if (rc == -CZ_ECANCELED) return 130;
    if (rc) return cz_shell_error(tty,"goprobe",path,rc);
    cz_tty_printf(tty,EMIT_PHASE " save_us %lu output %s\n",cz_time_us()-start,path);
    return 0;
}
#endif

/* Core 0 owns both the VFS handle and the snapshot until EXITED. */
static int read_source(cz_tty_t *tty, const char *name)
{
    if (cz_shell_path(tty,name,source_path,sizeof(source_path)) ||
        strncmp(source_path,"/sd/",4)) return 1;
    const char *ext = strrchr(source_path,'.');
#ifdef CZ_SELFTEST_ESBUILD
    if (!strcasecmp(source_path,destination)) return 1;
#endif
    if (!ext || (strcmp(ext,".ts") && strcmp(ext,".tsx")
#ifdef CZ_SELFTEST_ESBUILD
                 && strcmp(ext,".js") && strcmp(ext,".jsx")
#ifdef CZ_OXIDE_SHELL
                 && strcmp(ext,".mjs") && strcmp(ext,".cjs")
#endif
#endif
                 )) return 1;
    cz_file_t *f;
    if (cz_open(source_path,CZ_O_RDONLY,&f)) return 1;
    i64 n = cz_fsize(f);
    if (n >= 0 && n <= 128*1024) source = cz_malloc((size_t)n+1);
    source_len = 0;
    while (source && source_len < (size_t)n) {
        ssize_t got = cz_read(f,source+source_len,CZ_MIN(32768u,(size_t)n-source_len));
        if (got <= 0) break;
        source_len += got;
        cz_yield();
    }
    return cz_close(f) || !source || source_len != (size_t)n;
}
#endif
static int run_go(void *arg)
{
    u8 *base = arg;
    __asm__ volatile("ic iallu; dsb ish; isb" ::: "memory");
    entered = cz_time_us();
    int result = cz_go_enter(PROBE_ENTRY,base,base+ARENA_SIZE);
    exited = cz_time_us();
    return result;
}

static void compute(void *arg, int i)
{
    u32 *sums = arg;
    u32 x = i+1;
    for (int k=0; k<10000; k++) x = 1664525u*x + 1013904223u;
    sums[cz_pool_core()] += x;
}

#if !TOOLCHAIN_RELEASE
/* QEMU regression: the owner must join both jobs even on a failed check. */
static int test_park(void *arg)
{
    return cz_res_park(arg, 0) ? 1 : 130;
}

static int test_owner(void *arg)
{
    cz_sem_t *ready = arg;
    cz_resident_t r[3];
    cz_res_status_t s[2] = {0};
    cz_pool_stats_t before, live, after;
    cz_pool_stats(&before);
    int count = 0;
    bool ok = false;
    for (; count < 2; count++) {
        if (cz_res_start(&r[count], test_park, &r[count])) goto done;
        do cz_res_wait(&r[count], &s[count], -1);
        while (s[count].state != CZ_RES_WAITING);
    }
    if (s[0].core == s[1].core || cz_res_start(r, test_park, r) != -CZ_EBUSY) goto done;
    int rc = cz_res_start(&r[2], test_park, &r[2]);
    if (!rc) {
        cz_res_status_t extra = {0};
        cz_res_signal(&r[2], CZ_RES_CANCEL);
        while (extra.state != CZ_RES_EXITED) cz_res_wait(&r[2], &extra, -1);
    }
    if (rc != -CZ_EBUSY || cz_res_signal(r, CZ_RES_PAUSE)) goto done;
    while (s[0].state != CZ_RES_PAUSED) cz_res_wait(r, s, -1);
    u32 sums[CZ_POOL_CORES] = {0};
    cz_pool_spec_t work = {.unit=compute, .ctx=sums, .n=8, .quiet=true};
    if (cz_pool_run(&work) || !sums[6-s[0].core-s[1].core]) goto done;
    cz_pool_stats(&live);
    cz_sleep_ms(5);
    cz_pool_stats(&after);
    int a = s[0].core, b = s[1].core;
    ok = after.jobs == before.jobs + 2 &&
         after.res_pause_us[a] > live.res_pause_us[a] &&
         after.res_wait_us[b] > live.res_wait_us[b] &&
         after.busy_us[a] == live.busy_us[a] && after.busy_us[b] == live.busy_us[b];
done:
    cz_sem_post(ready);
    for (int i = 0; i < count; i++) {
        if (!ok) cz_res_signal(&r[i], CZ_RES_CANCEL);
        while (s[i].state != CZ_RES_EXITED) cz_res_wait(&r[i], &s[i], -1);
        ok = ok && s[i].result == 130;
    }
    cz_pool_stats(&after);
    return !(ok && cz_proc_stopping() && after.jobs == before.jobs &&
             after.res_pause_us[s[0].core] - before.res_pause_us[s[0].core] == s[0].paused_us &&
             after.res_wait_us[s[1].core] - before.res_wait_us[s[1].core] == s[1].wait_us);
}

/* The process may return with a handle in tracked memory. The scheduler
 * must drain its cancelled worker before releasing that memory. */
static int test_return(void *arg)
{
    (void)arg;
    cz_resident_t *r = cz_proc_malloc(sizeof(*r));
    if (!r || cz_res_start(r, test_park, r)) return 1;
    cz_res_status_t s = {0};
    while (s.state != CZ_RES_WAITING) cz_res_wait(r, &s, -1);
    return 0;
}

static void test_low(void *arg)
{
    *(volatile u64 *)arg = cz_time_us();
}

static int schedprobe(cz_tty_t *tty, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (cz_platform() != CZ_PLATFORM_EMU) return 1;
    volatile u64 ran = 0;
    u64 start = cz_time_us();
    cz_thread_t *low = cz_thread_create("low", test_low, (void *)&ran, 0, CZ_PRIO_LOW);
    if (!low) return 1;
    while (!ran && cz_time_us()-start < 250000)
        if (cz_should_yield()) cz_yield();
    bool ok = ran != 0;
    cz_thread_join(low);
    cz_tty_printf(tty, "low ready us %lu\n", ran-start);
    if (!ok) return 1;
    const int signals[] = {CZ_SIGINT, CZ_SIGTERM, CZ_SIGKILL};
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(signals); i++) {
        cz_sem_t ready;
        cz_sem_init(&ready, 0);
        cz_proc_spec_t spec = {.main=test_owner, .arg=&ready, .name="res-test", .prio=CZ_PRIO_NORMAL};
        int pid = cz_proc_spawn(&spec), status;
        if (pid < 1) return 1;
        cz_sem_wait(&ready, -1);
        int rc = cz_proc_kill(pid, signals[i]);
        if (cz_proc_wait(pid, &status, -1) || rc || status) return 1;
    }
    cz_proc_spec_t spec = {.main=test_return, .name="res-exit", .prio=CZ_PRIO_NORMAL};
    int pid = cz_proc_spawn(&spec), status;
    if (pid < 1 || cz_proc_wait(pid, &status, -1) || status) return 1;
    cz_tty_puts(tty, "resident scheduler passed\n");
    return 0;
}
CZ_SHELL_CMD(schedprobe, "schedprobe - QEMU worker scheduling self-test", schedprobe);
#endif

static const char *phase(const char *mode)
{
    if (!strcmp(mode,"bundle")) return "esbuild";
    if (!strcmp(mode,"emit")) return "G7";
    if (!strcmp(mode,"bind")) return "G5";
    if (!strcmp(mode,"parse")) return "G4";
    return "G6";
}

static int exercise(u8 *base, const char *mode, bool preview)
{
    bool cancel = !strcmp(mode,"cancel");
    bool parked = !strcmp(mode,"parked");
    bool parsing = false;
#ifdef PROBE_SOURCE
    parsing = source != NULL;
#endif
    if (!parsing && !cancel && !parked && strcmp(mode,"worker")) return 1;
    main_at = 0;
    consumed = sizeof(entropy);
    written = yields = sleeps = 0;
    unsigned requests = 0;
    cz_res_status_t s = {0};
    u64 started = cz_time_us();
    int rc = cz_res_start(&job,run_go,base);
    if (rc) return rc == -CZ_ECANCELED ? 130 : 1;
    bool stopped = false;
    bool requested = false, paused = false, resumed = false;
    u32 sums[CZ_POOL_CORES] = {0};
    cz_pool_spec_t work = {.unit=compute,.ctx=sums,.n=128,.quiet=true};
    int timeout = -1;
    for (;;) {
        /* Foreground Ctrl+C is polled by the shell. Process signals also
         * reach the worker directly, including during an indefinite park. */
        // Preview has no shell input. Its process signal cancels the resident.
        int wait_ms = preview ? timeout : (timeout < 0 ? 10 : CZ_MIN(timeout,10));
        cz_res_wait(&job,&s,wait_ms);
        if (interrupted()) {
            stopped = true;
            if (s.state != CZ_RES_EXITED) cz_res_signal(&job,CZ_RES_CANCEL);
            while (s.state != CZ_RES_EXITED) cz_res_wait(&job,&s,-1);
            break;
        }
        timeout = -1;
        if (s.state == CZ_RES_EXITED) break;
        if (!TOOLCHAIN_RELEASE && parsing && s.reports >= 2 && !requested && cz_platform() == CZ_PLATFORM_EMU) {
            requested = true;
#ifdef CZ_SELFTEST_ESBUILD
            cz_tty_puts(console,"esbuild module checkpoint\n");
#else
            cz_tty_puts(console,"G4 parser checkpoint\n");
#endif
        }
        if (!parsing && s.state == CZ_RES_RUNNING && s.reports && !requested) {
            requested = true;
            cz_res_signal(&job,CZ_RES_PAUSE);
        } else if (s.state == CZ_RES_PAUSED && !paused) {
            paused = true;
            rc = cz_pool_run(&work);
            cz_res_signal(&job,parked ? CZ_RES_CANCEL : CZ_RES_RESUME);
        } else if (paused && s.state == CZ_RES_RUNNING && !resumed) {
            resumed = true;
            if (cancel) cz_res_signal(&job,CZ_RES_CANCEL);
            else if (!rc) rc = cz_pool_run(&work);
        } else if (s.state == CZ_RES_WAITING) {
            if (!s.deadline_us) {
#ifdef CZ_SELFTEST_ESBUILD
                if (module_request) {
                    module_result = read_module(module_request);
                    module_request = NULL;
                    cz_res_signal(&job,CZ_RES_WAKE);
                    continue;
                }
#endif
                cz_random_bytes(entropy,sizeof(entropy));
                requests++;
                cz_res_signal(&job,CZ_RES_WAKE);
                continue;
            }
            u64 now = cz_time_us();
            if (now < s.deadline_us) timeout = (int)((s.deadline_us-now+999)/1000);
            else cz_res_signal(&job,CZ_RES_WAKE);
        }
    }
    if (stopped) {
        cz_tty_printf(console,"worker stopped points=%u result=%d\n", yields, s.result);
        return 130;
    }
    u64 elapsed = cz_time_us()-started;
    if (TOOLCHAIN_RELEASE && parsing) {
        // The caller formats compiler diagnostics for the shell or zcode.
        if (s.result && !preview) cz_tty_write(console,output,written);
        return s.result;
    }
    cz_tty_write(console,output,written);
    if (main_at)
        cz_tty_printf(console,"Worker_us dispatch %lu init %lu main %lu notify %lu total %lu\n",
                      entered-started,main_at-entered,exited-main_at,started+elapsed-exited,elapsed);
    if (parsing) {
#ifdef PROBE_HIGH_WATER
        if (check_mode && main_at) {
            /* EXITED makes the high-water mark stable until the owner frees base. */
            uintptr_t high;
            memcpy(&high, base+PROBE_BREAK_OFFSET, sizeof(high));
            if (high < PROBE_BASE+PROBE_SIZE || high > PROBE_BASE+ARENA_SIZE) return 2;
#ifdef CZ_OXIDE_CZC
            if (building) CZ_LOGI("zcode","CZC arena_high=%lu image=%lu",high-PROBE_BASE,(u64)PROBE_SIZE);
#endif
            cz_tty_printf(console,"%s arena_high %lu image %lu\n",phase(mode),high-PROBE_BASE,(u64)PROBE_SIZE);
        }
#endif
        cz_tty_printf(console,"%s core=%d worker_us=%lu exit=%d\n",phase(mode),s.core,elapsed,s.result);
        return s.result;
    }
    unsigned mask = 0;
    for (int i=0; i<CZ_POOL_CORES; i++) if (sums[i]) mask |= 1u<<i;
    cz_tty_printf(console,"G35 core=%d irq=%u paused=%d resumed=%d compute=%x requests=%u yields=%u sleeps=%u exit=%d\n",
                  s.core,s.irqs,paused,resumed,mask,requests,yields,sleeps,s.result);
    return rc || !s.core || !s.irqs || !paused || resumed == parked || !requests ||
           !mask || (mask & (1u | (1u<<s.core))) ||
           (cancel || parked ? (s.result != 130 || yields >= 32) : (s.result || yields != 32 || !sleeps));
}
#endif

static void witness(void *arg)
{
    for (;;) {
        cz_sem_wait(&request, -1);
        if (stopping) break;
        rounds++;
    }
    cz_sem_post(&finished);
}

u64 cz_go_dispatch(u64 op, u64 arg)
{
#ifdef CZ_POOL_RESIDENT
    if (cz_pool_core()) {
        switch (op) {
#ifdef PROBE_OUTPUT
#ifdef CZ_SELFTEST_ESBUILD
#ifdef CZ_OXIDE_CZC
        case 11: return building != NULL;
        case 12:
            if (!editor_kind) return 0;
            switch (arg) {
            case 0: return 1;
            case 1: return (uintptr_t)editor_kind;
            case 2: return strlen(editor_kind);
            case 3: return (uintptr_t)editor_filter;
            case 4: return strlen(editor_filter);
            case 5: return editor_position;
            }
            return 0;
#endif
        case 10:
            if (arg < PROBE_BASE || arg > PROBE_BASE+ARENA_SIZE-sizeof(*module_request)) return 0;
            module_request = (struct module_request *)arg;
            if (!cz_res_park(&job,0)) return 0;
            return module_result;
#endif
        case 8: js.data = arg; return 0;
        case 9: js.size = arg; js.ready = true; return 0;
#endif
        case 7: main_at = cz_time_us(); return 0;
        case 0: return cz_time_us()*1000;
        case 1:
            if (written < sizeof(output)) output[written++] = arg;
            return 0;
        case 2:
            if (consumed == sizeof(entropy)) {
                if (!cz_res_park(&job,0)) return 256;
                consumed = 0;
            }
            return entropy[consumed++];
        case 3:
            if (!arg || arg > cz_time_us()*1000+10000000000ull) return 1;
            sleeps++;
            return cz_res_park(&job,(arg+999)/1000) ? 0 : 130;
        case 5:
            yields++;
            bool report = yields == 1;
#ifdef PROBE_SOURCE
            report |= source && yields == 2;
#endif
            return !cz_res_checkpoint(&job,report);
#ifdef PROBE_SOURCE
        case 6:
            switch (arg) {
            case 0: return source != NULL;
            case 1: return (uintptr_t)source_path;
            case 2: return strlen(source_path);
            case 3: return (uintptr_t)source;
            case 4: return source_len;
            case 5: return bind_source;
            case 6: return check_mode;
            }
            return 0;
#endif
        default: return 1;
        }
    }
#endif
    switch (op) {
    case 0: return cz_time_us() * 1000;
    case 1: {
        u8 c = arg;
        cz_tty_write(console, &c, 1);
        break;
    }
    case 2: return (u8)cz_random_u32();
    case 3: {
        u64 now = cz_time_us()*1000;
        if (!arg || arg > now + 10000000000ull)
            return 1;
        if (arg > now) {
            sleeps++;
            cz_sleep_us((arg-now+999)/1000);
        }
        break;
    }
    case 5: {
        unsigned before = rounds;
        yields++;
        cz_sem_post(&request);
        cz_yield();
        switches += rounds != before;
        return interrupted();
    }
    }
    return 0;
}

typedef struct {
    cz_sha256_ctx hash;
    const u8 *base;
    size_t available, hashed;
    u64 sha_us, read_us, yield_us, wait_us, load_us;
    int core;
} image_load_t;

static void hash_chunk(image_load_t *load)
{
    u64 t = cz_time_us();
    cz_sha256_update(&load->hash, load->base + load->hashed, load->available - load->hashed);
    load->sha_us += cz_time_us() - t;
    load->hashed = load->available;
}

#ifdef CZ_POOL_RESIDENT
/* Each WAITING acknowledges the previous chunk. The owner publishes a
 * new immutable prefix under the resident lock via WAKE. No buffer reuse. */
static int hash_image(void *arg)
{
    image_load_t *load = arg;
    while (load->hashed < PROBE_SIZE) {
        if (!cz_res_park(&job, 0)) return 1;
        hash_chunk(load);
    }
    return 0;
}
#endif

static bool load_image(cz_file_t *f, u8 *base, image_load_t *load)
{
    if (cz_fsize(f) != PROBE_SIZE) return false;
    u64 start = cz_time_us();
    load->base = base;
    cz_sha256_init(&load->hash);
#ifdef CZ_POOL_RESIDENT
    cz_res_status_t status = {0};
    bool parallel = cz_res_start(&job, hash_image, load) == 0;
#endif
    size_t pos = 0;
    while (pos < PROBE_SIZE) {
        if (interrupted()) break;
        size_t size = CZ_MIN(32768u, PROBE_SIZE-pos);
        u64 t = cz_time_us();
        ssize_t n = cz_read(f, base+pos, size);
        u64 got = cz_time_us();
        load->read_us += got-t;
        if (n <= 0 || (size_t)n > size) break;
        pos += n;
#ifdef CZ_POOL_RESIDENT
        if (parallel) {
            /* Wait for a fresh sequence, even if the last snapshot was WAITING. */
            do {
                cz_res_wait(&job, &status, -1);
            } while (status.state != CZ_RES_WAITING && status.state != CZ_RES_EXITED);
            if (status.state == CZ_RES_EXITED) break;
            load->available = pos;
            if (cz_res_signal(&job, CZ_RES_WAKE)) break;
            load->wait_us += cz_time_us()-got;
        } else
#endif
        {
            load->available = pos;
            hash_chunk(load);
        }
        t = cz_time_us();
        cz_yield();
        load->yield_us += cz_time_us()-t;
    }
#ifdef CZ_POOL_RESIDENT
    if (parallel) {
        u64 t = cz_time_us();
        if (load->available != PROBE_SIZE) cz_res_signal(&job, CZ_RES_CANCEL);
        while (status.state != CZ_RES_EXITED) cz_res_wait(&job, &status, -1);
        load->wait_us += cz_time_us()-t;
        load->core = status.core;
        if (status.result) return false;
    }
#endif
    u8 digest[32];
    cz_sha256_final(&load->hash, digest);
    load->load_us = cz_time_us()-start;
    return load->hashed == PROBE_SIZE && !memcmp(expected, digest, sizeof(digest));
}

#ifdef CZ_SELFTEST_ESBUILD
static size_t preview_limit(const char *path)
{
#ifdef CZ_OXIDE_SHELL
    const char *ext = strrchr(path, '.');
    if (ext && !strcmp(ext, ".js")) return 1024*1024;
#endif
    return 128*1024;
}
#endif

static cz_waitq_t idle = CZ_WAITQ_INIT(idle);
static void unlock_compiler(void)
{
    console = NULL;
    cz_waitq_wake_all(&idle);
}

#ifdef CZ_SELFTEST_ESBUILD
/* There is one compiler. An app that opens while an agent starts compiles at the same time: wait for it.
 * False: stopped, or still busy after a minute. The timeout only looks for a stop request. */
static bool acquire(cz_tty_t *tty)
{
    const u64 end = cz_time_us() + 60000000u;
    while (console) {
        if (cz_proc_stopping() || cz_shell_interrupted(tty) || cz_time_us() > end) return false;
        cz_wait_event(&idle, !console, 200);
    }
    return true;
}
#endif

static int run_probe(cz_tty_t *tty, int argc, char **argv,
                     const char *draft, size_t length, char **result)
{
    if (console) return 1;
#ifdef CZ_SELFTEST_ESBUILD
    module_request = NULL;
    bool source_cmd = false;
#elif defined(CZ_SELFTEST_TSGO)
    bool source_cmd = argc == 3 && (!strcmp(argv[1],"parse") || !strcmp(argv[1],"bind"));
#ifdef CZ_SELFTEST_TSGO_CHECK
    if (argc == 3 && (!strcmp(argv[1],"check") || !strcmp(argv[1],"check-nolib"))) source_cmd = true;
#endif
#endif
#ifdef PROBE_OUTPUT
#ifdef CZ_SELFTEST_ESBUILD
    bool editor = draft != NULL;
#ifdef CZ_OXIDE_CZC
    editor |= building != NULL;
#endif
    bool emit = editor || (argc == 4 && !strcmp(argv[1],"bundle"));
#else
    char destination[CZ_PATH_MAX];
    bool emit = argc == 4 && !strcmp(argv[1],"emit");
#endif
#ifdef CZ_SELFTEST_ESBUILD
    if (editor) {
        destination[0] = 0;
        if (length > preview_limit(argv[2]) || (strncmp(argv[2],"/sd/",4) && strncmp(argv[2],"/wt/",4)) ||
            strlcpy(source_path,argv[2],sizeof(source_path)) >= sizeof(source_path))
            return 1;
        source_cmd = true;
    } else
#endif
    if (emit) {
        if (cz_shell_path(tty,argv[3],destination,sizeof(destination))) return 1;
        const char *ext = strrchr(destination,'.');
        if (strncmp(destination,"/sd/",4) || !ext || strcmp(ext,".js")) {
            cz_tty_puts(tty,"Expected /sd/*.js output\n");
            return 1;
        }
        source_cmd = true;
    }
#endif
    if (cz_platform() != CZ_PLATFORM_EMU) {
#ifdef CZ_POOL_RESIDENT
        if (cz_platform() != CZ_PLATFORM_HW) return 1;
        bool allowed = argc == 2 && !strcmp(argv[1],"worker");
#ifdef PROBE_SOURCE
        allowed |= source_cmd;
#endif
        if (!allowed) return 1;
#else
        return 1;
#endif
    }
    if (argc != 1
#ifdef CZ_POOL_RESIDENT
        && !(argc == 2 && (!strcmp(argv[1],"worker") || !strcmp(argv[1],"cancel") || !strcmp(argv[1],"parked")))
#endif
#ifdef PROBE_SOURCE
        && !source_cmd
#endif
    ) return 1;
    console = tty;
    int rc = 1;
    u64 begin = cz_time_us();
    u64 ready = 0, source_us = 0;
    image_load_t load = {0};
    u64 clear_us = 0, cache_us = 0;
    u8 *base = cz_memalign(PROBE_BASE, ARENA_SIZE);
    u64 allocated = cz_time_us();
    if ((uintptr_t)base != PROBE_BASE) {
        cz_tty_puts(tty,"TamaGo fixed address unavailable\n");
        goto done;
    }
#ifdef PROBE_SOURCE
    bind_source = source_cmd && !strcmp(argv[1],"bind");
    check_mode = 0;
    if (source_cmd && !strcmp(argv[1],"check")) check_mode = 2;
    if (source_cmd && !strcmp(argv[1],"check-nolib")) check_mode = 1;
#ifdef PROBE_OUTPUT
    if (emit) {
        check_mode = 3;
        memset(&js,0,sizeof(js));
    }
#endif
    if (source_cmd) {
        if (draft) {
            source = (char *)draft; // borrowed until the worker exits
            source_len = length;
        } else if (read_source(tty,argv[2])) {
#ifdef CZ_SELFTEST_ESBUILD
            cz_tty_puts(tty,"Expected distinct SD input (.js/.jsx/.ts/.tsx, 128 KiB max)\n");
#else
            cz_tty_puts(tty,"Cannot read /sd/*.ts or *.tsx (128 KiB max)\n");
#endif
            goto done;
        }
        source_us = cz_time_us()-allocated;
    }
#endif
    cz_file_t *f;
#ifdef CZ_SELFTEST_ESBUILD
#ifdef CZ_OXIDE_SHELL
    const char *image = cz_update_probe_path(0);
#elif defined(CZ_OXIDE_CZC)
    const char *hw_image = "/sd/czc/probe.bin";
#else
    const char *hw_image = "/sd/esjsx/probe.bin";
#endif
#elif defined(PROBE_OUTPUT)
    const char *hw_image = "/sd/g7probe/probe.bin";
#elif defined(CZ_SELFTEST_TSGO_CHECK)
    const char *hw_image = "/sd/g6probe/probe.bin";
#elif defined(CZ_SELFTEST_TSGO)
    const char *hw_image = "/sd/g4probe/probe.bin";
#else
    const char *hw_image = "/sd/go-time.bin";
#endif
#ifndef CZ_OXIDE_SHELL
    const char *image = cz_platform() == CZ_PLATFORM_HW ? hw_image : "/sd/probe.bin";
#endif
    if (cz_open(image,CZ_O_RDONLY,&f)) {
#ifdef CZ_OXIDE_CZC
        if (building) cz_tty_puts(tty,"Cache miss. Missing compiler on SD.");
#endif
        goto done;
    }
    bool verified = load_image(f, base, &load);
    int closed = cz_close(f);
    if (interrupted()) { rc = 130; goto done; }
    if (closed || !verified) {
        cz_tty_puts(tty,"TamaGo image mismatch\n");
        goto done;
    }
    for (size_t pos = PROBE_SIZE; pos < ARENA_SIZE; pos += 1u<<20) {
        u64 t = cz_time_us();
        memset(base+pos,0,CZ_MIN(1u<<20,ARENA_SIZE-pos));
        u64 cleared = cz_time_us();
        clear_us += cleared-t;
        cz_yield();
        load.yield_us += cz_time_us()-cleared;
        if (interrupted()) { rc = 130; goto done; }
    }
    if (interrupted()) { rc = 130; goto done; }
    u64 clean = cz_time_us();
    cz_dcache_clean(base,PROBE_SIZE);
    __asm__ volatile("dsb ish; ic iallu; dsb ish; isb" ::: "memory");
    ready = cz_time_us();
    cache_us = ready-clean;
#ifdef CZ_POOL_RESIDENT
#ifdef PROBE_SOURCE
    if (source) {
#ifdef CZ_SELFTEST_ESBUILD
        rc = exercise(base,argv[1],editor);
#else
        rc = exercise(base,argv[1],draft != NULL);
#endif
#ifdef PROBE_OUTPUT
        if (emit) {
            if (!rc) rc = save_js(tty,destination,result);
            memset(&js,0,sizeof(js));
        }
#endif
        goto done;
    }
#endif
    if (argc == 2) {
        rc = exercise(base,argv[1],false);
        goto done;
    }
#endif
    cz_sem_init(&request,0);
    cz_sem_init(&finished,0);
    stopping = false;
    rounds = yields = switches = sleeps = 0;
    int priority = cz_thread_get_prio(cz_thread_self());
    if (!cz_thread_create("go-witness",witness,NULL,0,priority)) goto done;
    cz_tty_puts(tty,"G1 starting TamaGo\n");
    rc = cz_go_enter(PROBE_ENTRY,base,base+ARENA_SIZE);
    stopping = true;
    cz_sem_post(&request);
    cz_sem_wait(&finished,-1);
    cz_tty_printf(tty,"G3 exit=%d yields=%u switches=%u rounds=%u sleeps=%u\n",
                  rc,yields,switches,rounds,sleeps);
    if (rc != 130 && (yields != 32 || switches != yields || rounds != yields || !sleeps)) rc = 1;
done:;
    u64 release = cz_time_us();
#ifdef PROBE_SOURCE
    if (!draft) cz_free(source);
    source = NULL;
#endif
    cz_free(base);
    if (!TOOLCHAIN_RELEASE && cz_heap_check()) {
        cz_tty_puts(tty,"probe heap check failed\n");
        rc = 2;
    }
#ifdef CZ_SELFTEST_ESBUILD
    if (editor || TOOLCHAIN_RELEASE) {
#else
    if (draft) {
#endif
        unlock_compiler();
        return rc;
    }
    u64 end = cz_time_us();
    if (ready && (argc >= 3 || (!rc && argc == 2)))
        cz_tty_printf(tty,"Probe_us alloc %lu read %lu sha %lu clear %lu yield %lu cache %lu ready %lu release %lu total %lu bytes %lu source %lu load %lu wait %lu hash_core %d\n",
                      allocated-begin,load.read_us,load.sha_us,clear_us,load.yield_us,cache_us,ready-begin,
                      end-release,end-begin,(u64)PROBE_SIZE,source_us,load.load_us,load.wait_us,load.core);
#ifdef PROBE_SOURCE
    if (source_cmd) cz_tty_printf(tty,"%s total_us=%lu status=%d\n",phase(argv[1]),end-begin,rc);
    else
#endif
    if (!rc) cz_tty_puts(tty,"G3 heap ok\n");
    unlock_compiler();
    return rc;
}
static int probe(cz_tty_t *tty, int argc, char **argv)
{
    return run_probe(tty,argc,argv,NULL,0,NULL);
}

#ifdef CZ_SELFTEST_ESBUILD
#ifdef CZ_OXIDE_CZC
int cz_czc_build(cz_tty_t *tty, const char *path, const char *draft, size_t length,
                 char *error, size_t capacity, cz_czc_info_t *info)
{
    if (length > 128*1024 || strlen(path)+5 > CZ_PATH_MAX) {
        strlcpy(error,"Entry or path too long",capacity);
        return 1;
    }
    if (cz_czc_cached(path,draft,length,info)) return 0;
    if (cz_proc_stopping()) return 130;
    if (console) {
        if (!acquire(tty)) {
            strlcpy(error,"Compiler busy",capacity);
            return cz_proc_stopping() ? 130 : 1;
        }
        if (cz_czc_cached(path,draft,length,info)) return 0;    /* it was this file */
    }
    written = 0;
    building = info;
    char *args[] = {"esbuild","bundle",(char *)path,NULL};
    int rc = run_probe(tty,3,args,draft,length,NULL);
    building = NULL;
    if (rc) {
        output[CZ_MIN(written,sizeof(output)-1)] = 0;
        const char *diag = strstr((const char *)output,"\nTS");
        const char *err = strstr((const char *)output,"esbuild error ");
        if (rc == 4) strlcpy(error,"Source changed or SD write failed",capacity);
        else if (err) strlcpy(error,err+14,capacity);
        else if (diag) {
            char *end = strchr(diag+1,'\n');
            if (end) *end = 0;
            strlcpy(error,diag+1,capacity);
        } else if (rc == 3) strlcpy(error,"No index. Check types and imports.",capacity);
        else if (!*error) strlcpy(error,"Check SD compiler and memory",capacity);
    }
    return rc;
}
#endif

#ifdef CZ_OXIDE_SHELL
int cz_oxide_query(cz_tty_t *tty, const char *src, size_t len, char *msg, size_t cap,
                   const char *kind, u32 pos, const char *filter, const char *path)
{
    if (console) { strlcpy(msg,"Compiler busy",cap); return 1; }
    editor_kind = kind;
    editor_position = pos;
    editor_filter = filter ? filter : "";
    char *result = NULL;
    int rc = cz_esbuild_preview(tty,path,src,len,msg,cap,&result);
    editor_kind = editor_filter = NULL;
    if (!rc && (!result || strlcpy(msg,result,cap) >= cap)) {
        strlcpy(msg,"Invalid query response",cap);
        rc = 1;
    }
    cz_free(result);
    return rc;
}
#endif

int cz_esbuild_preview(cz_tty_t *tty, const char *path, const char *draft,
                       size_t length, char *error, size_t capacity, char **result)
{
    *result = NULL;
    const bool large = length > preview_limit(path);
    if (large || !acquire(tty)) {
        strlcpy(error,large ? "Entry too large" : "esbuild busy",capacity);
        return 1;
    }
    written = 0;
    char *args[] = {"esbuild","bundle",(char *)path,NULL};
    int rc = run_probe(tty,3,args,draft,length,result);
    if (rc) {
        cz_free(*result);
        *result = NULL;
        if (written && capacity) {
            size_t n = CZ_MIN(written,capacity-1);
            memcpy(error,output,n);
            error[n] = 0;
        } else if (!*error) strlcpy(error,"esbuild unavailable",capacity);
    }
    return rc;
}

#if !TOOLCHAIN_RELEASE
CZ_SHELL_CMD(goprobe, "goprobe bundle /sd/main.js /sd/out.js - esbuild", probe);
#endif

static int cmd_esbuild(cz_tty_t *tty, int argc, char **argv)
{
    if (argc != 3) {
        cz_tty_puts(tty,"Usage: esbuild <input.js|jsx|ts|tsx> <output.js>\n");
        return 1;
    }
    char *args[] = {argv[0],"bundle",argv[1],argv[2],NULL};
    return probe(tty,4,args);
}
CZ_SHELL_CMD(esbuild, "esbuild <entry> <out.js> - bundle JS, JSX, TS or TSX on SD", cmd_esbuild);

#if !TOOLCHAIN_RELEASE
/* Time both tools at the same boundary, including VM startup and teardown. */
static int bundlebench(cz_tty_t *tty, int argc, char **argv)
{
    if (argc != 2) return 1;
    const char *line;
    if (!strcmp(argv[1],"esbuild"))
        line = "goprobe bundle /sd/honog7/main.js /sd/honog7/es.js";
    else if (!strcmp(argv[1],"rollup"))
        line = "node /sd/honog7/tool/bundle.mjs /sd/honog7/main.js /sd/honog7/ru.js";
    else return 1;
    if (!cz_heap_window_begin()) return 1;
    u64 start = cz_time_us();
    int rc = cz_shell_exec(tty,line);
    u64 dt = cz_time_us()-start;
    size_t peak = cz_heap_window_end();
    cz_tty_printf(tty,"bundlebench %s wall_us %lu heap_delta %lu status %d\n",argv[1],dt,peak,rc);
    return rc;
}
CZ_SHELL_CMD(bundlebench, "bundlebench esbuild|rollup - write Hono test outputs in /sd/honog7", bundlebench);
#endif
#elif defined(CZ_SELFTEST_TSGO_EMIT)
CZ_SHELL_CMD(goprobe, "goprobe emit /sd/file.ts[x] /sd/out.js | check|check-nolib|bind|parse file | worker", probe);
#elif defined(CZ_SELFTEST_TSGO_CHECK)
CZ_SHELL_CMD(goprobe, "goprobe worker | parse|bind|check|check-nolib /sd/file.ts[x]", probe);
#elif defined(CZ_SELFTEST_TSGO)
CZ_SHELL_CMD(goprobe, "goprobe worker | parse|bind /sd/file.ts[x] - TamaGo self-test", probe);
#elif defined(CZ_POOL_RESIDENT)
CZ_SHELL_CMD(goprobe, "goprobe worker - run the TamaGo worker self-test", probe);
#else
CZ_SHELL_CMD(goprobe, "goprobe - run the QEMU TamaGo self-test", probe);
#endif
#endif
