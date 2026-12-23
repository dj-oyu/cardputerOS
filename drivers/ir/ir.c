/* IR core: backend registry, the receiver's edge buffer, sending with
 * repeats, files, `ir` shell command.
 * Backends: bcm_ir.c (hardware), pv_ir.c (emulator). */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ir_priv.h"

#define END_GAP_US   120000u       /* quiet for this long: the key press is over (NEC repeats: 96 ms) */
#define HOLD_US      1000000u      /* a held key: enough after this, at the next gap */
#define HOLD_GAP_US  15000u
#define HARD_US      2000000u      /* endless light noise */
#define SEND_GAP_US  40000u        /* quiet time between two sends */
#define RAW_HOLD_MS  400
#define RAW_REPEAT_MAX_US 150000u  /* longer raw signals (air conditioners) go out once */

static const cz_ir_backend_t *be;
static cz_mutex_t tx_lock = CZ_MUTEX_INIT(tx_lock);
static u64  tx_end;
static bool toggle;                /* RC5 / RC6: changes with every key press */
static u32  nsent, nreceived, nedges, tx_errors;
static u32  frame[CZ_IR_MAX_RAW];  /* under tx_lock */

/* Written by the receiver's interrupt handler. */
static struct {
    bool open, active, mark, full;
    int  n;
    u64  first, last;
    u32  d[CZ_IR_MAX_RAW];
} rx;
static cz_waitq_t rx_wq = CZ_WAITQ_INIT(rx_wq);

void cz_ir_register_backend(const cz_ir_backend_t *b) { be = b; }
bool cz_ir_present(void) { return be != NULL; }

void cz_ir_info(cz_ir_info_t *o)
{
    *o = (cz_ir_info_t){ .present = be != NULL, .rx_open = rx.open, .name = be ? be->name : NULL, .sent = nsent,
                         .received = nreceived, .edges = nedges, .tx_errors = tx_errors };
}

/* ---- receiver ------------------------------------------------------------------ */
void ir_rx_edge(bool mark, u64 now)
{
    nedges++;
    if (!rx.open || rx.full)
        return;
    if (!rx.active) {
        if (!mark)
            return;
        rx.active = rx.mark = true;
        rx.n = 0;
        rx.first = rx.last = now;
        cz_waitq_wake_all(&rx_wq);
        return;
    }
    if (mark == rx.mark)
        return;                                /* a pulse shorter than the interrupt latency */
    rx.d[rx.n++] = (u32)CZ_MAX(now - rx.last, (u64)1);
    rx.last = now;
    rx.mark = mark;
    if (rx.n == CZ_IR_MAX_RAW) {
        rx.full = true;
        cz_waitq_wake_all(&rx_wq);
    }
}

int cz_ir_rx_open(void)
{
    if (!be)
        return -CZ_ENODEV;
    if (rx.open)
        return -CZ_EBUSY;
    rx.active = rx.full = false;
    rx.open = true;
    int r = be->rx_start();
    if (r < 0)
        rx.open = false;
    return r;
}

void cz_ir_rx_close(void)
{
    if (!rx.open)
        return;
    be->rx_stop();
    rx.open = false;
}

int cz_ir_rx_read(u32 *d, int max, int timeout_ms)
{
    if (!rx.open || max < 1)
        return -CZ_EINVAL;
    int r = cz_wait_event(&rx_wq, rx.active, timeout_ms);
    if (r < 0)
        return r;
    /* asleep until the earliest moment the signal can be over */
    cz_irqflags_t f = cz_irq_save();
    while (!rx.full) {
        u64 now = cz_time_us(), end = rx.last + END_GAP_US;
        if (now - rx.first >= HOLD_US)
            end = rx.last + HOLD_GAP_US;
        end = CZ_MIN(end, rx.first + HARD_US);
        if (now >= end)
            break;
        cz_waitq_wait_until(&rx_wq, end);
    }
    int n = CZ_MIN(rx.n, max);
    memcpy(d, rx.d, (size_t)n * sizeof(u32));
    rx.active = rx.full = false;
    cz_irq_restore(f);
    nreceived++;
    return n;
}

