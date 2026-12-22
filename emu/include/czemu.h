/* czemu — host side of the CardputerOS paravirtual (PV) bridge.
 *
 * Runs the real CardputerOS kernel in QEMU raspi3ap with its RAM in a shared
 * file and serves the PV devices of include/cz/pv.h:
 *   - header (magic, host_unix_time, guest_state: reboot -> restart QEMU,
 *     poweroff -> stop), input ring, power/battery, console rings,
 *   - net rings <-> libslirp NAT (10.0.2.0/24, DHCP, DNS, host forwards),
 *   - WiFi mailbox (simulated access points), BT HCI rings (emu/sim/bt or a
 *     stub controller),
 *   - USB device port: ring geometry + CZPV_F_USB; the PC side is
 *     tools/emu/usbhost.py attached to the RAM file (see the registry below),
 *   - launch mode: simulated IMU and camera (CZPV_F_IMU / CZPV_F_CAMERA,
 *     core/sensors.c, the same model as tools/emu/czsensors.py); left out
 *     for the Cardputer Zero Lite (cfg.lite),
 *   - optional boot firmware emulation (A/B kernel slots, tryboot, watchdog
 *     during a trial boot) through tools/emu/czfw.py.
 * Display frame buffer and audio PCM ring are read by the front end (plugin,
 * czrun) through czemu_pv() / czemu_audio_*().
 *
 * Two modes:
 *   launch: czemu creates the 512 MiB sparse RAM file, writes the PV header
 *           and starts/supervises QEMU (emulator plugin, `czhelper --launch`).
 *   attach: czemu mmaps the PV window of an existing RAM file and only runs
 *           the services (czhelper started by tools/emu/czrun.py --net).
 * Plain C11, POSIX; no SDL/LVGL dependency.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "cz/pv.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct czemu czemu_t;

/* services run by the background thread */
enum {
    CZEMU_SVC_TIME    = 1 << 0,   /* host_unix_time */
    CZEMU_SVC_NET     = 1 << 1,   /* libslirp */
    CZEMU_SVC_WIFI    = 1 << 2,
    CZEMU_SVC_BT      = 1 << 3,
    CZEMU_SVC_CONSOLE = 1 << 4,   /* drain the guest console ring (printed if console_log) */
    CZEMU_SVC_USB     = 1 << 5,   /* launch mode: USB device port (CZPV_F_USB + ring geometry);
                                     the host ("PC") is tools/emu/usbhost.py */
    CZEMU_SVC_SENSORS = 1 << 6,   /* launch mode: simulated IMU + camera (not with lite) */
    CZEMU_SVC_ALL     = 0x7f,
};

/* receives raw guest serial output (QEMU stdout) */
typedef void (*czemu_output_fn)(void *opaque, const char *data, size_t len);
/* bridge diagnostics (one line, no trailing newline) */
typedef void (*czemu_log_fn)(void *opaque, const char *line);

