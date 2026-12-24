/* czhelper — headless CardputerOS bridge services.
 *
 * Attach mode (used by tools/emu/czrun.py --net): mmap the PV window of an
 * existing shared RAM file and serve net (libslirp NAT), WiFi simulator and
 * Bluetooth controller.  The launcher (czrun) keeps doing display, input,
 * audio and the header.
 *
 *   czhelper --shm /tmp/czrun-xxx/ram.shm [--hostfwd tcp:8080-:80] [--trace-net]
 *
 * Launch mode: start QEMU itself and serve every PV service except display
 * and audio (guest serial on stdout, stdin -> guest serial):
 *
 *   czhelper --launch -k build/default/kernel8.img [--sd build/default/sd.img]
 *   czhelper --launch --fw --sd sd.img     boot firmware emulation: kernel from the
 *                                           card (A/B slots, tryboot), like czrun --fw
 *
 * Launch mode also provides the USB device port (tools/emu/usbhost.py --shm auto
 * attaches to it), the simulated IMU and camera (not with --lite) and
 * registers in $TMPDIR/czemu-instances.
 *
 * Attach mode reads control commands on stdin, one per line:
 *   ap_down SSID | ap_up SSID   take a simulated AP off the air / back
 *   link up | link down         force czpv_net.link_up
 *   quit
 *
 * Prints "czhelper: fwd <proto> <host> -> <guest>" lines then
 * "czhelper: ready" on stdout once the services run.  Exits on SIGINT/SIGTERM,
 * when the parent process (or --ppid) dies, or when the guest powers off. */
#define _DARWIN_C_SOURCE 1
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "czemu.h"

static volatile sig_atomic_t quit;
static void on_signal(int s) { (void)s; quit = 1; }

static void log_line(void *opaque, const char *line)
{
    (void)opaque;
    fprintf(stderr, "[czhelper] %s\n", line);
    fflush(stderr);
}

static void *stdin_thread(void *arg)
{
    czemu_t *e = arg;
    char buf[256];
    for (;;) {
        ssize_t n = read(0, buf, sizeof(buf));
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; i++)
            if (buf[i] == '\n')
                buf[i] = '\r';
        czemu_serial_write(e, buf, (size_t)n);
    }
    return NULL;
}

/* attach mode: stdin carries control commands, one per line */
static void *control_thread(void *arg)
{
    czemu_t *e = arg;
    char line[256];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        char *arg1 = strchr(line, ' ');
        if (arg1)
            *arg1++ = 0;
        else
            arg1 = line + strlen(line);
        int ok;
        if (!strcmp(line, "ap_down") || !strcmp(line, "ap_up"))
            ok = czemu_wifi_ap(e, arg1, line[3] == 'u') == 0;
        else if (!strcmp(line, "link"))
            ok = (!strcmp(arg1, "up") || !strcmp(arg1, "down")) && (czemu_set_link(e, arg1[0] == 'u'), 1);
        else if (!strcmp(line, "btdev"))
            ok = czemu_bt_command(e, arg1) == 0;
        else if (!strcmp(line, "quit")) {
            quit = 1;
            ok = 1;
        } else
            ok = !*line;
        if (!ok)
            fprintf(stderr, "[czhelper] control: bad command '%s%s%s'\n", line, *arg1 ? " " : "", arg1);
        else if (*line && strcmp(line, "ap_down") && strcmp(line, "ap_up"))
            fprintf(stderr, "[czhelper] control: %s %s ok\n", line, arg1);
        fflush(stderr);
    }
    return NULL;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: czhelper --shm FILE [--offset N] [options]      attach to a shared RAM file\n"
            "       czhelper --launch -k KERNEL [--sd IMG] [options]  run QEMU too\n"
            "options:\n"
            "  --hostfwd SPEC   extra forward, QEMU syntax [tcp|udp:][addr]:port-[addr]:port or\n"
            "                   hostport:guestport (repeatable, comma separated ok)\n"
            "  --ssh-port N     host port forwarded to guest :22 (default 2222, 0 = none);\n"
            "                   falls back to a free port when busy\n"
            "  --link-up        network link up from boot (no WiFi association needed)\n"
            "  --no-net --no-wifi --no-bt\n"
            "  --trace-net      log a summary line for every frame (ARP/DHCP/DNS/TCP...)\n"
            "  --ppid PID       exit when PID exits (default: the parent process)\n"
            "  --battery PCT    (launch mode)\n"
            "  --qemu PATH      (launch mode)\n"
            "  --no-usb         (launch mode) no USB device port\n"
            "  --lite           (launch mode) Cardputer Zero Lite: no IMU, no camera (otherwise both\n"
            "                   are simulated)\n"
            "  --fw             (launch mode) boot firmware emulation: the kernel comes from the\n"
            "                   --sd card (config.txt + os.txt, tryboot.txt), -k is ignored\n"
            "  --fw-no-tryboot  --fw: firmware without tryboot (flag ignored)\n"
            "  --fw-wdog S      --fw: trial boot heartbeat watchdog (default 15 s)\n"
            "  --fw-panic-reset S  --fw: trial boot panic -> reset after S (default 1.5 s)\n"
            "  --fw-tool PATH   tools/emu/czfw.py (default: found from this executable)\n"
            "  --python PATH    python3 for czfw.py\n"
            "  -v               verbose\n");
}

