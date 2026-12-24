/* See fake_sd.h.  Implements cz_sdhost_ops / cz_sdhci_ops. */
#include "sd_priv.h"
#include "fake_sd.h"
#include <cz/fs_sd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

fake_card_t *fake_slot;
int fake_pull_in, fake_errors, fake_partial;
u32 fake_cmds, fake_unknown;
static u32 next_rca = 0x1234;

int fake_card_load(fake_card_t *c, const char *img, u32 serial)
{
    memset(c, 0, sizeof(*c));
    FILE *f = fopen(img, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    c->mem = malloc((size_t)n);
    size_t got = fread(c->mem, 1, (size_t)n, f);
    fclose(f);
    c->blocks = (u64)n / 512;
    c->serial = serial;
    return got == (size_t)n ? 0 : -1;
}

void fake_card_free(fake_card_t *c) { free(c->mem); c->mem = NULL; }

void fake_insert(fake_card_t *c)
{
    fake_slot = c;
    if (c) {
        c->state = 0;               /* power-on reset: no RCA */
        c->rca = 0;
        c->acmd = false;
    }
}

static int f_init(sd_host_t *h) { h->base_clk = 250000000; h->clock = 400000; h->width = 1; return 0; }
static void f_shutdown(sd_host_t *h) { (void)h; }
static u32 f_clock(sd_host_t *h, u32 hz) { return h->clock = hz; }
static void f_width(sd_host_t *h, int b) { h->width = b; }
static void f_hs(sd_host_t *h, bool on) { (void)h; (void)on; }
static void f_gate(sd_host_t *h, bool on) { h->gated = !on; }
static void f_reset(sd_host_t *h) { (void)h; }

static int f_cmd(sd_host_t *h, sd_cmd_t *cmd)
{
    fake_card_t *c = fake_slot;
    fake_cmds++;
    if (h->gated) {
        printf("FAIL command %d with the clock off\n", cmd->idx);
        fake_unknown++;
    }
    if (!c)
        return cmd->rsp == SD_RSP_NONE ? 0 : -CZ_ETIMEDOUT;
    bool acmd = c->acmd;
    c->acmd = false;
    u32 st = ((u32)(c->state < 0 ? 0 : c->state) << 9) | (1u << 8);
    cmd->resp[0] = st;
    switch (cmd->idx) {
    case 0:
        c->state = 0;
        c->rca = 0;
        return 0;
    case 8:
        cmd->resp[0] = cmd->arg;
        return c->state == 0 ? 0 : -CZ_ETIMEDOUT;
    case 55:
        if ((cmd->arg >> 16) != c->rca)
            return -CZ_ETIMEDOUT;
        c->acmd = true;
        return 0;
    case 41:
        if (!acmd || c->state > 1)
            return -CZ_ETIMEDOUT;
        c->state = 1;
        cmd->resp[0] = 0xC0FF8000u;
        return 0;
    case 2:
        if (c->state != 1)
            return -CZ_ETIMEDOUT;
        c->state = 2;
        memset(cmd->resp, 0, 16);
        cmd->resp[3] = 0x03464b43u;
        cmd->resp[1] = c->serial >> 8;
        cmd->resp[0] = c->serial << 24;
        return 0;
    case 3:
        if (c->state != 2 && c->state != 3)
            return -CZ_ETIMEDOUT;
        c->state = 3;
        c->rca = next_rca++;
        cmd->resp[0] = c->rca << 16;
        return 0;
    case 9: {
        if (c->state != 3 || (cmd->arg >> 16) != c->rca)
            return -CZ_ETIMEDOUT;
        u32 csize = (u32)(c->blocks >> 10) - 1;
        memset(cmd->resp, 0, 16);
        cmd->resp[3] = 1u << 30;                /* CSD version 2 */
        cmd->resp[1] = (csize & 0xFFFF) << 16;  /* bits 63..48 */
        cmd->resp[2] = csize >> 16;
        return 0;
    }
    case 7:
        if (c->state != 3 || (cmd->arg >> 16) != c->rca)
            return -CZ_ETIMEDOUT;
        c->state = 4;
        return 0;
    case 13:
        return c->rca && (cmd->arg >> 16) == c->rca ? 0 : -CZ_ETIMEDOUT;
    case 12: case 16:
        return c->state == 4 ? 0 : -CZ_ETIMEDOUT;
    case 51:
        if (!acmd || c->state != 4)
            return -CZ_ETIMEDOUT;
        memset(cmd->buf, 0, 8);
        ((u8 *)cmd->buf)[0] = 2;
        ((u8 *)cmd->buf)[1] = 5;
        return 0;
    case 6:
        if (c->state != 4)
            return -CZ_ETIMEDOUT;
        if (cmd->data) {
            memset(cmd->buf, 0, 64);
            ((u8 *)cmd->buf)[13] = 2;
            ((u8 *)cmd->buf)[16] = 1;
        }
        return 0;
    case 17: case 18: case 24: case 25: {
        if (c->state != 4)                       /* exchanged a moment ago: it does not listen */
            return -CZ_ETIMEDOUT;
        bool wr = cmd->idx >= 24;
        if ((u64)cmd->arg + cmd->blocks > c->blocks) {
            fake_unknown++;
            cmd->resp[0] |= 1u << 31;
            return 0;
        }
        u32 n = cmd->blocks;
        bool pulled = fake_pull_in && --fake_pull_in == 0;
        if (pulled)
            n = CZ_MIN(n, (u32)fake_partial);
        else if (fake_errors) {
            fake_errors--;
            return -CZ_EIO;
        }
        if (wr) {
            memcpy(c->mem + (u64)cmd->arg * 512, cmd->buf, (size_t)n * 512);
            c->writes += n;
        } else {
            memcpy(cmd->buf, c->mem + (u64)cmd->arg * 512, (size_t)n * 512);
        }
        if (pulled) {
            fake_insert(NULL);
            return -CZ_ETIMEDOUT;
        }
        return 0;
    }
    default:
        printf("FAIL unexpected CMD%d\n", cmd->idx);
        fake_unknown++;
        return -CZ_ETIMEDOUT;
    }
}

const sd_host_ops_t cz_sdhost_ops = {
    .name = "fake", .init = f_init, .shutdown = f_shutdown, .cmd = f_cmd, .set_clock = f_clock,
    .set_bus_width = f_width, .set_high_speed = f_hs, .gate = f_gate, .reset_lines = f_reset,
};
const sd_host_ops_t cz_sdhci_ops = {
    .name = "fake2", .init = f_init, .shutdown = f_shutdown, .cmd = f_cmd, .set_clock = f_clock,
    .set_bus_width = f_width, .set_high_speed = f_hs, .gate = f_gate, .reset_lines = f_reset,
};

/* sd_util.c */
sd_wstat_t sd_wstats[SDW_NSITES];
const char *const sd_wsite_names[SDW_NSITES] = { "cmd", "busy", "xfer", "pio", "ready" };
void sd_wstat_note(int site, u64 t0, bool slept) { (void)site; (void)t0; (void)slept; }
void sd_host_irq_info(sd_irq_info_t *o) { memset(o, 0, sizeof(*o)); }
void sd_host_irq_use(int mode) { (void)mode; }
bool sd_dma_available(void) { return false; }
void sd_dma_restore(void) {}
