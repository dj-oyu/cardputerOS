/* MicroPython HAL for CardputerOS: terminal I/O, time, randomness, GC roots,
 * and the cooperative-scheduling hooks.
 *
 * Input: bytes from the session's tty go through a small ring.  While code
 * runs, the interrupt character (Ctrl+C, set by pyexec) is taken out of the
 * stream and turned into KeyboardInterrupt, as the UART IRQ handler of an
 * MCU port would do.  The VM hook (mpconfigport.h) polls the tty every
 * ~5 ms and calls cz_yield(), so a busy loop in Python neither freezes the
 * system nor becomes uninterruptible.                                      */
#include <string.h>
#include <cz/kernel.h>
#include <cz/crypto.h>

#include "py/mphal.h"
#include "py/runtime.h"
#include "py/gc.h"
#include "py/mperrno.h"
#include "py/stream.h"
#include "shared/readline/readline.h"
#include "shared/runtime/gchelper.h"
#include "cz_python.h"

#define YIELD_EVERY_US 5000      /* docs/AGENTS.md: yield every ~5 ms of work */

cz_mp_session_t *cz_mp_cur;

void cz_mp_hal_session_start(cz_mp_session_t *s)
{
    s->rx_head = s->rx_tail = 0;
    s->last_yield_us = cz_time_us();
}

/* ---- input ------------------------------------------------------------------ */
static bool rx_empty(cz_mp_session_t *s) { return s->rx_head == s->rx_tail; }

static void rx_push(cz_mp_session_t *s, const u8 *buf, int n)
{
    for (int i = 0; i < n; i++) {
        u8 c = buf[i];
        if (mp_interrupt_char >= 0 && c == (u8)mp_interrupt_char) {
            /* drop what was typed before Ctrl+C, like a terminal does */
            s->rx_head = s->rx_tail;
            s->interrupted = true;
            mp_sched_keyboard_interrupt();
            continue;
        }
        u32 next = (s->rx_head + 1) % CZ_MP_RX_SIZE;
        if (next == s->rx_tail)
            continue;                      /* full: drop (keeps Ctrl+C working) */
        s->rx[s->rx_head] = c;
        s->rx_head = next;
    }
}

static void mark_closed(cz_mp_session_t *s)
{
    if (s->closed)
        return;
    s->closed = true;
    /* stop running code: the terminal is gone */
    mp_sched_keyboard_interrupt();
}

/* Read what the tty has, waiting up to timeout_ms for the first byte (-1:
 * until there is input or the tty closes).  Terminal input (Ctrl+C, HOME
 * closing the tty) is the only thing that wakes Python code waiting here:
 * there are no sockets, threads or IRQ callbacks that could schedule work.
 * So waiting for input never polls (a 200 ms poll at the REPL prompt and
 * in input() cost 5-8 CPU wakeups a second on the device, run 23). */
void cz_mp_poll_input(int timeout_ms)
{
    cz_mp_session_t *s = cz_mp_cur;
    if (!s || s->closed) {
        if (timeout_ms > 0)
            cz_sleep_ms((u32)timeout_ms);
        else if (timeout_ms < 0)
            cz_yield();                    /* nothing to wait for: the caller sees closed */
        return;
    }
    u32 room = (s->rx_tail + CZ_MP_RX_SIZE - s->rx_head - 1) % CZ_MP_RX_SIZE;
    if (room == 0) {
        /* ring full: still look for Ctrl+C, but keep the bytes for later */
        if (timeout_ms > 0)
            cz_sleep_ms((u32)CZ_MIN(timeout_ms, 20));
        return;
    }
    u8 buf[64];
    int n = cz_tty_read_raw(s->tty, buf, CZ_MIN(room, sizeof(buf)), timeout_ms);
    if (n < 0) {
        mark_closed(s);
        return;
    }
    if (n > 0)
        rx_push(s, buf, n);
}

int mp_hal_stdin_rx_chr(void)
{
    cz_mp_session_t *s = cz_mp_cur;
    for (;;) {
        if (!s)
            return CHAR_CTRL_D;
        if (!rx_empty(s)) {
            u8 c = s->rx[s->rx_tail];
            s->rx_tail = (s->rx_tail + 1) % CZ_MP_RX_SIZE;
            return c;
        }
        if (s->closed)
            return CHAR_CTRL_D;
        /* raising is only possible while code runs (input(), sys.stdin):
         * the REPL prompt has no exception handler around readline */
        if (MP_STATE_THREAD(nlr_top))
            mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);
        cz_mp_poll_input(-1);
        s->last_yield_us = cz_time_us();
    }
}

uintptr_t mp_hal_stdio_poll(uintptr_t poll_flags)
{
    cz_mp_session_t *s = cz_mp_cur;
    uintptr_t ret = 0;
    if (!s)
        return 0;
    if (poll_flags & MP_STREAM_POLL_RD) {
        if (rx_empty(s))
            cz_mp_poll_input(0);
        if (!rx_empty(s) || s->closed)
            ret |= MP_STREAM_POLL_RD;
    }
    if (poll_flags & MP_STREAM_POLL_WR)
        ret |= MP_STREAM_POLL_WR;
    return ret;
}