/* ---- transmitter --------------------------------------------------------------- */
static u64 total_us(const u32 *d, int n)
{
    u64 t = 0;
    for (int i = 0; i < n; i++)
        t += d[i];
    return t;
}

int cz_ir_send(const cz_ir_signal_t *s, cz_ir_held_fn held, void *arg)
{
    if (!be)
        return -CZ_ENODEV;
    if (s->proto == CZ_IR_UNSUPPORTED)
        return -CZ_ENOSYS;
    bool raw = s->proto == CZ_IR_RAW;
    if (raw && (!s->raw || s->n < 1 || s->n > CZ_IR_MAX_RAW || total_us(s->raw, s->n) > 3000000))
        return -CZ_EINVAL;
    cz_mutex_lock(&tx_lock);
    u64 now = cz_time_us();
    if (now < tx_end + SEND_GAP_US)
        cz_sleep_us(tx_end + SEND_GAP_US - now);
    int r = 0;
    for (int k = 0;; k++) {
        const u32 *d = frame;
        u32 period, hz;
        int n, min = 1, duty = CZ_IR_DEFAULT_DUTY;
        if (raw) {
            d = s->raw;
            n = s->n & 1 ? s->n : s->n - 1;    /* a trailing space sends nothing */
            hz = s->hz;
            duty = s->duty;
            u32 t = (u32)total_us(d, n);
            period = CZ_MAX(t + SEND_GAP_US, RAW_HOLD_MS * 1000u);
            if (t > RAW_REPEAT_MAX_US)
                held = NULL;
        } else {
            n = cz_ir_encode(s, toggle, k > 0, frame, CZ_IR_MAX_RAW, &period, &min, &hz);
            if (n < 0) {
                r = n;
                break;
            }
        }
        u64 start = cz_time_us();
        r = be->tx(d, n, hz, duty);
        if (r < 0) {
            tx_errors++;
            CZ_LOGW(IR_TAG, "send failed (%d)", r);
            break;
        }
        now = cz_time_us();
        u64 next = start + period;
        if (k + 1 < min) {
            if (now < next)
                cz_sleep_us(next - now);
        } else if (!held || !held(arg, now < next ? (int)((next - now) / 1000) : 0)) {
            break;
        } else if (raw) {
            /* held: the next ones follow without the initial delay */
            do
                r = be->tx(d, n, hz, duty);
            while (r == 0 && held(arg, SEND_GAP_US / 1000));
            break;
        }
    }
    toggle = !toggle;
    tx_end = cz_time_us();
    nsent++;
    cz_mutex_unlock(&tx_lock);
    return r;
}

/* ---- files ------------------------------------------------------------------------ */
int cz_ir_load(const char *path, cz_ir_remote_t *out)
{
    char *t;
    size_t n;
    cz_stat_t st;
    memset(out, 0, sizeof(*out));
    int r = cz_stat(path, &st);
    if (r < 0)
        return r;
    if (st.size > 4u << 20)
        return -CZ_ENOSPC;
    r = cz_read_file(path, &t, &n);
    if (r < 0)
        return r;
    r = cz_ir_parse(t, n, out);
    free(t);
    return r;
}

int cz_ir_save(const char *path, const cz_ir_remote_t *rem)
{
    char tmp[CZ_PATH_MAX], *t;
    size_t n;
    if (snprintf(tmp, sizeof(tmp), "%s.new", path) >= (int)sizeof(tmp))
        return -CZ_EINVAL;
    int r = cz_ir_format(rem, &t, &n);
    if (r < 0)
        return r;
    r = cz_write_file(tmp, t, n);
    free(t);
    if (r == 0)
        r = cz_rename(tmp, path);
    if (r < 0)
        cz_unlink(tmp);
    return r;
}