typedef struct {
    /* ---- launch mode ---- */
    const char *qemu;            /* NULL: $PATH, /opt/homebrew/bin, /usr/local/bin */
    const char *kernel;          /* kernel8.img (required in launch mode) */
    const char *sd;              /* optional raw SD image */
    const char *shm_path;        /* RAM file; NULL = private temp file, removed at exit */
    const char *const *qemu_extra;   /* NULL-terminated extra QEMU args */
    int restart_on_reboot;       /* default 1 */
    const char *serial_log;      /* append guest serial output to this file */
    czemu_output_fn serial_out;  /* default: write to stdout */
    /* ---- launch mode: boot firmware emulation (like tools/emu/czrun.py --fw) ----
     * At every (re)boot, read and clear czpv_header.reboot_flags, then run
     * `python3 fw_tool select --sd SD [--tryboot] --out FILE`: the firmware's
     * choice (config.txt + os.txt, or tryboot.txt once after a reboot with
     * CZPV_REBOOT_F_TRYBOOT) is extracted from the SD image and booted;
     * `kernel` is ignored.  Advertises CZPV_F_FIRMWARE.  During a trial
     * (tryboot) boot a guest panic (after fw_panic_reset_ms) or a stalled
     * heartbeat (fw_wdog_ms) is the hardware watchdog: reboot with config.txt.
     * Its log lines ("[czfw] boot 2: tryboot.txt -> kernel8b.img (tryboot)")
     * go to the serial output.  Ignored without an SD image or fw_tool. */
    int firmware;
    const char *fw_tool;         /* path of tools/emu/czfw.py */
    const char *python;          /* default: python3 from $PATH, /opt/homebrew/bin, /usr/local/bin */
    int fw_no_tryboot;           /* firmware without tryboot support: the flag is ignored */
    int fw_wdog_ms;              /* default 15000 */
    int fw_panic_reset_ms;       /* default 1500 */
    /* Launch mode registers the instance in $TMPDIR/czemu-instances/<pid>-<n>.info
     * (pid=, shm=, offset=, sd=, kernel=, firmware=, usb=, started=) so that
     * tools (tools/emu/usbhost.py --shm auto) find the shared RAM file;
     * removed by czemu_free().  no_registry = 1 skips it. */
    int no_registry;
    /* ---- attach mode ---- */
    const char *attach_path;     /* existing shared RAM file */
    uint64_t attach_offset;      /* offset of the PV window (CZPV_PHYS_BASE) */
    /* ---- services ---- */
    unsigned services;           /* CZEMU_SVC_*, default ALL */
    int lite;                    /* emulate the Cardputer Zero Lite: no IMU, no camera */
    int battery_pct;             /* default 80 */
    int charging;
    int headphones;
    int net_link_up;             /* link up from boot (no WiFi association needed) */
    int ssh_fwd_port;            /* default 2222 (0 = no ssh forward, -1 = auto) */
    const char *hostfwd;         /* extra forwards, comma separated, QEMU syntax:
                                    [tcp|udp:][hostaddr]:hostport-[guestaddr]:guestport
                                    or short "hostport:guestport" */
    int trace_net;               /* log a summary line per frame */
    int console_log;             /* print guest console-ring lines (usually a copy of serial) */
    czemu_log_fn log;            /* default: stderr "[czemu] ..." */
    void *opaque;
    int verbose;
} czemu_config_t;

enum { CZEMU_IDLE = 0, CZEMU_RUNNING, CZEMU_POWEROFF, CZEMU_FAILED, CZEMU_STOPPED };

void      czemu_config_init(czemu_config_t *cfg);
czemu_t  *czemu_new(const czemu_config_t *cfg);
int       czemu_start(czemu_t *e);      /* 0 ok, <0 error (see czemu_error) */
void      czemu_stop(czemu_t *e);       /* clean shutdown request, then kill QEMU */
void      czemu_free(czemu_t *e);
int       czemu_restart(czemu_t *e);    /* hard reset (launch mode) */
int       czemu_status(czemu_t *e);     /* CZEMU_* */
const char *czemu_error(czemu_t *e);
const char *czemu_shm_path(czemu_t *e);
int       czemu_qemu_pid(czemu_t *e);
unsigned  czemu_boot_count(czemu_t *e); /* ++ each QEMU (re)start */
const char *czemu_registry_file(czemu_t *e); /* "" when not registered */
/* firmware emulation: active, current boot is a tryboot (trial) boot, and the
 * kernel file it chose from the SD card ("kernel8b.img"; "" when inactive) */
int       czemu_fw_active(czemu_t *e);
int       czemu_fw_trial(czemu_t *e);
const char *czemu_fw_kernel(czemu_t *e);

/* PV window (CZPV_SIZE bytes, mapped shared). */
volatile uint8_t *czemu_pv(czemu_t *e);
#define CZEMU_PV(e, type, off) ((volatile type *)(czemu_pv(e) + (off)))

