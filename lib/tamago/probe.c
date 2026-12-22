#ifdef CZ_SELFTEST_TAMAGO
#include <cz/board.h>
#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/pool.h>
#include <cz/resident.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <string.h>
#include "probe.h"

#define ARENA_SIZE (32u << 20)
extern int cz_go_enter(uintptr_t entry, u8 *base, u8 *top);
static cz_tty_t *console;
static cz_sem_t request, finished;
static volatile unsigned rounds;
static unsigned yields, switches, sleeps;
static bool stopping;

#ifdef CZ_POOL_RESIDENT
static cz_resident_t job;
static u8 entropy[256], output[1024];
static unsigned consumed, written;
static int run_go(void *arg)
{
    u8 *base = arg;
    __asm__ volatile("ic iallu; dsb ish; isb" ::: "memory");
    return cz_go_enter(PROBE_ENTRY,base,base+ARENA_SIZE);
}

static void compute(void *arg, int i)
{
    u32 *sums = arg;
    u32 x = i+1;
    for (int k=0; k<10000; k++) x = 1664525u*x + 1013904223u;
    sums[cz_pool_core()] += x;
}

static int exercise(u8 *base, const char *mode)
{
    bool cancel = !strcmp(mode,"cancel");
    bool parked = !strcmp(mode,"parked");
    if (!cancel && !parked && strcmp(mode,"worker")) return 1;
    consumed = sizeof(entropy);
    written = yields = sleeps = 0;
    unsigned requests = 0;
    cz_res_status_t s = {0};
    int rc = cz_res_start(&job,run_go,base);
    if (rc) return 1;
    bool requested = false, paused = false, resumed = false;
    u32 sums[CZ_POOL_CORES] = {0};
    cz_pool_spec_t work = {.unit=compute,.ctx=sums,.n=128,.quiet=true};
    int timeout = -1;
    for (;;) {
        cz_res_wait(&job,&s,timeout);
        timeout = -1;
        if (s.state == CZ_RES_EXITED) break;
        if (s.state == CZ_RES_RUNNING && s.reports && !requested) {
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
    cz_tty_write(console,output,written);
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
            return !cz_res_checkpoint(&job,yields == 1);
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
        break;
    }
    }
    return 0;
}

static int probe(cz_tty_t *tty, int argc, char **argv)
{
    if (cz_platform() != CZ_PLATFORM_EMU || console) return 1;
    console = tty;
    int rc = 1;
    u8 *base = cz_memalign(PROBE_BASE, ARENA_SIZE);
    if ((uintptr_t)base != PROBE_BASE) {
        cz_tty_puts(tty,"TamaGo fixed address unavailable\n");
        goto done;
    }
    cz_file_t *f;
    if (cz_open("/sd/probe.bin",CZ_O_RDONLY,&f)) goto done;
    cz_sha256_ctx hash;
    cz_sha256_init(&hash);
    size_t pos = 0;
    if (cz_fsize(f) == PROBE_SIZE) {
        while (pos < PROBE_SIZE) {
            ssize_t n = cz_read(f,base+pos,CZ_MIN(32768u,PROBE_SIZE-pos));
            if (n <= 0) break;
            cz_sha256_update(&hash,base+pos,n);
            pos += n;
            cz_yield();
        }
    }
    u8 digest[32];
    cz_sha256_final(&hash,digest);
    if (cz_close(f) || pos != PROBE_SIZE || memcmp(expected,digest,32)) {
        cz_tty_puts(tty,"TamaGo image mismatch\n");
        goto done;
    }
    for (; pos < ARENA_SIZE; pos += 1u<<20) {
        memset(base+pos,0,CZ_MIN(1u<<20,ARENA_SIZE-pos));
        cz_yield();
    }
    cz_dcache_clean(base,PROBE_SIZE);
    __asm__ volatile("dsb ish; ic iallu; dsb ish; isb" ::: "memory");
#ifdef CZ_POOL_RESIDENT
    if (argc == 2) {
        rc = exercise(base,argv[1]);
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
    if (yields != 32 || switches != yields || rounds != yields || !sleeps) rc = 1;
done:
    cz_free(base);
    if (cz_heap_check()) rc = 1;
    if (!rc) cz_tty_puts(tty,"G3 heap ok\n");
    console = NULL;
    return rc;
}
CZ_SHELL_CMD(goprobe, "goprobe - run the QEMU TamaGo self-test", probe);
#endif
