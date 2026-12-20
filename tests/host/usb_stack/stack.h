/* tests/host/usb_stack: shared declarations (shim.c <-> test_stack.c). */
#pragma once
#include <stdio.h>
#include <cz/types.h>
#include <cz/kernel.h>

extern int n_checks, n_fail;
extern bool verbose;
#define CHECK(c, ...)                                                         \
    do {                                                                      \
        n_checks++;                                                           \
        if (!(c)) {                                                           \
            n_fail++;                                                         \
            printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c);               \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
        }                                                                     \
    } while (0)

/* simulated threads */
extern cz_thread_t *const T_MAIN, *const T_WORKER;
extern cz_thread_t *sh_cur;
extern bool sh_in_irq;
extern int sh_threads_created, sh_irq_registers;
extern u32 sh_irq_calls, sh_worker_steps, sh_yields, sh_wakeups;
void st_pump(void);
bool sh_irq_registered(void);
/* run once from the next wait-queue sleep of the app thread (the PC acts
 * while cz_usb_msc_wait() blocks) */
extern void (*sh_bg)(void);

/* services/usb/acm.c: the last "usbsh" session thread (not run) */
extern cz_thread_fn sh_usbsh_fn;
extern void *sh_usbsh_arg;
extern int sh_usbsh_created;

/* logging */
extern int sh_warns;
extern char sh_last_warn[512];

/* mailbox */
extern int sh_power_on_calls, sh_power_off_calls;

/* tty / vfs */
const char *sh_tty(void);
void sh_tty_clear(void);
extern int sh_mounts, sh_umounts, sh_vfs_syncs;
void sh_set_sd_mounted(bool on, const char *src);
const char *sh_sd_source(void);

/* drivers/usb/dwc2.c (CZ_DWC2_HOST_TEST hooks) and the wrapped commands */
int dwc2_shell_cmd(cz_tty_t *t, int argc, char **argv);
int usbmsc_shell_cmd(cz_tty_t *t, int argc, char **argv);
