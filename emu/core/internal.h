/* Internal declarations shared by the czemu core sources. */
#pragma once
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <sys/types.h>
#include "czemu.h"

#define CZEMU_BARRIER() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define RD32(p)    __atomic_load_n((volatile uint32_t *)(p), __ATOMIC_ACQUIRE)
#define WR32(p, v) __atomic_store_n((volatile uint32_t *)(p), (uint32_t)(v), __ATOMIC_RELEASE)

uint64_t czemu_now_ms(void);
int64_t  czemu_now_ns(void);

typedef struct czemu_net czemu_net_t;
typedef struct czemu_bt czemu_bt_t;
typedef struct czemu_sensors czemu_sensors_t;

/* simulated infrared (ir.c) */
typedef struct {
    uint64_t next_ms;        /* the demo remote's next key press, 0: not listening */
    int next;                /* its next code */
    uint32_t tx_seq;         /* last signal of the guest seen */
} czemu_ir_t;
/* Returns true when the guest sent a signal (in the PV window). */
int czemu_ir_poll(czemu_ir_t *ir, volatile uint8_t *pv, uint64_t now_ms);


struct czemu {
    czemu_config_t cfg;
    /* owned copies of config strings */
    char *s_qemu, *s_kernel, *s_sd, *s_shm, *s_attach, *s_hostfwd, *s_serial_log, *s_fw_tool, *s_python;
    char **qemu_extra;

    /* shared memory */
    int attach;
    int shm_fd;
    char shm_path[1024];
    int own_shm;
    char tmpdir[1024];
    uint8_t *map;            /* mmap base */
    size_t map_len;
    volatile uint8_t *pv;    /* PV window */

    /* QEMU process */
    pid_t qemu_pid;
    int qemu_in;             /* pipe to QEMU stdin (serial RX) */
    pthread_mutex_t serial_lock;
    uint64_t qemu_started_ms;
    unsigned boot_count;
    int serial_log_fd;
    char qemu_bin[1024];
    char lasterr[512];       /* last QEMU output line (error reporting) */

    /* service thread */
    pthread_t thread;
    int thread_started;
    volatile int stop;
    volatile int restart_req;
    volatile int status;
    char error[512];
    uint64_t last_time_ms;
    uint32_t last_guest_state;
    uint64_t state_since_ms;
    int panic_reported;

    pthread_mutex_t input_lock;

    /* boot firmware emulation (cfg.firmware) */
    int fw;                  /* active (launch mode, SD image + fw_tool present) */
    int fw_trial;            /* the running boot is a tryboot (trial) boot */
    char fw_kernel_path[1100];   /* the chosen kernel, extracted from the SD image */
    char fw_kernel_name[128];    /* its name on the card */
    uint64_t fw_panic_ms;    /* trial boot: when the panic was seen (0 none) */
    uint32_t fw_hb;          /* trial boot: last guest heartbeat and when it changed */
    uint64_t fw_hb_ms;
    char reg_path[1100];     /* $TMPDIR/czemu-instances/<pid>-<n>.info */

    czemu_net_t *net;
    czemu_wifi_t *wifi;
    czemu_bt_t *bt;
    czemu_sensors_t *sensors;
    czemu_ir_t ir;
    char con_line[512];
    size_t con_len;
};

void czemu_logf(czemu_t *e, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* net (net_slirp.c) */
czemu_net_t *czemu_net_new(czemu_t *e);
void czemu_net_reset(czemu_net_t *n);              /* after guest restart */
void czemu_net_poll(czemu_net_t *n, int timeout_ms); /* sleeps up to timeout */
void czemu_net_free(czemu_net_t *n);
const char *czemu_net_forwards(czemu_net_t *n);
int czemu_net_ssh_port(czemu_net_t *n);

/* simulated IMU + camera (sensors.c) */
czemu_sensors_t *czemu_sensors_new(volatile uint8_t *pv);
void czemu_sensors_reset(czemu_sensors_t *s);       /* after the control area was cleared */
void czemu_sensors_poll(czemu_sensors_t *s, uint64_t now_ms);
void czemu_sensors_set_tilt(czemu_sensors_t *s, double pitch, double roll, double heading);
void czemu_sensors_set_gyro(czemu_sensors_t *s, double gx, double gy, double gz);
void czemu_sensors_set_light(czemu_sensors_t *s, double light);
void czemu_sensors_free(czemu_sensors_t *s);

/* bt (bt_service.c) */
czemu_bt_t *czemu_bt_new(czemu_t *e);
void czemu_bt_reset(czemu_bt_t *b);
void czemu_bt_poll(czemu_bt_t *b, uint64_t now_ms);
void czemu_bt_free(czemu_bt_t *b);
int  czemu_bt_run(czemu_bt_t *b, const char *cmd);
size_t czemu_bt_audio_read_frames(czemu_bt_t *b, int16_t *dst, size_t max_frames, int *rate);
size_t czemu_bt_audio_avail_frames(czemu_bt_t *b, int *rate);
