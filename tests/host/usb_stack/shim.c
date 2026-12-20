/* Kernel stand-ins for the cross-module USB stack test (tests/host/usb_stack):
 * drivers/usb (DWC2) + services/usb (UDC dispatcher, gadget, mass storage)
 * on top of the DWC2 register model of tests/host/usb_dwc2.
 *
 * Merged from tests/host/usb_dwc2/test_dwc2.c (virtual clock, simulated
 * worker thread, mailbox power, IRQ line) and tests/host/usb/shim.c (heap,
 * block device registry, SD / board identity), plus a small VFS mount table
 * for the `usbmsc` shell command.
 *
 * Threads: the test itself is the "main" thread (the app + the PC).  The
 * DWC2 driver's worker thread is simulated: whenever main blocks (cz_sem_wait,
 * cz_waitq_wait_until) or the test calls st_pump(), pending interrupts are
 * delivered and the worker runs until everything is quiet.                */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/fs_sd.h>
#include <cz/soc.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <cz/usb_msc.h>
#include "model.h"
#include "stack.h"

const char cz_version_string[] = "CardputerOS 0.1 (host test)";

/* ------------------------------------------------------------- checks */
int n_checks, n_fail;
bool verbose;

/* ------------------------------------------------------------- platform */
cz_platform_t cz_platform(void) { return CZ_PLATFORM_HW; }

/* ------------------------------------------------------------- time */
u64 cz_time_us(void) { return now_us; }
u64 cz_time_ms(void) { return now_us / 1000; }
void cz_delay_us(u32 us) { now_us += us; }
void cz_sleep_ms(u32 ms) { now_us += (u64)ms * 1000; }
u32 sh_yields;
void cz_yield(void) { sh_yields++; }

/* ------------------------------------------------------------- heap */
void *cz_malloc(size_t n) { return malloc(n ? n : 1); }
void cz_free(void *p) { free(p); }
void *cz_calloc(size_t n, size_t sz) { return calloc(n ? n : 1, sz ? sz : 1); }
int cz_setting_get_int(const char *key, int def) { (void)key; return def; }
void *cz_memalign(size_t a, size_t n)
{
    void *p = NULL;
    if (a < sizeof(void *))
        a = sizeof(void *);
    return posix_memalign(&p, a, n ? n : 1) ? NULL : p;
}

/* ------------------------------------------------------------- logging */
int sh_warns;
char sh_last_warn[256];
void cz_log(int level, const char *tag, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (level <= CZ_LOG_WARN) {
        sh_warns++;
        snprintf(sh_last_warn, sizeof(sh_last_warn), "%s: %s", tag, buf);
    }
    if (verbose)
        printf("    [%c %s] %s\n", "EWID"[level & 3], tag, buf);
}

static char tty_buf[16384];
static size_t tty_len;
int cz_tty_printf(cz_tty_t *t, const char *fmt, ...)
{
    (void)t;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tty_buf + tty_len, sizeof(tty_buf) - tty_len, fmt, ap);
    va_end(ap);
    if (n > 0)
        tty_len = CZ_MIN(tty_len + (size_t)n, sizeof(tty_buf) - 1);
    return n;
}
const char *sh_tty(void) { return tty_buf; }
void sh_tty_clear(void) { tty_len = 0; tty_buf[0] = 0; }

/* ------------------------------------------------------------- threads */
static char thr_main, thr_worker;
cz_thread_t *const T_MAIN = (cz_thread_t *)(void *)&thr_main;
cz_thread_t *const T_WORKER = (cz_thread_t *)(void *)&thr_worker;
cz_thread_t *sh_cur;
int sh_threads_created;
bool sh_in_irq;

cz_thread_t *cz_thread_self(void) { return sh_cur ? sh_cur : T_MAIN; }
/* services/usb/acm.c shell sessions: not run, the test drives them */
cz_thread_fn sh_usbsh_fn;
void *sh_usbsh_arg;
int sh_usbsh_created;
static int usbsh_dummy;

cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack, int prio)
{
    (void)stack; (void)prio;
    if (!strcmp(name, "usbsh")) {
        CHECK(cz_thread_self() == T_WORKER, "usbsh created outside the UDC worker");
        sh_usbsh_fn = fn;
        sh_usbsh_arg = arg;
        sh_usbsh_created++;
        return (cz_thread_t *)&usbsh_dummy;
    }
    CHECK(!strcmp(name, "usb-dwc2"), "unexpected thread %s", name);
    sh_threads_created++;
    return T_WORKER;
}

/* ---------------------------------------------- host-mode role (dwc2_host.c) */
/* The board's Host/Slave switch stays on Slave here (the model's ID pin is
 * high): the device side may always take the controller. */
static int role_owner;
int dwc2_role_take(int role)
{
    if (role_owner && role_owner != role)
        return -CZ_EBUSY;
    role_owner = role;
    return 0;
}
void dwc2_role_give(int role)
{
    CHECK(role_owner == role, "role %d given back by %d", role_owner, role);
    role_owner = 0;
}
void dwc2_role_id_event(bool host_side) { CHECK(0, "ID pin event (host side %d) on Slave", host_side); }
int dwc2_switch_probe(void) { return 0; }        /* no hub: the switch is on Slave */
void dwc2_role_host_lost(void) { }                /* suspend / disconnect: the role manager probes */

/* ------------------------------------------------------------- IRQ + worker */
static cz_irq_handler_t irq_fn;
static void *irq_arg;
u32 sh_irq_calls, sh_worker_steps;
int sh_irq_registers;

int cz_irq_register(int irq, cz_irq_handler_t h, void *arg)
{
    CHECK(irq == CZ_IRQ_USB, "irq %d", irq);
    CHECK(!irq_fn, "USB IRQ registered twice");
    irq_fn = h;
    irq_arg = arg;
    sh_irq_registers++;
    return 0;
}
void cz_irq_unregister(int irq)
{
    CHECK(irq == CZ_IRQ_USB, "irq %d", irq);
    irq_fn = NULL;
}
bool sh_irq_registered(void) { return irq_fn != NULL; }

cz_irqflags_t cz_irq_save(void) { return 0; }
void cz_irq_restore(cz_irqflags_t f) { (void)f; }

static void run_worker(void)
{
    cz_thread_t *was = sh_cur;
    sh_cur = T_WORKER;
    sh_worker_steps++;
    dwc2_test_worker_step();
    sh_cur = was;
}

/* Deliver the interrupt line and run the worker until both are quiet. */
void st_pump(void)
{
    cz_sem_t *ws = dwc2_test_worker_sem();
    for (int i = 0; i < 200000; i++) {
        bool did = false;
        if (irq_fn && model_irq_line()) {
            sh_irq_calls++;
            sh_in_irq = true;
            irq_fn(CZ_IRQ_USB, irq_arg);
            sh_in_irq = false;
            CHECK(!model_irq_line(), "IRQ line still high after the handler");
            did = true;
        }
        if (ws->count > 0) {
            run_worker();
            did = true;
        }
        if (!did)
            return;
    }
    CHECK(0, "interrupts / worker never settle (storm)");
}

int cz_sem_wait(cz_sem_t *s, int timeout_ms)
{
    if (s->count > 0) {
        s->count--;
        return 0;
    }
    if (timeout_ms == 0)
        return -CZ_ETIMEDOUT;
    CHECK(cz_thread_self() != T_WORKER, "the worker blocks on a semaphore");
    st_pump();                  /* the other threads run while main sleeps */
    if (s->count > 0) {
        s->count--;
        return 0;
    }
    now_us += (u64)(timeout_ms < 0 ? 1000 : timeout_ms) * 1000;
    return -CZ_ETIMEDOUT;
}
void cz_sem_post(cz_sem_t *s) { s->count++; }

void cz_mutex_lock(cz_mutex_t *m)
{
    CHECK(!sh_in_irq, "mutex in IRQ context");
    m->depth++;
}
void cz_mutex_unlock(cz_mutex_t *m)
{
    CHECK(m->depth > 0, "unlock of an unlocked mutex");
    m->depth--;
}