/* ---- output ------------------------------------------------------------------- */
mp_uint_t mp_hal_stdout_tx_strn(const char *str, size_t len)
{
    cz_mp_session_t *s = cz_mp_cur;
    if (!s) {
        cz_console_write(str, len);
        return len;
    }
    if (s->closed || !len)
        return len;
    if (cz_tty_write(s->tty, str, len) < 0)
        mark_closed(s);
    return len;
}

/* The tty layer turns LF into CR LF for terminals (and leaves redirected
 * output alone), so "cooked" output needs no conversion here. */
void mp_hal_stdout_tx_strn_cooked(const char *str, size_t len)
{
    mp_hal_stdout_tx_strn(str, len);
}

void mp_hal_stdout_tx_str(const char *str)
{
    mp_hal_stdout_tx_strn(str, strlen(str));
}

/* ---- scheduling hooks ------------------------------------------------------------ */
void cz_mp_vm_hook(void)
{
    cz_mp_session_t *s = cz_mp_cur;
    if (!s)
        return;
    /* a higher-priority thread is ready (the foreground woke up while this
     * script runs as a background job): give it the CPU now, not after the
     * rest of the 5 ms slice */
    if (cz_should_yield()) {
        cz_yield();
        return;
    }
    u64 now = cz_time_us();
    if (now - s->last_yield_us < YIELD_EVERY_US)
        return;
    cz_mp_poll_input(0);
    cz_yield();
    s->last_yield_us = cz_time_us();
}

void cz_mp_event_poll(void)
{
    cz_mp_session_t *s = cz_mp_cur;
    if (s && rx_empty(s))
        cz_mp_poll_input(0);
}

/* Block until there is terminal input or timeout_ms passed (-1: until there
 * is input; select.poll / asyncio wait here).  The CPU sleeps in the kernel
 * meanwhile. */
void cz_mp_wfe(int timeout_ms)
{
    cz_mp_session_t *s = cz_mp_cur;
    if (!s || !rx_empty(s)) {
        cz_yield();
    } else if (timeout_ms == 0) {
        cz_mp_poll_input(0);
        cz_yield();
    } else {
        cz_mp_poll_input(timeout_ms);
    }
    if (s)
        s->last_yield_us = cz_time_us();
}

/* ---- time ------------------------------------------------------------------------- */
void mp_hal_delay_ms(mp_uint_t ms)
{
    u64 deadline = cz_time_us() + (u64)ms * 1000u;
    for (;;) {
        mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);
        u64 now = cz_time_us();
        if (now >= deadline)
            break;
        u64 left_ms = (deadline - now + 999) / 1000;
        cz_mp_session_t *s = cz_mp_cur;
        if (s && !s->closed)               /* wakes on input: Ctrl+C, HOME */
            cz_mp_poll_input((int)CZ_MIN(left_ms, (u64)INT32_MAX));
        else
            cz_sleep_us(deadline - now);
    }
    if (cz_mp_cur)
        cz_mp_cur->last_yield_us = cz_time_us();
}

void mp_hal_delay_us(mp_uint_t us)
{
    if (us >= 2000) {
        mp_hal_delay_ms(us / 1000);
        us %= 1000;
    }
    if (us)
        cz_delay_us((u32)us);
}

mp_uint_t mp_hal_ticks_ms(void) { return (mp_uint_t)cz_time_ms(); }
mp_uint_t mp_hal_ticks_us(void) { return (mp_uint_t)cz_time_us(); }

mp_uint_t mp_hal_ticks_cpu(void)
{
    u64 v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return (mp_uint_t)v;
}

/* Wall clock with sub-second resolution: cz_wallclock() has whole seconds,
 * the fraction comes from the monotonic clock since the last second step. */
uint64_t mp_hal_time_ns(void)
{
    static i64 last_sec;
    static u64 sec_start_us;
    i64 sec = cz_wallclock();
    u64 now = cz_time_us();
    if (sec != last_sec) {
        last_sec = sec;
        sec_start_us = now;
    }
    u64 frac = now - sec_start_us;
    if (frac > 999999)
        frac = 999999;
    return (uint64_t)sec * 1000000000ull + frac * 1000ull;
}

/* ---- misc ---------------------------------------------------------------------------- */
void mp_hal_get_random(size_t n, void *buf)
{
    cz_random_bytes(buf, n);
}

uint32_t cz_mp_random_u32(void)
{
    return cz_random_u32();
}

int cz_mp_errno(int err)
{
    if (err < 0)
        err = -err;
    switch (err) {
    case CZ_ECLOSED:   return MP_EPIPE;
    case CZ_EAUTH:     return MP_EACCES;
    case 0:            return MP_EIO;
    default:           return err;     /* same (Linux) numbering */
    }
}

/* ---- GC ---------------------------------------------------------------------------------- */
void gc_collect(void)
{
    gc_collect_start();
    gc_helper_collect_regs_and_stack();
    gc_collect_end();
}
