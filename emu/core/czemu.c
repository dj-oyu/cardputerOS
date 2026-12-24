/* czemu core: shared RAM file, PV header, QEMU supervision, service thread,
 * input/power/console/audio helpers.  See emu/include/czemu.h. */
#define _DARWIN_C_SOURCE 1
#define _GNU_SOURCE 1
#include "internal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define RAM_SIZE (512ull * 1024 * 1024)

/* ------------------------------------------------------------------------ */
uint64_t czemu_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

int64_t czemu_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

void czemu_logf(czemu_t *e, const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (e && e->cfg.log)
        e->cfg.log(e->cfg.opaque, line);
    else
        fprintf(stderr, "[czemu] %s\n", line);
}

static char *dupstr(const char *s) { return s ? strdup(s) : NULL; }

void czemu_config_init(czemu_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->restart_on_reboot = 1;
    c->attach_offset = CZPV_PHYS_BASE;
    c->services = CZEMU_SVC_ALL;
    c->battery_pct = 80;
    c->ssh_fwd_port = 2222;
    c->fw_wdog_ms = 15000;
    c->fw_panic_reset_ms = 1500;
}

czemu_t *czemu_new(const czemu_config_t *cfg)
{
    czemu_t *e = calloc(1, sizeof(*e));
    if (!e)
        return NULL;
    e->cfg = *cfg;
    e->cfg.qemu = e->s_qemu = dupstr(cfg->qemu);
    e->cfg.kernel = e->s_kernel = dupstr(cfg->kernel);
    e->cfg.sd = e->s_sd = dupstr(cfg->sd);
    e->cfg.shm_path = e->s_shm = dupstr(cfg->shm_path);
    e->cfg.attach_path = e->s_attach = dupstr(cfg->attach_path);
    e->cfg.hostfwd = e->s_hostfwd = dupstr(cfg->hostfwd);
    e->cfg.serial_log = e->s_serial_log = dupstr(cfg->serial_log);
    e->cfg.fw_tool = e->s_fw_tool = dupstr(cfg->fw_tool);
    e->cfg.python = e->s_python = dupstr(cfg->python);
    if (e->cfg.fw_wdog_ms <= 0)
        e->cfg.fw_wdog_ms = 15000;
    if (e->cfg.fw_panic_reset_ms <= 0)
        e->cfg.fw_panic_reset_ms = 1500;
    int n = 0;
    if (cfg->qemu_extra)
        while (cfg->qemu_extra[n])
            n++;
    e->qemu_extra = calloc((size_t)n + 1, sizeof(char *));
    for (int i = 0; i < n; i++)
        e->qemu_extra[i] = strdup(cfg->qemu_extra[i]);
    e->cfg.qemu_extra = (const char *const *)e->qemu_extra;
    e->attach = cfg->attach_path != NULL;
    e->shm_fd = -1;
    e->qemu_pid = -1;
    e->qemu_in = -1;
    e->serial_log_fd = -1;
    pthread_mutex_init(&e->serial_lock, NULL);
    pthread_mutex_init(&e->input_lock, NULL);
    return e;
}

volatile uint8_t *czemu_pv(czemu_t *e) { return e->pv; }
int czemu_status(czemu_t *e) { return e->status; }
const char *czemu_error(czemu_t *e) { return e->error; }
const char *czemu_shm_path(czemu_t *e) { return e->shm_path; }
int czemu_qemu_pid(czemu_t *e) { return (int)e->qemu_pid; }
unsigned czemu_boot_count(czemu_t *e) { return e->boot_count; }
const char *czemu_registry_file(czemu_t *e) { return e->reg_path; }
int czemu_fw_active(czemu_t *e) { return e->fw; }
int czemu_fw_trial(czemu_t *e) { return e->fw && e->fw_trial; }
const char *czemu_fw_kernel(czemu_t *e) { return e->fw ? e->fw_kernel_name : ""; }

static void set_error(czemu_t *e, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void set_error(czemu_t *e, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->error, sizeof(e->error), fmt, ap);
    va_end(ap);
    czemu_logf(e, "error: %s", e->error);
}

/* ------------------------------------------------------------------------ */
/* PV window initialisation (host-owned fields)                              */

#define HDR(e)   ((volatile struct czpv_header *)((e)->pv + CZPV_OFF_HEADER))
#define POWER(e) ((volatile struct czpv_power *)((e)->pv + CZPV_OFF_POWER))
#define INPUT(e) ((volatile struct czpv_input *)((e)->pv + CZPV_OFF_INPUT))
#define AUDIO(e) ((volatile struct czpv_audio *)((e)->pv + CZPV_OFF_AUDIO))
#define NET(e)   ((volatile struct czpv_net *)((e)->pv + CZPV_OFF_NET))
#define BT(e)    ((volatile struct czpv_bt *)((e)->pv + CZPV_OFF_BT))
#define CON(e)   ((volatile struct czpv_console *)((e)->pv + CZPV_OFF_CONSOLE))
#define USB(e)   ((volatile struct czpv_usb *)((e)->pv + CZPV_OFF_USB))

static uint32_t host_features(czemu_t *e)
{
    uint32_t f = CZPV_F_DISPLAY | CZPV_F_INPUT | CZPV_F_AUDIO | CZPV_F_POWER | CZPV_F_CONSOLE;
    if (e->cfg.services & CZEMU_SVC_NET)
        f |= CZPV_F_NET;
    if (e->cfg.services & CZEMU_SVC_WIFI)
        f |= CZPV_F_WIFI;
    if (e->cfg.services & CZEMU_SVC_BT)
        f |= CZPV_F_BT;
    if (!e->attach && (e->cfg.services & CZEMU_SVC_USB))
        f |= CZPV_F_USB;
    if (e->fw)
        f |= CZPV_F_FIRMWARE;
    if (!e->attach && (e->cfg.services & CZEMU_SVC_SENSORS))
        f |= CZPV_F_IR;
    if (e->sensors)
        f |= CZPV_F_IMU | CZPV_F_CAMERA;
    return f;
}

static void write_time(czemu_t *e)
{
    __atomic_store_n((volatile uint64_t *)&HDR(e)->host_unix_time, (uint64_t)time(NULL), __ATOMIC_RELEASE);
}

