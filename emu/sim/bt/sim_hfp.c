/* Hands-free unit of the simulated headphones: RFCOMM server on one channel,
 * and the AT commands a headset sends to set the service level connection up.
 * It checks frame check sequences and credits (errors).  Plain C99. */
#include "sim_hfp.h"
#include <stdio.h>
#include <string.h>

static uint8_t crc(const uint8_t *p, size_t n)
{
    uint8_t c = 0xFF;
    for (size_t i = 0; i < n; i++)
        for (int b = 0; b < 8; b++) {
            int x = (c ^ (p[i] >> b)) & 1;
            c = (uint8_t)(c >> 1 ^ (x ? 0xE0 : 0));
        }
    return (uint8_t)~c;
}

static void out(sim_hfp_t *f, int dlci, int cr, uint8_t ctrl, int credits, const uint8_t *d, size_t n)
{
    uint8_t b[140];
    size_t o = 0;
    b[o++] = (uint8_t)(dlci << 2 | (cr ^ f->init) << 1 | 1);       /* cr as the responder sends it */
    b[o++] = ctrl;
    b[o++] = (uint8_t)(n << 1 | 1);
    if (credits >= 0)
        b[o++] = (uint8_t)credits;
    if (n)
        memcpy(b + o, d, n);
    o += n;
    b[o] = crc(b, (ctrl & 0xEF) == 0xEF ? 2 : 3);
    f->send(f->ctx, b, o + 1);
}

static void at(sim_hfp_t *f, const char *s)
{
    if (f->credits <= 0)
        f->errors++;
    f->credits--;
    int g = f->given < 3 ? 5 : -1;                          /* some credits now and then */
    if (g > 0)
        f->given += g;
    out(f, f->dlci, 0, g > 0 ? 0xFF : 0xEF, g, (const uint8_t *)s, strlen(s));
}

static const char *const script[] = { "AT+BRSF=127\r", "AT+CIND=?\r", "AT+CIND?\r", "AT+CMER=3,0,0,1\r", "AT+CLIP=1\r",
                                      "AT+NREC=0\r", "AT+VGS=9\r" };
#define NSCRIPT ((int)(sizeof(script) / sizeof(script[0])))

static void line(sim_hfp_t *f, const char *s)
{
    int a, b;
    if (!strcmp(s, "OK") && f->step < NSCRIPT) {
        if (++f->step < NSCRIPT)
            at(f, script[f->step]);
    } else if (!strcmp(s, "ERROR")) {
        f->errors++;
    } else if (sscanf(s, "+CIEV: %d,%d", &a, &b) == 2 && a == 2) {
        f->call = b;
    }
}

void sim_hfp_open(sim_hfp_t *f)
{
    f->dlci = f->ll = f->given = f->credits = f->call = f->errors = 0;
    f->step = -1;
    f->init = 0;
}

void sim_hfp_start(sim_hfp_t *f)
{
    f->init = 1;
    out(f, 0, 0, 0x3F, -1, NULL, 0);
}

void sim_hfp_rx(sim_hfp_t *f, const uint8_t *p, size_t n)
{
    if (n < 4)
        return;
    int dlci = p[0] >> 2;
    size_t l = p[2] >> 1, o = 3;
    int uih = (p[1] & 0xEF) == 0xEF;
    if (dlci && p[1] == 0xFF)
        l++;
    if (!(p[2] & 1) || o + l + 1 != n || crc(p, uih ? 2 : 3) != p[n - 1]) {
        f->errors++;
        return;
    }
    if (((p[0] >> 1) & 1) != (p[1] == 0x73 ? f->init : !f->init))
        f->errors++;                                        /* C/R bit */
    if (p[1] == 0x73 && f->init) {                          /* UA */
        if (!dlci) {
            static const uint8_t pn[10] = { 0x83, 0x11, 6, 0xF0, 7, 0, 0xF4, 0x03, 0, 2 };
            out(f, 0, 0, 0xEF, -1, pn, 10);
            f->given = 2;
        } else {
            f->dlci = dlci;
            f->step = 0;
            at(f, script[0]);
        }
    } else if (f->init && uih && !dlci && l == 10 && p[3] == 0x81) {
        if (p[6] != 0xE0 || p[9] != 127)
            f->errors++;
        f->credits = p[12];
        out(f, 6, 0, 0x3F, -1, NULL, 0);
    } else if (p[1] == 0x3F) {                                     /* SABM */
        if (dlci == 0 || dlci == SIM_HFP_CHANNEL << 1) {
            out(f, dlci, 1, 0x73, -1, NULL, 0);
            if (dlci) {
                const uint8_t msc[4] = { 0xE3, 0x05, (uint8_t)(dlci << 2 | 3), 0x8D };
                f->dlci = dlci;
                out(f, 0, 0, 0xEF, -1, msc, 4);
                f->step = 0;
                at(f, script[0]);
            }
        } else {
            out(f, dlci, 1, 0x1F, -1, NULL, 0);
        }
    } else if (uih && !dlci && l >= 2) {
        if (p[3] == 0x83 && l == 10) {                      /* PN */
            uint8_t r[10];
            memcpy(r, p + 3, 10);
            f->credits = r[9];
            r[0] = 0x81;
            r[3] = 0xE0;
            r[9] = 2;                                       /* few, so that the host has to count */
            f->given = 2;
            out(f, 0, 0, 0xEF, -1, r, 10);
        } else if (p[3] == 0xE3) {                          /* MSC */
            uint8_t r[4] = { 0xE1, 0x05, p[5], p[6] };
            out(f, 0, 0, 0xEF, -1, r, 4);
        }
    } else if (uih && dlci == f->dlci) {
        if (p[1] == 0xFF) {
            f->credits += p[o++];
            l--;
        }
        if (l && --f->given < 0)
            f->errors++;
        for (; l; l--, o++) {
            if (p[o] == '\r' || p[o] == '\n') {
                f->line[f->ll] = 0;
                if (f->ll)
                    line(f, f->line);
                f->ll = 0;
            } else if (f->ll < (int)sizeof(f->line) - 1) {
                f->line[f->ll++] = (char)p[o];
            }
        }
        if (f->given < 3) {
            f->given += 5;
            out(f, dlci, 0, 0xFF, 5, NULL, 0);
        }
    }
}