/* Wait queues: main blocks -> the PC may act (sh_bg), the worker runs. */
u32 sh_wakeups;
void (*sh_bg)(void);
void cz_waitq_wake_all(cz_waitq_t *wq) { (void)wq; sh_wakeups++; }
void cz_waitq_wake_one(cz_waitq_t *wq) { (void)wq; sh_wakeups++; }
int cz_waitq_wait_until(cz_waitq_t *wq, u64 deadline_us)
{
    (void)wq;
    CHECK(cz_thread_self() == T_MAIN && !sh_in_irq, "wait queue sleep outside the app thread");
    u32 w0 = sh_wakeups;
    void (*bg)(void) = sh_bg;
    sh_bg = NULL;
    if (bg)
        bg();                   /* the PC does something while the app sleeps */
    st_pump();
    if (sh_wakeups != w0)
        return 0;
    if (deadline_us == ~0ULL) {
        printf("FATAL: app thread would sleep forever\n");
        exit(2);
    }
    if (now_us < deadline_us)
        now_us = deadline_us;
    return -CZ_ETIMEDOUT;
}

/* ------------------------------------------------------------- mailbox power */
int sh_power_on_calls, sh_power_off_calls;
int cz_mbox_set_power_state(u32 dev, bool on, bool wait)
{
    (void)wait;
    CHECK(dev == CZ_PWR_USB, "power domain %u", dev);
    CHECK(cz_thread_self() == T_MAIN || cz_thread_self() == T_WORKER, "mailbox call context");
    if (on) {
        sh_power_on_calls++;
        if (!M.powered)
            model_power_on();
    } else {
        sh_power_off_calls++;
        M.powered = false;
    }
    return 0;
}

/* ------------------------------------------------------------- identity */
int cz_sd_info(cz_sd_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->present = true;
    out->manufacturer = 0x1B;
    out->oem[0] = 'S';
    out->oem[1] = 'M';
    out->serial = 0x12345678;
    out->year = 2024;
    out->month = 7;
    return 0;
}
int cz_mbox_get_board_serial(u64 *serial) { *serial = 0x00000000CAFE0042ull; return 0; }

/* ------------------------------------------------------------- block devices */
static cz_blockdev_t *devs[4];
int cz_blockdev_register(cz_blockdev_t *d)
{
    for (int i = 0; i < 4; i++)
        if (!devs[i]) {
            devs[i] = d;
            return 0;
        }
    return -CZ_ENOSPC;
}
cz_blockdev_t *cz_blockdev_find(const char *name)
{
    for (int i = 0; i < 4; i++)
        if (devs[i] && !strcmp(devs[i]->name, name))
            return devs[i];
    return NULL;
}

/* ------------------------------------------------------------- VFS (/sd) */
static bool sd_mounted;
static char sd_src[16];
int sh_mounts, sh_umounts, sh_vfs_syncs;
int cz_mount(const char *mp, const char *dev)
{
    cz_msc_info_t mi;
    cz_usb_msc_info(&mi);
    CHECK(!strcmp(mp, "/sd"), "mount %s", mp);
    CHECK(mi.state == CZ_MSC_OFF, "/sd mounted while the card is exported (state %d)", mi.state);
    if (sd_mounted)
        return -CZ_EBUSY;
    sd_mounted = true;
    snprintf(sd_src, sizeof(sd_src), "%s", dev);
    sh_mounts++;
    return 0;
}
bool cz_is_mounted(const char *mp) { return !strcmp(mp, "/sd") && sd_mounted; }
int cz_umount(const char *mp)
{
    if (strcmp(mp, "/sd") || !sd_mounted)
        return -CZ_EINVAL;
    sd_mounted = false;
    sh_umounts++;
    return 0;
}
int cz_mount_get(int idx, cz_mount_info_t *out)
{
    if (idx != 0 || !sd_mounted)
        return -CZ_ENOENT;
    memset(out, 0, sizeof(*out));
    snprintf(out->mountpoint, sizeof(out->mountpoint), "/sd");
    snprintf(out->source, sizeof(out->source), "%s", sd_src);
    snprintf(out->fstype, sizeof(out->fstype), "fat32");
    return 0;
}
int cz_vfs_sync_all(void) { sh_vfs_syncs++; return 0; }
void sh_set_sd_mounted(bool on, const char *src)
{
    sd_mounted = on;
    snprintf(sd_src, sizeof(sd_src), "%s", src ? src : "");
}
const char *sh_sd_source(void) { return sd_mounted ? sd_src : NULL; }