void czemu_set_battery(czemu_t *e, int pct, int charging)
{
    if (pct < 0)
        pct = 0;
    if (pct > 100)
        pct = 100;
    e->cfg.battery_pct = pct;
    e->cfg.charging = charging;
    if (!e->pv)
        return;
    WR32(&POWER(e)->battery_pct, pct);
    WR32(&POWER(e)->battery_mv, 3300 + pct * 9 + (charging ? 100 : 0));
    WR32(&POWER(e)->charging, charging ? 1 : 0);
}

/* Fields the host owns that are not service specific.  In launch mode the
 * whole control area is cleared first (fresh boot). */
static void pv_host_init(czemu_t *e, int clear)
{
    volatile struct czpv_header *h = HDR(e);
    if (clear)
        memset((void *)e->pv, 0, CZPV_OFF_FB);
    if (!e->attach) {
        WR32(&h->version, CZPV_VERSION);
        WR32(&h->host_features, host_features(e));
        write_time(e);
        czemu_set_battery(e, e->cfg.battery_pct, e->cfg.charging);
        WR32(&AUDIO(e)->headphones, e->cfg.headphones ? 1 : 0);
        CZEMU_BARRIER();
        WR32(&h->magic, CZPV_MAGIC);
    } else {
        /* attach: the launcher wrote the header; add our feature bits */
        __atomic_fetch_or((volatile uint32_t *)&h->host_features, host_features(e) &
                          (CZPV_F_NET | CZPV_F_WIFI | CZPV_F_BT), __ATOMIC_SEQ_CST);
    }
    /* ring geometry (host initialises; guests may rely on it) */
    volatile struct czpv_net *n = NET(e);
    if (!n->rx.slots) {
        WR32(&n->rx.slots, CZPV_NET_SLOTS);
        WR32(&n->rx.slot_size, CZPV_NET_SLOT_SIZE);
    }
    if (!n->tx.slots) {
        WR32(&n->tx.slots, CZPV_NET_SLOTS);
        WR32(&n->tx.slot_size, CZPV_NET_SLOT_SIZE);
    }
    volatile struct czpv_bt *b = BT(e);
    if (!b->h2g.size)
        WR32(&b->h2g.size, CZPV_BT_RING_BYTES);
    if (!b->g2h.size)
        WR32(&b->g2h.size, CZPV_BT_RING_BYTES);
    volatile struct czpv_console *c = CON(e);
    if (!c->h2g.size)
        WR32(&c->h2g.size, CZPV_CON_RING_BYTES);
    if (!c->g2h.size)
        WR32(&c->g2h.size, CZPV_CON_RING_BYTES);
    /* USB device port: the host ("PC", tools/emu/usbhost.py) attaches later;
     * vbus stays 0 (no cable) until it connects */
    if (!e->attach && (e->cfg.services & CZEMU_SVC_USB)) {
        volatile struct czpv_usb *u = USB(e);
        if (!u->h2g.size)
            WR32(&u->h2g.size, CZPV_USB_RING_BYTES);
        if (!u->g2h.size)
            WR32(&u->g2h.size, CZPV_USB_RING_BYTES);
    }
}

/* ------------------------------------------------------------------------ */
/* shared memory                                                             */

static int map_shm(czemu_t *e)
{
    if (e->attach) {
        snprintf(e->shm_path, sizeof(e->shm_path), "%s", e->cfg.attach_path);
        e->shm_fd = open(e->shm_path, O_RDWR);
        if (e->shm_fd < 0) {
            set_error(e, "open %s: %s", e->shm_path, strerror(errno));
            return -1;
        }
        struct stat st;
        if (fstat(e->shm_fd, &st) == 0 && (uint64_t)st.st_size < e->cfg.attach_offset + CZPV_SIZE) {
            set_error(e, "%s is too small (%lld bytes) for the PV window", e->shm_path,
                      (long long)st.st_size);
            return -1;
        }
        e->map = mmap(NULL, CZPV_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, e->shm_fd,
                      (off_t)e->cfg.attach_offset);
    } else {
        if (e->cfg.shm_path) {
            snprintf(e->shm_path, sizeof(e->shm_path), "%s", e->cfg.shm_path);
        } else {
            const char *tmp = getenv("TMPDIR");
            snprintf(e->tmpdir, sizeof(e->tmpdir), "%s/czemu-XXXXXX", tmp && *tmp ? tmp : "/tmp");
            /* collapse "//" from TMPDIR ending in '/' */
            for (char *p = strstr(e->tmpdir, "//"); p; p = strstr(e->tmpdir, "//"))
                memmove(p, p + 1, strlen(p));
            if (!mkdtemp(e->tmpdir)) {
                set_error(e, "mkdtemp: %s", strerror(errno));
                return -1;
            }
            snprintf(e->shm_path, sizeof(e->shm_path), "%s/ram.shm", e->tmpdir);
            e->own_shm = 1;
        }
        e->shm_fd = open(e->shm_path, O_RDWR | O_CREAT, 0600);
        if (e->shm_fd < 0) {
            set_error(e, "create %s: %s", e->shm_path, strerror(errno));
            return -1;
        }
        if (ftruncate(e->shm_fd, (off_t)RAM_SIZE) != 0) {   /* sparse */
            set_error(e, "ftruncate %s: %s", e->shm_path, strerror(errno));
            return -1;
        }
        e->map = mmap(NULL, CZPV_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, e->shm_fd,
                      (off_t)CZPV_PHYS_BASE);
    }
    if (e->map == MAP_FAILED) {
        e->map = NULL;
        set_error(e, "mmap %s: %s", e->shm_path, strerror(errno));
        return -1;
    }
    e->map_len = CZPV_SIZE;
    e->pv = e->map;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* QEMU                                                                      */

/* $PATH plus the Homebrew prefixes: an emulator started from Finder has a minimal PATH */
#define EXTRA_PATH "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin"

static int find_exe(const char *name, char *out, size_t cap)
{
    if (strchr(name, '/')) {
        snprintf(out, cap, "%s", name);
        return access(out, X_OK) == 0 ? 0 : -1;
    }
    char paths[4096];
    const char *p = getenv("PATH");
    snprintf(paths, sizeof(paths), "%s:" EXTRA_PATH, p ? p : "");
    for (char *save = NULL, *dir = strtok_r(paths, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        if (!*dir)
            continue;
        snprintf(out, cap, "%s/%s", dir, name);
        if (access(out, X_OK) == 0)
            return 0;
    }
    snprintf(out, cap, "%s", name);
    return -1;
}

static int find_qemu(czemu_t *e)
{
    return find_exe(e->cfg.qemu ? e->cfg.qemu : "qemu-system-aarch64", e->qemu_bin, sizeof(e->qemu_bin));
}

/* QEMU option values: ',' must be doubled */
static void qemu_escape(char *dst, size_t cap, const char *src)
{
    size_t o = 0;
    for (; *src && o + 2 < cap; src++) {
        if (*src == ',')
            dst[o++] = ',';
        dst[o++] = *src;
    }
    dst[o] = 0;
}

struct reader_arg {
    czemu_t *e;
    int fd;
};

static void *reader_thread(void *arg)
{
    struct reader_arg *ra = arg;
    czemu_t *e = ra->e;
    int fd = ra->fd;
    free(ra);
    char buf[4096];
    size_t ll = 0;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        if (e->cfg.serial_out)
            e->cfg.serial_out(e->cfg.opaque, buf, (size_t)n);
        else {
            fwrite(buf, 1, (size_t)n, stdout);
            fflush(stdout);
        }
        if (e->serial_log_fd >= 0) {
            ssize_t w = write(e->serial_log_fd, buf, (size_t)n);
            (void)w;
        }
        /* remember the last non-empty line (error reporting) */
        for (ssize_t i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n' || c == '\r') {
                if (ll)
                    e->lasterr[ll] = 0;
                ll = 0;
            } else if (ll + 1 < sizeof(e->lasterr)) {
                e->lasterr[ll++] = c;
                e->lasterr[ll] = 0;
            }
        }
    }
    close(fd);
    return NULL;
}

