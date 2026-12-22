/* PV Bluetooth: raw HCI H4 byte rings (struct czpv_bt) <-> controller.
 *
 * With the bt agent's simulator (emu/sim/bt, CZEMU_HAVE_BT_SIM) every byte
 * goes through bt_sim_input()/bt_sim_output() and bt_sim_tick().  Without it
 * a minimal stub controller answers the init sequence (HCI Reset, version,
 * BD_ADDR, buffer sizes) and rejects everything else. */
#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

#ifdef CZEMU_HAVE_BT_SIM
#include "bt_sim.h"
#include "aac_dec.h"
#include <pthread.h>
#endif

#define BT_AUDIO_FRAMES 48000   /* 1 s of decoded A2DP audio buffered for the host */

struct czemu_bt {
    czemu_t *e;
    volatile struct czpv_bt *bt;
    volatile uint8_t *h2g, *g2h;
    uint8_t pend[4096];      /* controller -> guest bytes not yet written */
    size_t npend;
#ifndef CZEMU_HAVE_BT_SIM
    uint8_t pkt[1100];       /* H4 parser */
    size_t plen;
#endif
    uint32_t last_powered;
#ifdef CZEMU_HAVE_BT_SIM
    pthread_mutex_t alock;
    int16_t *abuf;           /* stereo S16 ring of decoded headphone audio */
    size_t ahead, atail;
    int arate, ach;
    char cmd[96];            /* czemu_bt_command: run by the poll thread */
    int  cmd_state;          /* 0 none, 1 waiting, 2 done, 3 failed */
#endif
};

#ifdef CZEMU_HAVE_BT_SIM
static czemu_t *g_bt_log_emu;
static void sim_logger(const char *line)
{
    if (g_bt_log_emu)
        czemu_logf(g_bt_log_emu, "bt-sim: %s", line);
}
#endif

#ifndef CZEMU_HAVE_BT_SIM
static void out(czemu_bt_t *b, const uint8_t *d, size_t n)
{
    if (b->npend + n > sizeof(b->pend))
        n = sizeof(b->pend) - b->npend;
    memcpy(b->pend + b->npend, d, n);
    b->npend += n;
}
#endif

static void flush_out(czemu_bt_t *b)
{
    if (!b->npend)
        return;
    size_t w = czemu_byte_ring_write(&b->bt->h2g, b->h2g, b->pend, b->npend);
    memmove(b->pend, b->pend + w, b->npend - w);
    b->npend -= w;
}

#ifndef CZEMU_HAVE_BT_SIM
static void cmd_complete(czemu_bt_t *b, uint16_t op, uint8_t status, const uint8_t *ret, size_t rl)
{
    uint8_t ev[260] = {0x04, 0x0e, (uint8_t)(4 + rl), 1, (uint8_t)op, (uint8_t)(op >> 8), status};
    memcpy(ev + 7, ret, rl);
    out(b, ev, 7 + rl);
}

static void cmd_status(czemu_bt_t *b, uint16_t op, uint8_t status)
{
    uint8_t ev[] = {0x04, 0x0f, 4, status, 1, (uint8_t)op, (uint8_t)(op >> 8)};
    out(b, ev, sizeof(ev));
}

static void stub_command(czemu_bt_t *b, uint16_t op)
{
    uint8_t r[64];
    memset(r, 0, sizeof(r));
    uint16_t ogf = op >> 10;
    switch (op) {
    case 0x0c03:                       /* Reset */
        cmd_complete(b, op, 0, NULL, 0);
        czemu_logf(b->e, "bt(stub): HCI Reset");
        return;
    case 0x1001:                       /* Read Local Version Information */
        r[0] = 0x09; r[3] = 0x09; r[4] = 0x0f;   /* HCI 5.0, Broadcom */
        cmd_complete(b, op, 0, r, 8);
        return;
    case 0x1002:                       /* Read Local Supported Commands */
        cmd_complete(b, op, 0, r, 64);
        return;
    case 0x1003:                       /* Read Local Supported Features */
        r[4] = 0x60;                   /* LE supported (controller) + BR/EDR */
        cmd_complete(b, op, 0, r, 8);
        return;
    case 0x1005:                       /* Read Buffer Size */
        r[0] = 0xfd; r[1] = 0x03; r[2] = 64; r[3] = 8; r[5] = 1;
        cmd_complete(b, op, 0, r, 7);
        return;
    case 0x1009: {                     /* Read BD_ADDR: 02:43:5A:B7:00:01 */
        static const uint8_t addr[6] = {0x01, 0x00, 0xb7, 0x5a, 0x43, 0x02};
        cmd_complete(b, op, 0, addr, 6);
        return;
    }
    case 0x2002:                       /* LE Read Buffer Size */
        r[0] = 0xfb; r[2] = 8;
        cmd_complete(b, op, 0, r, 3);
        return;
    default:
        break;
    }
    if (ogf == 0x03 || ogf == 0x3f)    /* controller settings / vendor: accept */
        cmd_complete(b, op, 0, NULL, 0);
    else if (ogf == 0x01)              /* link control (inquiry, connect): no radio here */
        cmd_status(b, op, 0x01);
    else
        cmd_complete(b, op, 0x01, NULL, 0);
}