/* ---- shell ------------------------------------------------------------------------- */
static u32 cap[CZ_IR_MAX_RAW];             /* `ir recv`, `ir test`: while the receiver is theirs */

static void print_signal(cz_tty_t *t, int n, bool raw)
{
    cz_ir_signal_t s;
    char b[80];
    if (cz_ir_learn(cap, n, &s) < 0) {
        cz_tty_printf(t, "noise (%d edges)\n", n);
    } else {
        cz_ir_describe(&s, b, sizeof(b));
        cz_tty_printf(t, "%s\n", b);
        cz_ir_signal_free(&s);
    }
    for (int i = 0; raw && i < n; i++)
        cz_tty_printf(t, "%u%s", (unsigned)cap[i], i + 1 == n || i % 16 == 15 ? "\n" : " ");
}

static int cmd_recv(cz_tty_t *t, int argc, char **argv)
{
    bool raw = argc > 2 && !strcmp(argv[2], "-r");
    int secs = argc > 2 + raw ? atoi(argv[2 + raw]) : 0;
    int r = cz_ir_rx_open();
    if (r < 0)
        return cz_shell_error(t, "ir", "receiver", r);
    cz_tty_printf(t, "waiting for a signal (Ctrl+C ends)\n");
    u64 end = secs > 0 ? cz_time_us() + (u64)secs * 1000000 : ~0ULL;
    int rc = 0;
    while (cz_time_us() < end) {
        if (cz_shell_interrupted(t)) {
            rc = 130;
            break;
        }
        int n = cz_ir_rx_read(cap, CZ_IR_MAX_RAW, 250);
        if (n >= 0)
            print_signal(t, n, raw);
    }
    cz_ir_rx_close();
    return rc;
}

static bool repeats_left(void *arg, int wait_ms)
{
    int *n = arg;
    if (--*n <= 0)
        return false;
    cz_sleep_ms((u32)wait_ms);
    return true;
}

static int cmd_send(cz_tty_t *t, int argc, char **argv)
{
    int proto = cz_ir_proto_find(argv[2]), count = 1, r;
    if (proto != CZ_IR_UNSUPPORTED) {
        if (argc < 5)
            return 2;
        cz_ir_signal_t s = { .proto = (u8)proto, .address = (u32)strtoul(argv[3], NULL, 0),
                             .command = (u32)strtoul(argv[4], NULL, 0) };
        if (argc > 5)
            count = CZ_CLAMP(atoi(argv[5]), 1, 100);
        r = cz_ir_send(&s, repeats_left, &count);
        return r < 0 ? cz_shell_error(t, "ir", "send", r) : 0;
    }
    char path[CZ_PATH_MAX];
    cz_ir_remote_t rem;
    r = cz_shell_path(t, argv[2], path, sizeof(path));
    if (r == 0)
        r = cz_ir_load(path, &rem);
    if (r < 0)
        return cz_shell_error(t, "ir", argv[2], r);
    int rc = 1, i;
    char b[80];
    for (i = 0; i < rem.n; i++) {
        if (argc < 4) {
            cz_ir_describe(&rem.b[i].sig, b, sizeof(b));
            cz_tty_printf(t, "%-20s %s\n", rem.b[i].name, b);
            rc = 0;
        } else if (!strcasecmp(rem.b[i].name, argv[3])) {
            if (argc > 4)
                count = CZ_CLAMP(atoi(argv[4]), 1, 100);
            r = cz_ir_send(&rem.b[i].sig, repeats_left, &count);
            rc = r < 0 ? cz_shell_error(t, "ir", "send", r) : 0;
            break;
        }
    }
    if (argc > 3 && i == rem.n)
        cz_tty_printf(t, "ir: %s has no button '%s'\n", argv[2], argv[3]);
    cz_ir_remote_free(&rem);
    return rc;
}

