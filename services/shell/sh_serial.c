/* Serial console tty (kernel console UART) and the console shell thread. */
#include "sh_priv.h"

static int serial_read(cz_tty_t *t, void *buf, size_t n, int timeout_ms)
{
    /* IRQ-driven RX ring in the kernel: blocks without polling. */
    int r = cz_console_read(buf, n, timeout_ms);
    return r < 0 ? 0 : r;       /* the console never "closes" */
}

static int serial_write(cz_tty_t *t, const void *buf, size_t n)
{
    /* cz_console_putc already expands '\n' to "\r\n": drop our '\r' of
     * "\r\n" pairs.  Yield between chunks so long outputs on the (busy
     * waiting) UART do not starve other threads. */
    const char *s = buf;
    size_t start = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\r' && i + 1 < n && s[i + 1] == '\n') {
            cz_console_write(s + start, i - start);
            start = i + 1;
            continue;
        }
        if (i + 1 - start >= 256) {
            cz_console_write(s + start, i + 1 - start);
            start = i + 1;
            cz_yield();
        }
    }
    if (start < n)
        cz_console_write(s + start, n - start);
    return (int)n;
}

static void serial_size(cz_tty_t *t, int *cols, int *rows)
{
    *cols = 80;
    *rows = 24;
}

static cz_tty_t serial_tty = {
    .read = serial_read,
    .write = serial_write,
    .get_size = serial_size,
};

cz_tty_t *cz_serial_tty(void) { return &serial_tty; }
void cz_console_rx_ready(void) { cz_tty_signal_input(&serial_tty); }

/* ---- console shell thread ----------------------------------------------------- */
static cz_sem_t boot_done;

static void serial_shell_thread(void *arg)
{
    /* Wait until the remaining init calls ran so the prompt is not buried
     * in boot messages (but start anyway if some APP init hangs).        */
    cz_sem_wait(&boot_done, 5000);
    cz_yield();
    for (;;) {
        cz_shell_run(cz_serial_tty());
        cz_sleep_ms(100);
    }
}

static int shell_serial_init(void)
{
    cz_sem_init(&boot_done, 0);
    if (!cz_thread_create("shell", serial_shell_thread, NULL, 64 * 1024, CZ_PRIO_NORMAL))
        return -CZ_ENOMEM;
    return 0;
}
CZ_INIT(shell_serial_init, CZ_INIT_SERVICE);

/* Sorted last among the APP level init calls. */
static int zz_shell_boot_done(void)
{
    cz_sem_post(&boot_done);
    return 0;
}
CZ_INIT(zz_shell_boot_done, CZ_INIT_APP);