static void stub_input(czemu_bt_t *b, const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (b->plen < sizeof(b->pkt))
            b->pkt[b->plen++] = d[i];
        else
            b->plen = 0;
        uint8_t t = b->pkt[0];
        size_t need;
        if (t == 0x01)
            need = b->plen >= 4 ? 4u + b->pkt[3] : 0;
        else if (t == 0x02)
            need = b->plen >= 5 ? 5u + (size_t)(b->pkt[3] | b->pkt[4] << 8) : 0;
        else if (t == 0x03)
            need = b->plen >= 4 ? 4u + b->pkt[3] : 0;
        else {
            b->plen = 0;               /* resync on garbage */
            continue;
        }
        if (need && b->plen >= need) {
            if (t == 0x01)
                stub_command(b, (uint16_t)(b->pkt[1] | b->pkt[2] << 8));
            b->plen = 0;
        }
    }
}
#endif

czemu_bt_t *czemu_bt_new(czemu_t *e)
{
    czemu_bt_t *b = calloc(1, sizeof(*b));
    b->e = e;
    b->bt = (volatile struct czpv_bt *)(e->pv + CZPV_OFF_BT);
    b->h2g = e->pv + CZPV_OFF_BT_H2G;
    b->g2h = e->pv + CZPV_OFF_BT_G2H;
#ifdef CZEMU_HAVE_BT_SIM
    czemu_logf(e, "bt: using controller simulator (emu/sim/bt)");
    pthread_mutex_init(&b->alock, NULL);
    b->abuf = calloc(BT_AUDIO_FRAMES * 2, sizeof(int16_t));
    if (e->cfg.verbose || getenv("CZ_BT_TRACE")) {
        g_bt_log_emu = e;
        bt_sim_set_logger(sim_logger);
    }
#else
    czemu_logf(e, "bt: emu/sim/bt not built, using stub controller");
#endif
#ifdef CZEMU_HAVE_BT_SIM
    bt_sim_set_aac(sim_aac_decoder());
#endif
    czemu_bt_reset(b);
    return b;
}

#ifdef CZEMU_HAVE_BT_SIM
/* "connect BT", "drop LE", "report LE 01020004": simulated devices by the first letters of their name */
static int run_command(const char *s)
{
    char what[16], name[16], hex[65] = "";
    uint8_t rep[32];
    size_t n = 0;
    if (sscanf(s, "%15s %15s %64s", what, name, hex) < 2)
        return -1;
    if (!strcmp(what, "connect"))
        return bt_sim_remote_connect(name);
    if (!strcmp(what, "drop"))
        return bt_sim_link_drop(name, 0x08);
    for (unsigned v; n < sizeof(rep) && sscanf(hex + 2 * n, "%2x", &v) == 1; n++)
        rep[n] = (uint8_t)v;
    return !strcmp(what, "report") && n ? bt_sim_hid_report(name, rep, n) : -1;
}
#endif

int czemu_bt_run(czemu_bt_t *b, const char *cmd)
{
    int st = 3;
#ifdef CZEMU_HAVE_BT_SIM
    pthread_mutex_lock(&b->alock);
    snprintf(b->cmd, sizeof(b->cmd), "%s", cmd);
    b->cmd_state = 1;
    pthread_mutex_unlock(&b->alock);
    for (int i = 0; i < 500; i++) {
        pthread_mutex_lock(&b->alock);
        st = b->cmd_state;
        pthread_mutex_unlock(&b->alock);
        if (st != 1)
            break;
        usleep(2000);
    }
#else
    (void)b;
    (void)cmd;
#endif
    return st == 2 ? 0 : -1;
}

void czemu_bt_reset(czemu_bt_t *b)
{
    volatile struct czpv_bt *bt = b->bt;
    WR32(&bt->h2g.head, 0);
    WR32(&bt->h2g.tail, 0);
    WR32(&bt->g2h.head, 0);
    WR32(&bt->g2h.tail, 0);
    WR32(&bt->h2g.size, CZPV_BT_RING_BYTES);
    WR32(&bt->g2h.size, CZPV_BT_RING_BYTES);
    b->npend = 0;
#ifdef CZEMU_HAVE_BT_SIM
    bt_sim_reset();
#else
    b->plen = 0;
#endif
}

