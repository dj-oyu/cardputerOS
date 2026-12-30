/* The DMA control-block ring of v3d_chain.c: blocks, constants and branches.
 *
 * A wait is a branch: a control block copies a status byte into byte 1 of
 * the next block's source address, so that one reads row <byte> of a 64 KiB
 * table whose entries are control-block addresses ("go on", "wait", ...).
 * The wait block is one word into the PWM FIFO, paced by DREQ 5, then back to
 * the read.  Counting uses a 256-byte table the same way (byte 0 patched).
 * Measured building blocks: `v3d dmaprobe 1..6`. */
#pragma once
#include <cz/types.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <string.h>

/* ---- registers (bus addresses) ------------------------------------------- */
#define V3D_R(off)    CZ_PERIPH_BUS(0x00C00000u + (off))
#define V3D_L2CACTL   0x020u
#define V3D_SLCACTL   0x024u
#define V3D_CT0EA     0x108u
#define V3D_CT1EA     0x10cu
#define V3D_CT0CA     0x110u
#define V3D_CT1CA     0x114u
#define V3D_BFC       0x134u
#define V3D_RFC       0x138u
#define V3D_BPOA      0x308u
#define V3D_BPOS      0x30cu
#define SPI_R(off)    CZ_PERIPH_BUS(0x00204000u + (off))
#define SPI_CS_       0x00u
#define SPI_FIFO_     0x04u
#define SPI_CLK_      0x08u
#define SPI_DLEN_     0x0Cu
#define SPI_CLEAR     (3u << 4)
#define SPI_TA        (1u << 7)
#define SPI_DMAEN     (1u << 8)
#define SPI_ADCS      (1u << 11)
#define GPSET0        CZ_PERIPH_BUS(0x0020001Cu)
#define GPCLR0        CZ_PERIPH_BUS(0x00200028u)
#define PWM_OFF       0x0020C000u
#define PWM_FIF1_BUS  CZ_PERIPH_BUS(PWM_OFF + 0x18u)

/* ---- building the ring ------------------------------------------------------ */
#define MAX_CB     256u
#define MAX_K      192u
#define MAX_BR     32u
#define NPARTS     8u               /* swap / SPI pieces of a frame */
#define PACE_HZ    20000u           /* a waiting branch looks again every 50 us */
#define CMD_RAMWR  0x2C000000u      /* NOP NOP NOP RAMWR: the FIFO sends byte 0 first */

enum { COND_GE1, COND_BIT7_CLEAR, COND_EQ1, COND_READY };
#define COND_GE(n) (0x100u | (n))   /* v >= n */

typedef struct {
    u32 col, cond;
    u16 c_idx;                      /* the block whose next the table sets   */
    u16 yes, no;                    /* targets (cb index)                    */
    u16 end;                        /* COND_READY: taken for values above 1  */
} branch_t;

typedef struct {
    cz_dma_cb_t *cb;
    bool  link[MAX_CB];             /* next = the following block            */
    u32   n, side;                  /* main ring grows up, side blocks down  */
    u32  *k;                        /* constant words                        */
    u32   nk;
    u8   *tab;                      /* 64 KiB, 64 KiB aligned: branch rows   */
    branch_t br[MAX_BR];
    u32   nbr;
    bool  full;
} ring_t;

static u32 bus(const void *p) { return CZ_PHYS_TO_BUS(p); }

static u16 cb_add(ring_t *r, u32 ti, u32 src, u32 dst, u32 len)
{
    if (r->n >= r->side) {
        r->full = true;
        return 0;
    }
    const u16 i = (u16)r->n++;
    cz_dma_cb_setup(&r->cb[i], ti | CZ_DMA_TI_WAIT_RESP, src, dst, len, NULL);
    r->link[i] = true;
    return i;
}

static u16 cb_side(ring_t *r, u32 ti, u32 src, u32 dst, u32 len, const cz_dma_cb_t *next)
{
    if (r->side <= r->n + 1u) {
        r->full = true;
        return 0;
    }
    const u16 i = (u16)--r->side;
    cz_dma_cb_setup(&r->cb[i], ti | CZ_DMA_TI_WAIT_RESP, src, dst, len, next);
    return i;
}

static u32 konst(ring_t *r, u32 v)
{
    if (r->nk >= MAX_K) {
        r->full = true;
        return bus(&r->k[0]);
    }
    r->k[r->nk] = v;
    return bus(&r->k[r->nk++]);
}

static void wr(ring_t *r, u32 reg_bus, u32 v) { cb_add(r, 0, konst(r, v), reg_bus, 4); }

/* Read a 32-bit register (or RAM word) into a scratch word, take byte `b`
 * of it as a table row, and jump.  `wait` true: "no" is a paced retry of
 * this same read; else yes/no are given (cb indices, no == 0xFFFF = the
 * following block).  Returns the block that reads src_bus. */
static u16 branch(ring_t *r, u32 src_bus, u32 b, u32 cond, bool wait, u16 yes, u16 no)
{
    if (r->nbr >= MAX_BR) {
        r->full = true;
        return 0;
    }
    branch_t *br = &r->br[r->nbr];
    br->col = r->nbr++;
    br->cond = cond;
    const u32 scratch = konst(r, 0);
    const u16 a0 = cb_add(r, 0, src_bus, scratch, 4);
    const u16 a = cb_add(r, 0, scratch + b, 0, 1);
    const u16 bb = cb_add(r, 0, bus(r->tab) + br->col * 4u, 0, 4);
    const u32 to = konst(r, 0), from = konst(r, 0);      /* in this order with every compiler */
    const u16 c = cb_add(r, 0, from, to, 4);
    r->cb[a].dest_ad = bus(&r->cb[bb].source_ad) + 1u;
    r->cb[bb].dest_ad = bus(&r->cb[c].nextconbk);
    r->link[c] = false;
    br->c_idx = c;
    if (wait) {
        br->yes = 0xFFFFu;          /* the block after c */
        br->no = cb_side(r, CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_PWM),
                         konst(r, 0), PWM_FIF1_BUS, 4, &r->cb[a0]);
    } else {
        br->yes = yes;
        br->no = no;
    }
    return a0;
}

static bool cond_true(u32 cond, u32 v)
{
    if (cond & 0x100u)
        return v >= (cond & 0xFFu);
    return cond == COND_GE1 || cond == COND_READY ? v >= 1u : cond == COND_BIT7_CLEAR ? !(v & 0x80u) : v == 1u;
}

static void ring_finish(ring_t *r)
{
    for (u32 i = 0; i + 1u < r->n; i++)
        if (r->link[i])
            r->cb[i].nextconbk = bus(&r->cb[i + 1u]);
    for (u32 j = 0; j < r->nbr; j++) {
        const branch_t *br = &r->br[j];
        const u16 yes = br->yes == 0xFFFFu ? (u16)(br->c_idx + 1u) : br->yes;
        const u16 no = br->no == 0xFFFFu ? (u16)(br->c_idx + 1u) : br->no;
        const u32 ty = bus(&r->cb[yes]), tn = bus(&r->cb[no]);
        for (u32 v = 0; v < 256u; v++) {
            const u32 t = br->cond == COND_READY && v > 1u ? bus(&r->cb[br->end])
                        : cond_true(br->cond, v) ? ty : tn;
            memcpy(&r->tab[v * 256u + br->col * 4u], &t, 4);
        }
    }
}