/* Kills QEMU if our process dies without cleaning up (SIGKILL, crash). */
static void spawn_watchdog(czemu_t *e)
{
    char ppid[32], qpid[32];
    snprintf(ppid, sizeof(ppid), "%d", (int)getpid());
    snprintf(qpid, sizeof(qpid), "%d", (int)e->qemu_pid);
    char *argv[] = {"/bin/sh", "-c",
                    "while kill -0 $1 2>/dev/null && kill -0 $2 2>/dev/null; do sleep 1; done; "
                    "kill -0 $1 2>/dev/null || kill $2 2>/dev/null",
                    "czemu-watchdog", ppid, qpid, NULL};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
#endif
    pid_t pid;
    if (posix_spawn(&pid, "/bin/sh", &fa, &at, argv, environ) != 0)
        pid = -1;
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    (void)pid;   /* reaped by the SIGCHLD default (we never wait for it) */
}

static int spawn_qemu(czemu_t *e)
{
    if (find_qemu(e) != 0) {
        set_error(e, "QEMU not found (%s). Install it (brew install qemu) or set CZ_QEMU.", e->qemu_bin);
        return -1;
    }
    const char *kernel = e->fw ? e->fw_kernel_path : e->cfg.kernel;
    if (!kernel || access(kernel, R_OK) != 0) {
        set_error(e, "kernel image not found: %s", kernel ? kernel : "(none)");
        return -1;
    }
    char mem[1400], esc[1200], kern[1200], drive[1400];
    qemu_escape(esc, sizeof(esc), e->shm_path);
    snprintf(mem, sizeof(mem), "memory-backend-file,id=ram0,size=512M,mem-path=%s,share=on", esc);
    snprintf(kern, sizeof(kern), "%s", kernel);
    const char *argv[64];
    int a = 0;
    argv[a++] = e->qemu_bin;
    argv[a++] = "-M";
    argv[a++] = "raspi3ap,memory-backend=ram0";
    argv[a++] = "-object";
    argv[a++] = mem;
    argv[a++] = "-kernel";
    argv[a++] = kern;
    if (e->cfg.sd && *e->cfg.sd) {
        if (access(e->cfg.sd, R_OK) == 0) {
            qemu_escape(esc, sizeof(esc), e->cfg.sd);
            snprintf(drive, sizeof(drive), "if=sd,format=raw,file=%s", esc);
            argv[a++] = "-drive";
            argv[a++] = drive;
        } else {
            czemu_logf(e, "SD image %s not found, booting without SD card", e->cfg.sd);
        }
    }
    argv[a++] = "-display";
    argv[a++] = "none";
    argv[a++] = "-monitor";
    argv[a++] = "none";
    argv[a++] = "-serial";
    argv[a++] = "stdio";
    argv[a++] = "-serial";
    argv[a++] = "null";
    argv[a++] = "-no-reboot";   /* guest reset -> QEMU exits -> we re-init PV and relaunch */
    for (int i = 0; e->qemu_extra && e->qemu_extra[i] && a < 62; i++)
        argv[a++] = e->qemu_extra[i];
    argv[a] = NULL;

    int in[2], out[2];
    if (pipe(in) != 0 || pipe(out) != 0) {
        set_error(e, "pipe: %s", strerror(errno));
        return -1;
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in[0], 0);
    posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    posix_spawn_file_actions_adddup2(&fa, out[1], 2);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    short flags = POSIX_SPAWN_SETPGROUP;   /* ^C in the terminal goes to us, not QEMU */
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
    posix_spawnattr_setflags(&at, flags);
    posix_spawnattr_setpgroup(&at, 0);
    pid_t pid;
    int rc = posix_spawn(&pid, e->qemu_bin, &fa, &at, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(in[0]);
    close(out[1]);
    if (rc != 0) {
        close(in[1]);
        close(out[0]);
        set_error(e, "spawn %s: %s", e->qemu_bin, strerror(rc));
        return -1;
    }
    fcntl(in[1], F_SETFD, FD_CLOEXEC);
    fcntl(out[0], F_SETFD, FD_CLOEXEC);
    pthread_mutex_lock(&e->serial_lock);
    e->qemu_pid = pid;
    e->qemu_in = in[1];
    pthread_mutex_unlock(&e->serial_lock);
    e->qemu_started_ms = czemu_now_ms();
    e->boot_count++;
    e->lasterr[0] = 0;
    struct reader_arg *ra = malloc(sizeof(*ra));
    ra->e = e;
    ra->fd = out[0];
    pthread_t t;
    pthread_create(&t, NULL, reader_thread, ra);
    pthread_detach(t);
    spawn_watchdog(e);
    if (e->cfg.verbose) {
        char cmd[2048] = "";
        for (int i = 0; argv[i]; i++) {
            strncat(cmd, argv[i], sizeof(cmd) - strlen(cmd) - 2);
            strncat(cmd, " ", sizeof(cmd) - strlen(cmd) - 1);
        }
        czemu_logf(e, "%s", cmd);
    }
    if (e->fw)
        czemu_logf(e, "QEMU started (pid %d, boot #%u, firmware: %s from the SD card%s, sd %s)", (int)pid,
                   e->boot_count, e->fw_kernel_name, e->fw_trial ? ", tryboot" : "", e->cfg.sd);
    else
        czemu_logf(e, "QEMU started (pid %d, boot #%u, kernel %s%s%s)", (int)pid, e->boot_count,
                   e->cfg.kernel, e->cfg.sd ? ", sd " : "", e->cfg.sd ? e->cfg.sd : "");
    return 0;
}

/* returns exit status or -1 if still running / not started */
static int reap_qemu(czemu_t *e, int block)
{
    if (e->qemu_pid <= 0)
        return -1;
    int st = 0;
    pid_t r = waitpid(e->qemu_pid, &st, block ? 0 : WNOHANG);
    if (r == 0 || (r < 0 && errno == EINTR))
        return -1;
    pthread_mutex_lock(&e->serial_lock);
    e->qemu_pid = -1;
    if (e->qemu_in >= 0)
        close(e->qemu_in);
    e->qemu_in = -1;
    pthread_mutex_unlock(&e->serial_lock);
    if (r < 0)
        return 0;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static void kill_qemu(czemu_t *e)
{
    if (e->qemu_pid <= 0)
        return;
    kill(e->qemu_pid, SIGTERM);
    for (int i = 0; i < 100; i++) {
        if (reap_qemu(e, 0) >= 0)
            return;
        usleep(20000);
    }
    if (e->qemu_pid > 0) {
        kill(e->qemu_pid, SIGKILL);
        reap_qemu(e, 1);
    }
}

static void services_reset(czemu_t *e)
{
    if (e->net)
        czemu_net_reset(e->net);
    if (e->wifi)
        czemu_wifi_reset(e->wifi, e->cfg.net_link_up);
    else if (e->cfg.net_link_up)
        WR32(&NET(e)->link_up, 1);
    if (e->bt)
        czemu_bt_reset(e->bt);
    if (e->sensors)
        czemu_sensors_reset(e->sensors);
    memset(&e->ir, 0, sizeof(e->ir));
}

/* ------------------------------------------------------------------------ */
/* boot firmware emulation (tools/emu/czfw.py select)                        */

/* firmware log line: into the serial stream (like czrun's log) and the serial log */
static void fw_say(czemu_t *e, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void fw_say(czemu_t *e, const char *fmt, ...)
{
    char line[600];
    int n = snprintf(line, sizeof(line), "[czfw] ");
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, ap);
    va_end(ap);
    strcat(line, "\n");
    size_t len = strlen(line);
    if (e->cfg.serial_out)
        e->cfg.serial_out(e->cfg.opaque, line, len);
    else {
        fwrite(line, 1, len, stdout);
        fflush(stdout);
    }
    if (e->serial_log_fd >= 0) {
        ssize_t w = write(e->serial_log_fd, line, len);
        (void)w;
    }
}

/* environment for czfw.py: PATH extended so python3 and mtools are found */
static char **child_env(void)
{
    int n = 0;
    while (environ[n])
        n++;
    char **env = calloc((size_t)n + 2, sizeof(char *));
    if (!env)
        return NULL;
    int o = 0, have = 0;
    for (int i = 0; i < n; i++) {
        if (!strncmp(environ[i], "PATH=", 5)) {
            size_t l = strlen(environ[i]) + sizeof(EXTRA_PATH) + 2;
            env[o] = malloc(l);
            if (env[o])
                snprintf(env[o++], l, "%s:%s", environ[i], EXTRA_PATH);
            have = 1;
        } else {
            env[o++] = strdup(environ[i]);
        }
    }
    if (!have)
        env[o++] = strdup("PATH=" EXTRA_PATH);
    env[o] = NULL;
    return env;
}

static void free_env(char **env)
{
    for (int i = 0; env && env[i]; i++)
        free(env[i]);
    free(env);
}

/* The firmware's boot decision for the next QEMU start.  `why` = reset reason
 * (NULL for the first boot).  0 ok, -1 error (set_error). */
static int fw_select(czemu_t *e, const char *why)
{
    uint32_t flags = RD32(&HDR(e)->reboot_flags);
    WR32(&HDR(e)->reboot_flags, 0);              /* one-shot: the firmware clears it */
    int tryboot = (flags & CZPV_REBOOT_F_TRYBOOT) != 0;
    if (tryboot && e->cfg.fw_no_tryboot) {
        fw_say(e, "tryboot flag set but ignored (--fw-no-tryboot)");
        tryboot = 0;
    }
    if (why)
        fw_say(e, "reset (%s)", why);
    char py[1024], bootno[16];
    if (find_exe(e->cfg.python ? e->cfg.python : "python3", py, sizeof(py)) != 0) {
        set_error(e, "boot firmware emulation: %s not found", py);
        return -1;
    }
    snprintf(bootno, sizeof(bootno), "%u", e->boot_count + 1);
    const char *argv[16];
    int a = 0;
    argv[a++] = py;
    argv[a++] = e->cfg.fw_tool;
    argv[a++] = "select";
    argv[a++] = "--sd";
    argv[a++] = e->cfg.sd;
    argv[a++] = "--out";
    argv[a++] = e->fw_kernel_path;
    argv[a++] = "--boot";
    argv[a++] = bootno;
    if (tryboot)
        argv[a++] = "--tryboot";
    argv[a] = NULL;

    int out[2];
    if (pipe(out) != 0) {
        set_error(e, "pipe: %s", strerror(errno));
        return -1;
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    posix_spawn_file_actions_adddup2(&fa, out[1], 2);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
#endif
    char **env = child_env();
    pid_t pid;
    int rc = posix_spawn(&pid, py, &fa, &at, (char *const *)argv, env ? env : environ);
    free_env(env);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(out[1]);
    if (rc != 0) {
        close(out[0]);
        set_error(e, "boot firmware emulation: cannot run %s: %s", py, strerror(rc));
        return -1;
    }
    /* forward its log lines, parse "selected: config=.. kernel=.. tryboot=N files=.." */
    char buf[4096], line[512] = "", last[512] = "";
    size_t ll = 0;
    int got = 0, trial = 0;
    char kname[128] = "";
    uint64_t t0 = czemu_now_ms();
    for (;;) {
        struct pollfd pf = {.fd = out[0], .events = POLLIN};
        int pr = poll(&pf, 1, 500);
        if (pr < 0 && errno == EINTR)
            continue;
        if (pr == 0) {
            if (czemu_now_ms() - t0 > 60000) {
                kill(pid, SIGKILL);
                break;
            }
            continue;
        }
        ssize_t n = read(out[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] != '\n' && ll + 1 < sizeof(line)) {
                line[ll++] = buf[i];
                continue;
            }
            if (buf[i] != '\n')
                continue;
            line[ll] = 0;
            ll = 0;
            if (!strncmp(line, "selected: ", 10)) {
                const char *k = strstr(line, " kernel="), *t = strstr(line, " tryboot=");
                if (k && t) {
                    snprintf(kname, sizeof(kname), "%.*s", (int)strcspn(k + 8, " "), k + 8);
                    trial = t[9] == '1';
                    got = 1;
                }
            } else if (line[0]) {
                fw_say(e, "%s", line);
                snprintf(last, sizeof(last), "%s", line);
            }
        }
    }
    close(out[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    int ex = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    if (ex != 0 || !got) {
        set_error(e, "boot firmware: %s", last[0] ? last : "tools/emu/czfw.py select failed");
        return -1;
    }
    snprintf(e->fw_kernel_name, sizeof(e->fw_kernel_name), "%s", kname);
    e->fw_trial = trial;
    return 0;
}

static int boot(czemu_t *e, const char *why)
{
    if (e->fw && fw_select(e, why) != 0) {
        e->status = CZEMU_FAILED;
        return -1;
    }
    pv_host_init(e, 1);
    services_reset(e);
    e->last_guest_state = 0;
    e->state_since_ms = czemu_now_ms();
    e->panic_reported = 0;
    e->fw_panic_ms = 0;
    e->fw_hb = RD32(&HDR(e)->guest_heartbeat);
    e->fw_hb_ms = e->state_since_ms;
    if (spawn_qemu(e) != 0) {
        e->status = CZEMU_FAILED;
        return -1;
    }
    e->status = CZEMU_RUNNING;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* service thread                                                            */

static void console_poll(czemu_t *e)
{
    volatile struct czpv_console *c = CON(e);
    uint8_t buf[512];
    size_t n;
    while ((n = czemu_byte_ring_read(&c->g2h, e->pv + CZPV_OFF_CON_G2H, buf, sizeof(buf))) > 0) {
        for (size_t i = 0; i < n; i++) {
            char ch = (char)buf[i];
            if (ch == '\n' || e->con_len + 1 >= sizeof(e->con_line)) {
                e->con_line[e->con_len] = 0;
                if (e->cfg.console_log)
                    czemu_logf(e, "console: %s", e->con_line);
                e->con_len = 0;
            } else if (ch != '\r') {
                e->con_line[e->con_len++] = ch;
            }
        }
    }
}

static const char *state_name(uint32_t s)
{
    static const char *n[] = {"boot", "running", "idle", "sleep", "poweroff", "reboot", "panic"};
    return s < 7 ? n[s] : "?";
}

static void supervise(czemu_t *e, uint64_t now)
{
    if (e->restart_req) {
        e->restart_req = 0;
        czemu_logf(e, "restarting guest");
        kill_qemu(e);
        boot(e, "hard reset");
        return;
    }
    if (e->status != CZEMU_RUNNING)
        return;
    uint32_t st = RD32(&HDR(e)->guest_state);
    if (st != e->last_guest_state) {
        if (st >= CZPV_STATE_POWEROFF || e->cfg.verbose)
            czemu_logf(e, "guest state: %s", state_name(st));
        e->last_guest_state = st;
        e->state_since_ms = now;
    }
    int ex = reap_qemu(e, 0);
    if (ex >= 0) {
        uint64_t ran = now - e->qemu_started_ms;
        if (st == CZPV_STATE_POWEROFF) {
            czemu_logf(e, "guest powered off");
            e->status = CZEMU_POWEROFF;
        } else if (e->cfg.restart_on_reboot &&
                   (st == CZPV_STATE_REBOOT || (ex == 0 && ran > 1500))) {
            czemu_logf(e, "guest reset (QEMU exit %d) -> rebooting", ex);
            boot(e, "guest reboot");
        } else if (ex == 0 && st != CZPV_STATE_REBOOT) {
            czemu_logf(e, "QEMU exited");
            e->status = CZEMU_STOPPED;
        } else {
            set_error(e, "QEMU exited with status %d%s%s", ex, e->lasterr[0] ? ": " : "", e->lasterr);
            e->status = CZEMU_FAILED;
        }
        return;
    }
    /* firmware emulation: the hardware watchdog armed by a trial (tryboot)
     * boot.  QEMU's PM watchdog resets at once, so the kernel does not arm it
     * in the emulator; like tools/emu/czfw.py, a panic or a stalled PV
     * heartbeat during the trial boot is that watchdog reset. */
    if (e->fw && e->fw_trial) {
        if (st == CZPV_STATE_PANIC) {
            if (!e->fw_panic_ms) {
                e->fw_panic_ms = now ? now : 1;
                fw_say(e, "trial boot crashed: watchdog reset in %g s", e->cfg.fw_panic_reset_ms / 1000.0);
            } else if (now - e->fw_panic_ms >= (uint64_t)e->cfg.fw_panic_reset_ms) {
                kill_qemu(e);
                boot(e, "watchdog: trial boot crashed");
                return;
            }
        }
        uint32_t hb = RD32(&HDR(e)->guest_heartbeat);
        if (hb != e->fw_hb) {
            e->fw_hb = hb;
            e->fw_hb_ms = now;
        } else if (st != CZPV_STATE_PANIC && now - e->fw_hb_ms > (uint64_t)e->cfg.fw_wdog_ms) {
            fw_say(e, "trial boot hung for %g s: watchdog reset", e->cfg.fw_wdog_ms / 1000.0);
            kill_qemu(e);
            boot(e, "watchdog: trial boot hung");
            return;
        }
    }
    if (st == CZPV_STATE_POWEROFF && now - e->state_since_ms > 500) {
        czemu_logf(e, "guest powered off");
        kill_qemu(e);
        e->status = CZEMU_POWEROFF;
    } else if (st == CZPV_STATE_REBOOT && now - e->state_since_ms > 3000) {
        czemu_logf(e, "guest requested reboot but did not reset; restarting QEMU");
        kill_qemu(e);
        if (e->cfg.restart_on_reboot)
            boot(e, "guest reboot");
        else
            e->status = CZEMU_STOPPED;
    } else if (st == CZPV_STATE_PANIC && !e->panic_reported && !(e->fw && e->fw_trial)) {
        e->panic_reported = 1;
        czemu_logf(e, "guest PANIC (see serial log); press reset to restart");
    }
}

static void *service_thread(void *arg)
{
    czemu_t *e = arg;
#ifdef __APPLE__
    pthread_setname_np("czemu-services");
#endif
    while (!e->stop) {
        uint64_t now = czemu_now_ms();
        if (!e->attach) {
            if ((e->cfg.services & CZEMU_SVC_TIME) && now - e->last_time_ms >= 500) {
                write_time(e);
                e->last_time_ms = now;
            }
            supervise(e, now);
        }
        if (e->wifi)
            czemu_wifi_poll(e->wifi, now);
        if (e->bt)
            czemu_bt_poll(e->bt, now);
        if (e->sensors)
            czemu_sensors_poll(e->sensors, now);
        if (!e->attach && (e->cfg.services & CZEMU_SVC_SENSORS) && czemu_ir_poll(&e->ir, e->pv, now)) {
            volatile struct czpv_ir *ir = (volatile struct czpv_ir *)(e->pv + CZPV_OFF_IR);
            czemu_logf(e, "ir: guest sent %u durations at %u Hz", RD32(&ir->tx_count), RD32(&ir->tx_hz));
        }
        if (e->cfg.services & CZEMU_SVC_CONSOLE)
            console_poll(e);
        if (e->net)
            czemu_net_poll(e->net, 3);
        else
            usleep(3000);
    }
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* instance registry: $TMPDIR/czemu-instances/<pid>-<n>.info                 */

static void registry_write(czemu_t *e)
{
    static unsigned counter;
    if (e->attach || e->cfg.no_registry)
        return;
    const char *tmp = getenv("TMPDIR");
    char dir[1024], tpath[1200];
    snprintf(dir, sizeof(dir), "%s/czemu-instances", tmp && *tmp ? tmp : "/tmp");
    for (char *p = strstr(dir, "//"); p; p = strstr(dir, "//"))
        memmove(p, p + 1, strlen(p));
    if (mkdir(dir, 0700) != 0 && errno != EEXIST)
        return;
    snprintf(e->reg_path, sizeof(e->reg_path), "%s/%d-%u.info", dir, (int)getpid(),
             __atomic_add_fetch(&counter, 1, __ATOMIC_SEQ_CST));
    snprintf(tpath, sizeof(tpath), "%s.tmp", e->reg_path);
    FILE *f = fopen(tpath, "w");
    if (!f) {
        e->reg_path[0] = 0;
        return;
    }
    fprintf(f, "pid=%d\nshm=%s\noffset=0x%x\nsd=%s\nkernel=%s\nfirmware=%d\nusb=%d\nstarted=%lld\n",
            (int)getpid(), e->shm_path, CZPV_PHYS_BASE, e->cfg.sd ? e->cfg.sd : "",
            e->cfg.kernel ? e->cfg.kernel : "", e->fw, (e->cfg.services & CZEMU_SVC_USB) ? 1 : 0,
            (long long)time(NULL));
    fclose(f);
    if (rename(tpath, e->reg_path) != 0) {
        unlink(tpath);
        e->reg_path[0] = 0;
    }
}

static void fw_setup(czemu_t *e)
{
    if (!e->cfg.firmware || e->attach)
        return;
    if (!e->cfg.sd || !*e->cfg.sd || access(e->cfg.sd, R_OK | W_OK) != 0) {
        czemu_logf(e, "firmware emulation needs an SD card image: booting %s directly",
                   e->cfg.kernel ? e->cfg.kernel : "(no kernel)");
        return;
    }
    if (!e->cfg.fw_tool || access(e->cfg.fw_tool, R_OK) != 0) {
        czemu_logf(e, "firmware emulation: %s not found: booting the kernel directly",
                   e->cfg.fw_tool ? e->cfg.fw_tool : "tools/emu/czfw.py");
        return;
    }
    if (e->own_shm)
        snprintf(e->fw_kernel_path, sizeof(e->fw_kernel_path), "%s/fw-kernel.img", e->tmpdir);
    else
        snprintf(e->fw_kernel_path, sizeof(e->fw_kernel_path), "%s.fw-kernel.img", e->shm_path);
    e->fw = 1;
    czemu_logf(e, "boot firmware emulation on: the kernel comes from %s (config.txt / os.txt, tryboot.txt)",
               e->cfg.sd);
}

int czemu_start(czemu_t *e)
{
    if (e->attach && !e->cfg.attach_path) {
        set_error(e, "attach path missing");
        return -1;
    }
    if (map_shm(e) != 0) {
        e->status = CZEMU_FAILED;
        return -1;
    }
    fw_setup(e);
    /* before pv_host_init: the feature bits depend on it */
    if (!e->attach && (e->cfg.services & CZEMU_SVC_SENSORS) && !e->cfg.lite) {
        e->sensors = czemu_sensors_new(e->pv);
        if (!e->sensors)
            czemu_logf(e, "IMU / camera simulation disabled (out of memory)");
    }
    if (e->cfg.serial_log) {
        e->serial_log_fd = open(e->cfg.serial_log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (e->serial_log_fd < 0)
            czemu_logf(e, "cannot open serial log %s: %s", e->cfg.serial_log, strerror(errno));
    }
    pv_host_init(e, !e->attach);
    if (e->cfg.services & CZEMU_SVC_WIFI)
        e->wifi = czemu_wifi_new((volatile struct czpv_wifi *)(e->pv + CZPV_OFF_WIFI), NET(e));
    if (e->cfg.services & CZEMU_SVC_NET) {
        e->net = czemu_net_new(e);
        if (!e->net)
            czemu_logf(e, "networking disabled (libslirp init failed)");
    }
    if (e->cfg.services & CZEMU_SVC_BT)
        e->bt = czemu_bt_new(e);
    services_reset(e);
    if (!e->attach) {
        signal(SIGPIPE, SIG_IGN);
        if (boot(e, NULL) != 0)
            return -1;
        registry_write(e);
    } else {
        e->status = CZEMU_RUNNING;
    }
    e->last_time_ms = czemu_now_ms();
    if (pthread_create(&e->thread, NULL, service_thread, e) == 0)
        e->thread_started = 1;
    return 0;
}

int czemu_restart(czemu_t *e)
{
    if (e->attach)
        return -1;
    e->restart_req = 1;
    if (!e->thread_started)
        return -1;
    return 0;
}

void czemu_stop(czemu_t *e)
{
    if (!e)
        return;
    if (!e->attach && e->pv && e->qemu_pid > 0 && e->status == CZEMU_RUNNING) {
        /* ask the guest to shut down cleanly (sync file systems) */
        uint32_t st = RD32(&HDR(e)->guest_state);
        if (st == CZPV_STATE_RUNNING || st == CZPV_STATE_IDLE || st == CZPV_STATE_SLEEP) {
            WR32(&HDR(e)->host_request, CZPV_REQ_SHUTDOWN);
            for (int i = 0; i < 75; i++) {   /* up to 1.5 s */
                uint32_t s = RD32(&HDR(e)->guest_state);
                if (s == CZPV_STATE_POWEROFF || RD32(&HDR(e)->host_request) == 0)
                    break;
                usleep(20000);
            }
            if (RD32(&HDR(e)->host_request) == 0)   /* handled: give it a moment */
                for (int i = 0; i < 50 && RD32(&HDR(e)->guest_state) != CZPV_STATE_POWEROFF; i++)
                    usleep(20000);
        }
    }
    e->stop = 1;
    if (e->thread_started) {
        pthread_join(e->thread, NULL);
        e->thread_started = 0;
    }
    if (!e->attach)
        kill_qemu(e);
    if (e->status == CZEMU_RUNNING)
        e->status = CZEMU_STOPPED;
}

void czemu_free(czemu_t *e)
{
    if (!e)
        return;
    czemu_stop(e);
    if (e->net)
        czemu_net_free(e->net);
    if (e->wifi)
        czemu_wifi_free(e->wifi);
    if (e->bt)
        czemu_bt_free(e->bt);
    czemu_sensors_free(e->sensors);
    if (e->map)
        munmap(e->map, e->map_len);
    if (e->shm_fd >= 0)
        close(e->shm_fd);
    if (e->reg_path[0])
        unlink(e->reg_path);
    if (e->fw_kernel_path[0])
        unlink(e->fw_kernel_path);
    if (e->own_shm) {
        unlink(e->shm_path);
        rmdir(e->tmpdir);
    }
    if (e->serial_log_fd >= 0)
        close(e->serial_log_fd);
    free(e->s_qemu);
    free(e->s_kernel);
    free(e->s_sd);
    free(e->s_shm);
    free(e->s_attach);
    free(e->s_hostfwd);
    free(e->s_serial_log);
    free(e->s_fw_tool);
    free(e->s_python);
    for (int i = 0; e->qemu_extra && e->qemu_extra[i]; i++)
        free(e->qemu_extra[i]);
    free(e->qemu_extra);
    free(e);
}

/* ------------------------------------------------------------------------ */
/* input / power                                                             */

int czemu_push_event(czemu_t *e, const struct czpv_input_event *ev)
{
    if (!e->pv)
        return -1;
    volatile struct czpv_input *in = INPUT(e);
    pthread_mutex_lock(&e->input_lock);
    uint32_t head = RD32(&in->head), tail = RD32(&in->tail);
    if (head - tail >= CZPV_INPUT_SLOTS) {
        pthread_mutex_unlock(&e->input_lock);
        return -1;
    }
    volatile struct czpv_input_event *s = &in->ev[head % CZPV_INPUT_SLOTS];
    s->type = ev->type;
    s->pressed = ev->pressed;
    s->row = ev->row;
    s->col = ev->col;
    s->code = ev->code;
    s->mods = ev->mods;
    s->pad = 0;
    s->ch = ev->ch;
    s->reserved = 0;
    CZEMU_BARRIER();
    WR32(&in->head, head + 1);
    pthread_mutex_unlock(&e->input_lock);
    return 0;
}

int czemu_key(czemu_t *e, uint16_t code, int pressed, uint8_t mods, uint32_t ch)
{
    struct czpv_input_event ev = {.type = CZPV_EV_KEY, .pressed = (uint8_t)(pressed ? 1 : 0),
                                  .code = code, .mods = mods, .ch = pressed ? ch : 0};
    return czemu_push_event(e, &ev);
}

int czemu_matrix(czemu_t *e, int row, int col, int pressed)
{
    struct czpv_input_event ev = {.type = CZPV_EV_MATRIX, .pressed = (uint8_t)(pressed ? 1 : 0),
                                  .row = (uint8_t)row, .col = (uint8_t)col};
    return czemu_push_event(e, &ev);
}

int czemu_button(czemu_t *e, uint16_t code, int pressed)
{
    struct czpv_input_event ev = {.type = CZPV_EV_BUTTON, .pressed = (uint8_t)(pressed ? 1 : 0),
                                  .code = code};
    return czemu_push_event(e, &ev);
}

void czemu_power_button(czemu_t *e)
{
    if (!e->pv)
        return;
    __atomic_fetch_add((volatile uint32_t *)&POWER(e)->power_btn_count, 1, __ATOMIC_SEQ_CST);
}

/* ------------------------------------------------------------------------ */
/* serial / console                                                          */

size_t czemu_serial_write(czemu_t *e, const void *buf, size_t n)
{
    pthread_mutex_lock(&e->serial_lock);
    ssize_t w = e->qemu_in >= 0 ? write(e->qemu_in, buf, n) : -1;
    pthread_mutex_unlock(&e->serial_lock);
    return w > 0 ? (size_t)w : 0;
}

size_t czemu_console_write(czemu_t *e, const void *buf, size_t n)
{
    if (!e->pv)
        return 0;
    return czemu_byte_ring_write(&CON(e)->h2g, e->pv + CZPV_OFF_CON_H2G, buf, n);
}

size_t czemu_byte_ring_write(volatile struct czpv_byte_ring *r, volatile uint8_t *data,
                             const void *buf, size_t n)
{
    uint32_t size = RD32(&r->size);
    if (!size)
        return 0;
    uint32_t head = RD32(&r->head), tail = RD32(&r->tail);
    uint32_t used = head - tail;
    if (used > size)
        return 0;
    if (n > size - used)
        n = size - used;
    const uint8_t *s = buf;
    for (size_t i = 0; i < n; i++)
        data[(head + i) % size] = s[i];
    CZEMU_BARRIER();
    WR32(&r->head, head + (uint32_t)n);
    return n;
}

size_t czemu_byte_ring_read(volatile struct czpv_byte_ring *r, volatile uint8_t *data,
                            void *buf, size_t n)
{
    uint32_t size = RD32(&r->size);
    if (!size)
        return 0;
    uint32_t head = RD32(&r->head), tail = RD32(&r->tail);
    uint32_t avail = head - tail;
    if (avail > size) {            /* corrupt / reset: resync */
        WR32(&r->tail, head);
        return 0;
    }
    if (n > avail)
        n = avail;
    CZEMU_BARRIER();
    uint8_t *o = buf;
    for (size_t i = 0; i < n; i++)
        o[i] = data[(tail + i) % size];
    CZEMU_BARRIER();
    WR32(&r->tail, tail + (uint32_t)n);
    return n;
}

/* ------------------------------------------------------------------------ */
/* audio                                                                     */

static void audio_geom(czemu_t *e, uint32_t *off, uint32_t *bytes)
{
    volatile struct czpv_audio *a = AUDIO(e);
    uint32_t o = RD32(&a->ring_offset), b = RD32(&a->ring_bytes);
    if (o < CZPV_OFF_FB || !b || (uint64_t)o + b > CZPV_SIZE) {
        o = CZPV_OFF_AUDIO_RING;
        b = CZPV_AUDIO_RING_BYTES;
    }
    *off = o;
    *bytes = b;
}

void czemu_audio_info(czemu_t *e, czemu_audio_info_t *info)
{
    memset(info, 0, sizeof(*info));
    if (!e->pv)
        return;
    volatile struct czpv_audio *a = AUDIO(e);
    info->enabled = (int)RD32(&a->enabled);
    info->rate = (int)RD32(&a->sample_rate);
    info->channels = (int)RD32(&a->channels);
    info->volume = (int)RD32(&a->volume);
    if (info->rate < 4000 || info->rate > 192000)
        info->rate = 48000;
    if (info->channels < 1 || info->channels > 2)
        info->channels = 2;
    if (info->volume > 100)
        info->volume = 100;
    uint32_t off, bytes;
    audio_geom(e, &off, &bytes);
    uint32_t avail = RD32(&a->write_pos) - RD32(&a->read_pos);
    info->avail = avail <= bytes ? avail : 0;
}

size_t czemu_audio_read(czemu_t *e, void *dst, size_t max)
{
    if (!e->pv)
        return 0;
    volatile struct czpv_audio *a = AUDIO(e);
    uint32_t off, bytes;
    audio_geom(e, &off, &bytes);
    uint32_t ch = RD32(&a->channels);
    uint32_t frame = 2u * (ch == 1 ? 1u : 2u);
    uint32_t w = RD32(&a->write_pos), r = RD32(&a->read_pos);
    uint32_t avail = w - r;
    if (avail > bytes) {           /* guest restarted / corrupt: resync */
        WR32(&a->read_pos, w);
        return 0;
    }
    size_t n = avail < max ? avail : max;
    n -= n % frame;
    if (!n)
        return 0;
    CZEMU_BARRIER();
    uint32_t start = r % bytes;
    size_t first = bytes - start < n ? bytes - start : n;
    memcpy(dst, (const void *)(e->pv + off + start), first);
    if (first < n)
        memcpy((uint8_t *)dst + first, (const void *)(e->pv + off), n - first);
    CZEMU_BARRIER();
    WR32(&a->read_pos, r + (uint32_t)n);
    return n;
}

void czemu_audio_underrun(czemu_t *e)
{
    if (e->pv)
        __atomic_fetch_add((volatile uint32_t *)&AUDIO(e)->underruns, 1, __ATOMIC_RELAXED);
}

size_t czemu_bt_audio_avail(czemu_t *e, int *rate)
{
    return e->bt ? czemu_bt_audio_avail_frames(e->bt, rate) : 0;
}

size_t czemu_bt_audio_read(czemu_t *e, int16_t *dst, size_t max_frames)
{
    return e->bt ? czemu_bt_audio_read_frames(e->bt, dst, max_frames, NULL) : 0;
}

/* ------------------------------------------------------------------------ */
/* net facade                                                                */

const char *czemu_forwards(czemu_t *e) { return e->net ? czemu_net_forwards(e->net) : ""; }
int czemu_ssh_port(czemu_t *e) { return e->net ? czemu_net_ssh_port(e->net) : 0; }
void czemu_set_link(czemu_t *e, int up)
{
    if (e->pv)
        WR32(&NET(e)->link_up, up ? 1 : 0);
}

int czemu_bt_command(czemu_t *e, const char *cmd) { return e->bt ? czemu_bt_run(e->bt, cmd) : -1; }

int czemu_wifi_ap(czemu_t *e, const char *ssid, int up)
{
    if (!e->wifi || czemu_wifi_set_ap(e->wifi, ssid, up) != 0)
        return -1;
    czemu_logf(e, "wifi: AP %s %s", ssid, up ? "back on the air" : "off the air");
    return 0;
}

/* ------------------------------------------------------------------------ */
/* simulated sensors                                                         */

int czemu_has_sensors(czemu_t *e)
{
    return e && e->sensors != NULL;
}

void czemu_imu_tilt(czemu_t *e, double pitch, double roll, double heading)
{
    if (e && e->sensors)
        czemu_sensors_set_tilt(e->sensors, pitch, roll, heading);
}

void czemu_imu_gyro(czemu_t *e, double x, double y, double z)
{
    if (e && e->sensors)
        czemu_sensors_set_gyro(e->sensors, x, y, z);
}

void czemu_camera_light(czemu_t *e, double level)
{
    if (e && e->sensors)
        czemu_sensors_set_light(e->sensors, level);
}