void czemu_bt_poll(czemu_bt_t *b, uint64_t now)
{
    uint8_t buf[1024];
    size_t n;
    uint32_t powered = RD32(&b->bt->powered);
    if (powered != b->last_powered) {
        if (b->e->cfg.verbose)
            czemu_logf(b->e, "bt: controller %s", powered ? "powered" : "off");
#ifdef CZEMU_HAVE_BT_SIM
        if (powered && !b->last_powered)
            bt_sim_reset();          /* power cycle; remote devices keep their bonds */
#endif
        b->npend = 0;                /* stale controller output of the previous session */
        b->last_powered = powered;
    }
    if (!powered) {                  /* controller off: discard guest bytes, send nothing */
        while (czemu_byte_ring_read(&b->bt->g2h, b->g2h, buf, sizeof(buf)) > 0)
            ;
        return;
    }
    while ((n = czemu_byte_ring_read(&b->bt->g2h, b->g2h, buf, sizeof(buf))) > 0) {
#ifdef CZEMU_HAVE_BT_SIM
        bt_sim_input(buf, n);
#else
        stub_input(b, buf, n);
#endif
    }
#ifdef CZEMU_HAVE_BT_SIM
    bt_sim_tick(now);
    pthread_mutex_lock(&b->alock);
    if (b->cmd_state == 1)
        b->cmd_state = run_command(b->cmd) == 0 ? 2 : 3;
    pthread_mutex_unlock(&b->alock);
    while (b->npend < sizeof(b->pend) &&
           (n = bt_sim_output(b->pend + b->npend, sizeof(b->pend) - b->npend)) > 0)
        b->npend += n;
    /* decoded audio of the simulated headphones -> host playback buffer */
    if (b->abuf) {
        bt_sim_stats_t st;
        bt_sim_get_stats(&st);
        int16_t pcm[2048];
        size_t fr;
        int ch = st.sbc_channels == 1 ? 1 : 2;
        while ((fr = bt_sim_audio_read(pcm, sizeof(pcm) / 2 / sizeof(int16_t))) > 0) {
            pthread_mutex_lock(&b->alock);
            b->arate = st.sbc_rate ? (int)st.sbc_rate : 44100;
            b->ach = 2;
            for (size_t i = 0; i < fr; i++) {
                if (b->ahead - b->atail >= BT_AUDIO_FRAMES)
                    b->atail++;      /* nobody listening: drop the oldest */
                size_t k = (b->ahead % BT_AUDIO_FRAMES) * 2;
                b->abuf[k] = pcm[i * (size_t)ch];
                b->abuf[k + 1] = pcm[i * (size_t)ch + (size_t)(ch - 1)];
                b->ahead++;
            }
            pthread_mutex_unlock(&b->alock);
        }
    }
#else
    (void)now;
#endif
    flush_out(b);
}

size_t czemu_bt_audio_read_frames(czemu_bt_t *b, int16_t *dst, size_t max_frames, int *rate)
{
#ifdef CZEMU_HAVE_BT_SIM
    if (!b || !b->abuf)
        return 0;
    pthread_mutex_lock(&b->alock);
    size_t n = b->ahead - b->atail;
    if (n > max_frames)
        n = max_frames;
    for (size_t i = 0; i < n; i++) {
        size_t k = ((b->atail + i) % BT_AUDIO_FRAMES) * 2;
        dst[i * 2] = b->abuf[k];
        dst[i * 2 + 1] = b->abuf[k + 1];
    }
    b->atail += n;
    if (rate)
        *rate = b->arate;
    pthread_mutex_unlock(&b->alock);
    return n;
#else
    (void)b; (void)dst; (void)max_frames; (void)rate;
    return 0;
#endif
}

size_t czemu_bt_audio_avail_frames(czemu_bt_t *b, int *rate)
{
#ifdef CZEMU_HAVE_BT_SIM
    if (!b || !b->abuf)
        return 0;
    pthread_mutex_lock(&b->alock);
    size_t n = b->ahead - b->atail;
    if (rate)
        *rate = b->arate;
    pthread_mutex_unlock(&b->alock);
    return n;
#else
    (void)b; (void)rate;
    return 0;
#endif
}

void czemu_bt_free(czemu_bt_t *b)
{
#ifdef CZEMU_HAVE_BT_SIM
    if (g_bt_log_emu == b->e) {
        bt_sim_set_logger(NULL);
        g_bt_log_emu = NULL;
    }
    free(b->abuf);
#endif
    free(b);
}
