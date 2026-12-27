/* tests/host/v3d/mock_regs.c — a small V3D register model for the host suite.
 * No MMIO happens there (drivers/vc/v3d.c is built with -DCZ_V3D_HOST_TEST), so
 * this stands in for the block: it reports a BCM2710A1-class IDENT (version 2,
 * magic 'V','3','D', 3 slices x 4 QPU), starts a control list when CTnEA is
 * written (exactly like Linux vc4_gem.c describes), bumps BFC/RFC so the driver
 * sees completion, and can be told to wedge for the timeout path. */
#include <cz/types.h>
#include <string.h>

enum {
    OFF_IDENT0 = 0x00000, OFF_IDENT1 = 0x00004, OFF_IDENT2 = 0x00008,
    OFF_L2CACTL = 0x00020, OFF_SLCACTL = 0x00024, OFF_INTCTL = 0x00030,
    OFF_CT0CS = 0x00100, OFF_CT1CS = 0x00104, OFF_CT0EA = 0x00108,
    OFF_CT1EA = 0x0010c, OFF_CT0CA = 0x00110, OFF_CT1CA = 0x00114,
    OFF_PCS = 0x00130, OFF_BFC = 0x00134, OFF_RFC = 0x00138,
    OFF_ERRSTAT = 0x00f20,
};

#define CT_CTRUN   (1u << 5)
#define CT_CTERR   (1u << 3)
#define PCS_BMACTIVE (1u << 0)
#define PCS_BMBUSY   (1u << 1)
#define PCS_RMACTIVE (1u << 2)
#define PCS_RMBUSY   (1u << 3)

static u32 g_ident0 = 0x02443356u;   /* ver 2, magic 'V','3','D' little-endian */
u32 mock_reservation;
static u32 g_ident1 = 0xc1102431u;
static u32 g_ident2 = 0x00000001u;
static u32 g_l2cactl, g_slcactl, g_intctl;
static u32 g_ct0cs, g_ct1cs, g_ct0ca, g_ct1ca, g_ct0ea, g_ct1ea;
static u32 g_pcs, g_bfc, g_rfc, g_errstat;

/* Test knobs. */
int   mock_v3d_wedged;              /* lists never complete                  */
int   mock_v3d_no_block;            /* IDENT says there is no V3D            */
u32   mock_v3d_start_count;         /* seed for frame counters               */

void cz_v3d_mock_reset(int wedged, int no_block)
{
    memset(&g_l2cactl, 0, sizeof(g_l2cactl));
    g_slcactl = g_intctl = 0;
    g_ct0cs = g_ct1cs = g_ct0ca = g_ct1ca = g_ct0ea = g_ct1ea = 0;
    g_pcs = 0;
    g_bfc = g_rfc = mock_v3d_start_count;
    g_errstat = 0;
    mock_v3d_wedged = wedged;
    mock_v3d_no_block = no_block;
    if (no_block) {
        g_ident0 = 0;                 /* what QEMU really reads             */
        g_ident1 = 0;
    } else {
        g_ident0 = 0x02443356u;
        g_ident1 = 0xc1102431u;
    }
}

void cz_v3d_mock_set_errstat(u32 v) { g_errstat = v; }
u32  cz_v3d_mock_reads(void);

/* Separate from driver definitions. Collect known deltas only while both
 * the global bit and the individual slot enables are asserted. */
u32 mock_enable, mock_clear, mock_counts[16], mock_sources[16], mock_perf_writes;
void mock_perf_tick(void)
{
    if (!(mock_enable & 0x80000000u)) return;
    for (unsigned i = 0; i < 16; i++) {
        if (mock_enable & (1u << i))
            mock_counts[i] += mock_sources[i] == 13 ? 0x40000000u : mock_sources[i] + 1;
    }
}

static u32 g_reads;
u32 cz_v3d_mock_reads(void) { return g_reads; }

u32 cz_v3d_mock_rd(u32 off)
{
    g_reads++;
    if (off == 0x674) return mock_enable;
    if (off >= 0x680 && off < 0x700) {
        unsigned slot = (off - 0x680) / 8;
        return off & 4 ? mock_sources[slot] : mock_counts[slot];
    }
    switch (off) {
    case OFF_IDENT0:  return g_ident0;
    case 0x504: return mock_reservation;
    case OFF_IDENT1:  return g_ident1;
    case OFF_IDENT2:  return g_ident2;
    case OFF_L2CACTL: return g_l2cactl;
    case OFF_SLCACTL: return g_slcactl;
    case OFF_INTCTL:  return g_intctl;
    case OFF_CT0CS:   return g_ct0cs;
    case OFF_CT1CS:   return g_ct1cs;
    case OFF_CT0CA:   return g_ct0ca;
    case OFF_CT1CA:   return g_ct1ca;
    case OFF_CT0EA:   return g_ct0ea;
    case OFF_CT1EA:   return g_ct1ea;
    case OFF_PCS:     return g_pcs;
    case OFF_BFC:     return g_bfc;
    case OFF_RFC:     return g_rfc;
    case OFF_ERRSTAT: return g_errstat;
    default:          return 0;
    }
}

void cz_v3d_mock_wr(u32 off, u32 val)
{
    if (off >= 0x670 && off < 0x700) mock_perf_writes++;
    if (off == 0x674) { mock_enable = val; return; }
    if (off == 0x670) {
        mock_clear = val;
        for (unsigned i = 0; i < 16; i++)
            if (val & (1u << i)) mock_counts[i] = 0;
        return;
    }
    if (off >= 0x680 && off < 0x700) {
        unsigned slot = (off - 0x680) / 8;
        if (off & 4) mock_sources[slot] = val;
        else mock_counts[slot] = val;
        return;
    }
    if (off == OFF_CT0EA || off == OFF_CT1EA) mock_perf_tick();
    switch (off) {
    case OFF_L2CACTL:
        g_l2cactl = val;              /* the driver clears and enables L2    */
        break;
    case OFF_SLCACTL:
        g_slcactl = val & 0x0f0f0f0fu;
        break;
    case OFF_INTCTL:
        g_intctl = val;
        break;
    case OFF_CT0CS:
    case OFF_CT1CS:
        if (val & CT_CTRUN)           /* a software "run" request            */
            break;
        /* A reset (CTnCS bit 15) wipes the state the way vc4_gem does. */
        if (val & (1u << 15)) {
            if (off == OFF_CT0CS) { g_ct0cs = 0; g_pcs &= ~(PCS_BMACTIVE | PCS_BMBUSY); }
            else { g_ct1cs = 0; g_pcs &= ~(PCS_RMACTIVE | PCS_RMBUSY); }
        }
        break;
    case OFF_CT0EA:
        g_ct0ea = val;
        if (!mock_v3d_wedged)
            g_bfc++;          /* the binning list ran end to end           */
        break;
    case OFF_CT1EA:
        g_ct1ea = val;
        if (!mock_v3d_wedged)
            g_rfc++;
        break;
    default:
        break;
    }
}