int main(int argc, char **argv)
{
    czemu_config_t cfg;
    czemu_config_init(&cfg);
    cfg.log = log_line;
    int launch = 0;
    char fwd[2048] = "";
    pid_t ppid = getppid();
    unsigned svc = CZEMU_SVC_NET | CZEMU_SVC_WIFI | CZEMU_SVC_BT;
    int usb = 1;
    char fw_tool[PATH_MAX] = "";
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
#define NEXT() (v ? (i++, v) : (usage(), exit(2), ""))
        if (!strcmp(a, "--shm"))
            cfg.attach_path = NEXT();
        else if (!strcmp(a, "--offset"))
            cfg.attach_offset = strtoull(NEXT(), NULL, 0);
        else if (!strcmp(a, "--launch"))
            launch = 1;
        else if (!strcmp(a, "-k") || !strcmp(a, "--kernel"))
            cfg.kernel = NEXT();
        else if (!strcmp(a, "--sd"))
            cfg.sd = NEXT();
        else if (!strcmp(a, "--qemu"))
            cfg.qemu = NEXT();
        else if (!strcmp(a, "--battery"))
            cfg.battery_pct = atoi(NEXT());
        else if (!strcmp(a, "--hostfwd")) {
            const char *s = NEXT();
            if (*fwd)
                strncat(fwd, ",", sizeof(fwd) - strlen(fwd) - 1);
            strncat(fwd, s, sizeof(fwd) - strlen(fwd) - 1);
        } else if (!strcmp(a, "--ssh-port"))
            cfg.ssh_fwd_port = atoi(NEXT());
        else if (!strcmp(a, "--link-up"))
            cfg.net_link_up = 1;
        else if (!strcmp(a, "--no-net"))
            svc &= ~(unsigned)CZEMU_SVC_NET;
        else if (!strcmp(a, "--no-wifi"))
            svc &= ~(unsigned)CZEMU_SVC_WIFI;
        else if (!strcmp(a, "--no-bt"))
            svc &= ~(unsigned)CZEMU_SVC_BT;
        else if (!strcmp(a, "--no-usb"))
            usb = 0;
        else if (!strcmp(a, "--lite"))
            cfg.lite = 1;
        else if (!strcmp(a, "--fw"))
            cfg.firmware = 1;
        else if (!strcmp(a, "--fw-no-tryboot"))
            cfg.fw_no_tryboot = 1;
        else if (!strcmp(a, "--fw-wdog"))
            cfg.fw_wdog_ms = (int)(atof(NEXT()) * 1000);
        else if (!strcmp(a, "--fw-panic-reset"))
            cfg.fw_panic_reset_ms = (int)(atof(NEXT()) * 1000);
        else if (!strcmp(a, "--fw-tool"))
            snprintf(fw_tool, sizeof(fw_tool), "%s", NEXT());
        else if (!strcmp(a, "--python"))
            cfg.python = NEXT();
        else if (!strcmp(a, "--trace-net"))
            cfg.trace_net = 1;
        else if (!strcmp(a, "--ppid"))
            ppid = (pid_t)atoi(NEXT());
        else if (!strcmp(a, "-v"))
            cfg.verbose = 1;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage();
            return 0;
        } else {
            fprintf(stderr, "czhelper: unknown option %s\n", a);
            usage();
            return 2;
        }
    }
    if (*fwd)
        cfg.hostfwd = fwd;
    if (launch) {
        cfg.attach_path = NULL;
        cfg.services = svc | CZEMU_SVC_TIME | CZEMU_SVC_CONSOLE | CZEMU_SVC_SENSORS | (usb ? CZEMU_SVC_USB : 0);
        if (cfg.firmware && !fw_tool[0]) {
            /* <root>/emu/build/czhelper -> <root>/tools/emu/czfw.py */
            char exe[PATH_MAX];
            if (realpath(argv[0], exe)) {
                for (int up = 0; up < 3; up++) {
                    char *sl = strrchr(exe, '/');
                    if (sl)
                        *sl = 0;
                }
                snprintf(fw_tool, sizeof(fw_tool), "%.*s/tools/emu/czfw.py", PATH_MAX - 20, exe);
            }
        }
        if (fw_tool[0])
            cfg.fw_tool = fw_tool;
        if (!cfg.kernel && !(cfg.firmware && cfg.sd)) {
            usage();
            return 2;
        }
    } else {
        cfg.services = svc;
        if (!cfg.attach_path) {
            usage();
            return 2;
        }
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGPIPE, SIG_IGN);

    czemu_t *e = czemu_new(&cfg);
    if (!e || czemu_start(e) != 0) {
        fprintf(stderr, "czhelper: start failed: %s\n", e ? czemu_error(e) : "out of memory");
        czemu_free(e);
        return 1;
    }
    const char *f = czemu_forwards(e);
    while (f && *f) {
        const char *nl = strchr(f, '\n');
        int len = nl ? (int)(nl - f) : (int)strlen(f);
        printf("czhelper: fwd %.*s\n", len, f);
        f = nl ? nl + 1 : f + len;
    }
    printf("czhelper: ready (net %s, wifi %s, bt %s%s)\n", (cfg.services & CZEMU_SVC_NET) ? "on" : "off",
           (cfg.services & CZEMU_SVC_WIFI) ? "sim" : "off", (cfg.services & CZEMU_SVC_BT) ? "on" : "off",
           cfg.net_link_up ? ", link forced up" : "");
    fflush(stdout);
    pthread_t t;
    pthread_create(&t, NULL, launch ? stdin_thread : control_thread, e);
    pthread_detach(t);
    int rc = 0;
    while (!quit) {
        usleep(100000);
        if (!launch && ppid > 1 && (getppid() != ppid && kill(ppid, 0) != 0)) {
            fprintf(stderr, "[czhelper] parent %d exited\n", (int)ppid);
            break;
        }
        int st = czemu_status(e);
        if (st == CZEMU_POWEROFF || st == CZEMU_STOPPED)
            break;
        if (st == CZEMU_FAILED) {
            rc = 1;
            break;
        }
    }
    czemu_free(e);
    return rc;
}