/* Transmitter to receiver, reflected by a hand or paper in front of the device. */
static int cmd_test(cz_tty_t *t)
{
    int r = cz_ir_rx_open();
    if (r < 0)
        return cz_shell_error(t, "ir", "receiver", r);
    cz_ir_signal_t s = { .proto = CZ_IR_NEC, .address = 0x5A, .command = 0xA5 }, o;
    int n = 0;
    bool ok = false;
    r = cz_ir_send(&s, NULL, NULL);
    if (r == 0)
        n = cz_ir_rx_read(cap, CZ_IR_MAX_RAW, 200);
    cz_ir_rx_close();
    if (r < 0)
        return cz_shell_error(t, "ir", "send", r);
    if (n > 0 && cz_ir_learn(cap, n, &o) == 0) {
        ok = o.proto == s.proto && o.address == s.address && o.command == s.command;
        cz_ir_signal_free(&o);
    }
    cz_tty_printf(t, "sent NEC 0x5A 0xA5, received %s (%d edges)\n",
                  ok ? "the same" : n > 0 ? "something else" : "nothing", CZ_MAX(n, 0));
    return ok ? 0 : 1;
}

/* ir ac BRAND on|off MODE TEMP FAN */
static int cmd_ac(cz_tty_t *t, int argc, char **argv)
{
    char text[64];
    cz_ir_ac_t ac;
    cz_ir_signal_t s;
    if (argc != 7)
        return 2;
    snprintf(text, sizeof(text), "%s %s %s %s %s", argv[2], argv[3], argv[4], argv[5], argv[6]);
    if (cz_ir_ac_parse(text, strlen(text), &ac) < 0)
        return 2;
    int r = cz_ir_ac_encode(&ac, false, &s);
    if (r == 0) {
        r = cz_ir_send(&s, NULL, NULL);
        cz_ir_signal_free(&s);
    }
    if (r < 0)
        cz_tty_printf(t, "ir: %s\n", strerror(-r));
    return r < 0;
}

static int cmd_ir(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "info";
    int rc = 2;
    if (!be) {
        cz_tty_printf(t, "ir: no infrared on this device\n");
        return 1;
    }
    if (!strcmp(sub, "info")) {
        cz_ir_info_t i;
        cz_ir_info(&i);
        cz_tty_printf(t, "ir        %s, receiver %s\nsent      %u (%u errors)\nreceived  %u (%u edges)\n", i.name,
                      i.rx_open ? "on" : "off", (unsigned)i.sent, (unsigned)i.tx_errors, (unsigned)i.received,
                      (unsigned)i.edges);
        return 0;
    }
    if (!strcmp(sub, "recv"))
        rc = cmd_recv(t, argc, argv);
    else if (!strcmp(sub, "send") && argc > 2)
        rc = cmd_send(t, argc, argv);
    else if (!strcmp(sub, "ac"))
        rc = cmd_ac(t, argc, argv);
    else if (!strcmp(sub, "test"))
        rc = cmd_test(t);
    if (rc == 2) {
        cz_tty_printf(t, "usage: ir [info]                       state\n"
                         "       ir recv [-r] [SECONDS]          show received signals (-r: durations in us)\n"
                         "       ir send PROTOCOL ADDR CMD [N]   send (N: frames of a held key); protocols:\n"
                         "                                      ");
        for (int i = CZ_IR_NEC; i < CZ_IR_PROTO_COUNT; i++)
            cz_tty_printf(t, " %s", cz_ir_proto_name(i));
        cz_tty_printf(t, "\n       ir send FILE.ir [BUTTON [N]]    send a button of a file, or list them\n"
                         "       ir ac BRAND on|off MODE TEMP FAN   air conditioner: daikin mitsubishi panasonic\n"
                         "                                       hitachi fujitsu toshiba sharp mhi;\n"
                         "                                       auto|cool|heat|dry|fan  auto|low|mid|high\n"
                         "       ir test                         send and receive the reflection\n");
    }
    return rc;
}
CZ_SHELL_CMD(ir, "ir [info|recv|send|ac|test] - infrared remote control", cmd_ir);