/* ---- input / power ---- */
int  czemu_push_event(czemu_t *e, const struct czpv_input_event *ev);  /* 0 / -1 ring full */
int  czemu_key(czemu_t *e, uint16_t code, int pressed, uint8_t mods, uint32_t ch);
int  czemu_matrix(czemu_t *e, int row, int col, int pressed);
int  czemu_button(czemu_t *e, uint16_t code, int pressed);
void czemu_power_button(czemu_t *e);
void czemu_set_battery(czemu_t *e, int pct, int charging);

/* ---- simulated sensors (launch mode, not lite; no-ops otherwise) ---- */
/* Device orientation in degrees: pitch (top edge up +), roll (right side
 * down +), heading (clockwise from magnetic north). */
void czemu_imu_tilt(czemu_t *e, double pitch, double roll, double heading);
void czemu_imu_gyro(czemu_t *e, double x_dps, double y_dps, double z_dps);
void czemu_camera_light(czemu_t *e, double level);   /* scene brightness, 1 = daylight */
int  czemu_has_sensors(czemu_t *e);

/* ---- serial (PL011 UART0 via QEMU stdio) and console ring ---- */
size_t czemu_serial_write(czemu_t *e, const void *buf, size_t n);
size_t czemu_console_write(czemu_t *e, const void *buf, size_t n);

/* ---- audio: drain the guest PCM ring (S16LE interleaved) ---- */
typedef struct {
    int enabled, rate, channels, volume;  /* volume 0..100 */
    uint32_t avail;                       /* bytes readable */
} czemu_audio_info_t;
void   czemu_audio_info(czemu_t *e, czemu_audio_info_t *info);
/* copy up to max bytes (whole frames) and advance read_pos; returns bytes */
size_t czemu_audio_read(czemu_t *e, void *dst, size_t max);
void   czemu_audio_underrun(czemu_t *e);

/* ---- Bluetooth headphones audio (emu/sim/bt A2DP sink, decoded SBC) ---- */
/* stereo S16 frames available / read; *rate = sample rate (0 if no stream) */
size_t czemu_bt_audio_avail(czemu_t *e, int *rate);
size_t czemu_bt_audio_read(czemu_t *e, int16_t *dst, size_t max_frames);

/* ---- net ---- */
/* human-readable forward list, one per line ("tcp 127.0.0.1:2222 -> 10.0.2.15:22") */
const char *czemu_forwards(czemu_t *e);
int  czemu_ssh_port(czemu_t *e);         /* actual host port forwarded to guest :22, 0 none */
void czemu_set_link(czemu_t *e, int up); /* force link state (tests) */
/* WiFi simulator: take AP `ssid` off the air / back (e.g. test reconnect after
 * link loss).  0 ok, -1 unknown SSID or WiFi service not running. */
int  czemu_wifi_ap(czemu_t *e, const char *ssid, int up);
/* Simulated Bluetooth devices, by the start of their name: "connect BT" (it connects to
 * us), "drop BT", "report BT 0100000400000000" (HID report, hex).  0 / -1. */
int  czemu_bt_command(czemu_t *e, const char *cmd);

/* ---- generic ring helpers (exported for tests) ---- */
size_t czemu_byte_ring_write(volatile struct czpv_byte_ring *r, volatile uint8_t *data,
                             const void *buf, size_t n);
size_t czemu_byte_ring_read(volatile struct czpv_byte_ring *r, volatile uint8_t *data,
                            void *buf, size_t n);

/* ---- WiFi simulator (exported for host unit tests) ---- */
typedef struct czemu_wifi czemu_wifi_t;
czemu_wifi_t *czemu_wifi_new(volatile struct czpv_wifi *w, volatile struct czpv_net *net);
void czemu_wifi_reset(czemu_wifi_t *s, int link_up);
void czemu_wifi_poll(czemu_wifi_t *s, uint64_t now_ms);
void czemu_wifi_free(czemu_wifi_t *s);
/* Take simulated AP `ssid` off the air (up=0) or back (up=1); applied by the
 * next poll.  Returns -1 for an unknown SSID. */
int czemu_wifi_set_ap(czemu_wifi_t *s, const char *ssid, int up);
const char *czemu_wifi_ap_name(int index);   /* NULL past the last AP */

#ifdef __cplusplus
}
#endif
