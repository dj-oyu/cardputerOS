/* Register-level model of a Synopsys DWC_otg 2.80a core in device mode
 * (slave/PIO, dedicated TX FIFOs) as integrated in the BCM2835/2837, plus
 * a simulated USB host that issues tokens against it.
 *
 * Written from the databook's programming-model semantics:
 *   - GRSTCTL.CSftRst self-clears after a few us (AHBIdle low meanwhile)
 *     and resets the CSRs (except the PHY selection bits) and all FIFOs;
 *     forced device mode takes effect ~20 ms after GUSBCFG.ForceDevMode;
 *   - GINTSTS: latched bits are write-1-to-clear, RxFLvl / IEPInt / OEPInt /
 *     OTGInt / GOUTNakEff are levels; GOTGINT is W1C;
 *   - shared RX FIFO with status entries (GRXSTSP) followed by data words:
 *     SETUP data (6), SETUP done (4, pushed when the next ep0 token arrives,
 *     popping it sets DOEPINT0.SetUp and clears EPEna), OUT data (2), OUT
 *     done (3, popping sets DOEPINTn.XferCompl), global OUT NAK (1);
 *   - IN: XferSize counts down as packets are loaded into the TX FIFO,
 *     PktCnt as they are sent; XferCompl when PktCnt reaches 0 (core clears
 *     EPEna); ZLP when PktCnt > 0 and XferSize == 0; TxFEmp is a status bit
 *     (level per GAHBCFG.NPTxFEmpLvl) gated by DIEPEMPMSK;
 *   - SNAK -> INEPNakEff; EPDis needs NAK (IN) / global OUT NAK effective
 *     (OUT); SETUP clears ep0 STALL and sets ep0 NAK; OUT transfer done sets
 *     NAK; the core answers the old address until the SET_ADDRESS status
 *     stage completed.
 * Every protocol rule the driver breaks is counted in M.violations.     */
#include "model.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

model_t M;
u64 now_us;

void viol(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("  MODEL VIOLATION: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    M.violations++;
}

/* ------------------------------------------------------------- helpers */
static u32 txf_depth(unsigned f)
{
    return f == 0 ? FIFOSIZE_DEPTH(M.gnptxfsiz) : FIFOSIZE_DEPTH(M.dieptxf[f]);
}

static void txf_flush(unsigned f)
{
    memset(&M.tx[f], 0, sizeof(M.tx[f]));
    for (int n = 0; n < M_NEP; n++)
        if (M.in[n].txfnum == f)
            M.in[n].cur_words = M.in[n].cur_size = 0;
}

static bool txfemp(int n)
{
    unsigned f = M.in[n].txfnum;
    if (M.gahbcfg & GAHBCFG_NP_TXF_EMP_LVL)
        return M.tx[f].count == 0;
    return M.tx[f].count <= txf_depth(f) / 2;
}

static u32 rx_depth(void) { return M.grxfsiz & 0xFFFFu; }

static bool rx_push(u32 sts, const u8 *data, u32 bcnt)
{
    u32 words = 1 + (bcnt + 3) / 4;
    if (M.rx_words + words > rx_depth() || M.rx_count >= RXQ)
        return false;
    mrx_t *e = &M.rx[(M.rx_head + M.rx_count) % RXQ];
    e->sts = sts;
    e->bcnt = bcnt;
    memset(e->data, 0, sizeof(e->data));
    if (bcnt)
        memcpy(e->data, data, bcnt);
    M.rx_count++;
    M.rx_words += words;
    return true;
}

static u32 rxsts(unsigned ep, u32 bcnt, u32 pid, u32 pktsts)
{
    return ep | (bcnt << 4) | (pid << 15) | (pktsts << 17);
}

static u32 daint(void)
{
    u32 v = 0;
    for (int n = 0; n < M_NEP; n++) {
        u32 i = M.in[n].ints & M.diepmsk;
        if (((M.diepempmsk >> n) & 1u) && txfemp(n))
            i |= EPINT_TXFEMP;
        if (i)
            v |= 1u << n;
        if (M.out[n].ints & M.doepmsk)
            v |= 1u << (n + 16);
    }
    return v;
}

static u32 gintsts(void)
{
    u32 v = M.gintsts;
    if (!M.dev_mode)
        return v | GINT_CURMOD_HOST;
    if (M.rx_count)
        v |= GINT_RXFLVL;
    u32 da = daint() & M.daintmsk;
    if (da & 0xFFFFu)
        v |= GINT_IEPINT;
    if (da >> 16)
        v |= GINT_OEPINT;
    if (M.gotgint)
        v |= GINT_OTGINT;
    if (M.goutnak_eff)
        v |= GINT_GOUTNAKEFF;
    return v;
}

bool model_irq_line(void)
{
    return M.powered && (M.gahbcfg & GAHBCFG_GLBL_INTR_EN) && (gintsts() & M.gintmsk & ~1u);
}

static void tick(void)
{
    if (M.in_reset && !M.reset_hang && now_us >= M.reset_done_at)
        M.in_reset = false;
    if (M.force_pending && !M.host_only && now_us >= M.mode_at) {
        M.force_pending = false;
        M.dev_mode = true;
    }
}

static void eps_reset(void)
{
    memset(M.in, 0, sizeof(M.in));
    memset(M.out, 0, sizeof(M.out));
    for (int f = 0; f < M_NEP; f++)
        txf_flush((unsigned)f);
    M.rx_head = M.rx_count = M.rx_words = 0;
    M.cur_valid = false;
    M.goutnak_eff = M.goutnak_pending = false;
    M.setup_done_pending = false;
}

static void csr_defaults(void)
{
    M.gahbcfg = 0;
    M.gintmsk = 0;
    M.gintsts = 0;
    M.gotgint = 0;
    M.grxfsiz = CAP_RX;
    M.gnptxfsiz = FIFOSIZE(CAP_RX, CAP_EP0);
    for (unsigned f = 1; f < 16; f++)
        M.dieptxf[f] = FIFOSIZE(CAP_RX + CAP_EP0 + (f - 1) * CAP_TX, CAP_TX);
    M.gdfifocfg = 0;
    M.dcfg = 0x08200000u;
    M.dctl = 0;                          /* pull-up enabled at reset! */
    M.dsts = 0;
    M.diepmsk = M.doepmsk = M.daintmsk = M.diepempmsk = 0;
    M.pcgctl = 0;
    M.eff_addr = 0;
    M.pending_addr_grace = false;
    eps_reset();
}

void model_power_on(void)
{
    M.powered = true;
    M.gotgctl = 0;
    M.gusbcfg = M.gusbcfg_por ? M.gusbcfg_por : 0x00001400u;   /* TrdTim 5 */
    M.in_reset = false;
    M.dev_mode = false;                  /* host (ID pin / QEMU default) */
    M.force_pending = false;
    M.phy_dirty = false;
    csr_defaults();
}

/* ------------------------------------------------------------- EP regs */
static u32 epctl_rd(int n, bool in)
{
    mep_t *e = in ? &M.in[n] : &M.out[n];
    u32 v = (n == 0 ? (M.in[0].mps & 3u) : (e->mps & EPCTL_MPS_MASK)) |
            ((e->usbactep || n == 0) ? EPCTL_USBACTEP : 0) | (e->dpid ? EPCTL_DPID : 0) |
            (e->nak ? EPCTL_NAKSTS : 0) | EPCTL_EPTYPE(n ? e->type : 0) |
            (e->stall ? EPCTL_STALL : 0) | (e->epena ? EPCTL_EPENA : 0);
    if (in)
        v |= EPCTL_TXFNUM(e->txfnum);
    return v;
}

static void epctl_wr(int n, bool in, u32 v)
{
    mep_t *e = in ? &M.in[n] : &M.out[n];
    bool nak_before = e->nak;            /* EPDis needs NAK effective *before* */
    if (in || n)
        e->mps = n == 0 ? (v & 3u) : (v & EPCTL_MPS_MASK);
    if (n) {
        e->usbactep = (v & EPCTL_USBACTEP) != 0;
        e->type = (v >> 18) & 3u;
        e->stall = (v & EPCTL_STALL) != 0;
    } else if (v & EPCTL_STALL) {
        e->stall = true;                 /* ep0: set only, cleared by SETUP */
    }
    if (in)
        e->txfnum = (v >> 22) & 0xFu;
    if (v & EPCTL_SNAK) {
        e->nak = true;
        if (in)
            e->ints |= EPINT_INEPNAKEFF;
    }
    if (v & EPCTL_CNAK)
        e->nak = false;
    if (v & EPCTL_SETD0PID)
        e->dpid = 0;
    if (v & EPCTL_SETD1PID)
        e->dpid = 1;
    if ((v & EPCTL_EPDIS) && e->epena) {
        if (in && !(nak_before && (e->ints & EPINT_INEPNAKEFF)))
            viol("DIEPCTL%d: EPDis before IN NAK effective", n);
        if (!in && n && !M.goutnak_eff)
            viol("DOEPCTL%d: EPDis without global OUT NAK effective", n);
        if (!in && n == 0)
            viol("DOEPCTL0: ep0 OUT cannot be disabled");
        e->epena = false;
        e->ints |= EPINT_EPDISBLD;
    }
    if (v & EPCTL_EPENA) {
        if (n && !e->usbactep)
            viol("D%sEPCTL%d: EPEna on an inactive endpoint", in ? "I" : "O", n);
        if (in && !e->epena && M.tx[e->txfnum].count)
            viol("DIEPCTL%d: enabled with stale data in TX FIFO %u", n, e->txfnum);
        if (in && n && e->txfnum == 0)
            viol("DIEPCTL%d: enabled on TX FIFO 0", n);
        e->epena = true;
    }
}

static u32 tsiz_rd(int n, bool in)
{
    mep_t *e = in ? &M.in[n] : &M.out[n];
    return e->xfersize | (e->pktcnt << 19) | (e->mc << 29);
}

static void tsiz_wr(int n, bool in, u32 v)
{
    mep_t *e = in ? &M.in[n] : &M.out[n];
    if (e->epena)
        viol("D%sEPTSIZ%d written while the endpoint is enabled", in ? "I" : "O", n);
    e->xfersize = TSIZ_GET_XFERSIZE(v);
    e->pktcnt = TSIZ_GET_PKTCNT(v);
    e->mc = (v >> 29) & 3u;
    if (n == 0) {
        if (e->xfersize > 127 || e->pktcnt > (in ? 3u : 1u))
            viol("D%sEPTSIZ0 out of range (%u bytes, %u packets)", in ? "I" : "O", e->xfersize,
                 e->pktcnt);
    } else if (e->pktcnt > MODEL_MAX_PKTS || e->xfersize > MODEL_MAX_XFER) {
        viol("D%sEPTSIZ%d beyond the counter widths", in ? "I" : "O", n);
    }
    if (in)
        e->cur_words = e->cur_size = 0;
}

/* ------------------------------------------------------------- FIFOs */
static void fifo_push(int n, u32 v)
{
    M.fifo_wr++;
    mep_t *e = &M.in[n];
    if (!e->epena) {
        viol("TX FIFO write for EP%d while it is disabled", n);
        return;
    }
    unsigned f = e->txfnum;
    mtxf_t *t = &M.tx[f];
    if (t->count >= txf_depth(f)) {
        viol("TX FIFO %u overflow (EP%d)", f, n);
        return;
    }
    if (e->cur_words == 0) {
        u32 mps = n == 0 ? 64u : e->mps;
        e->cur_size = e->xfersize < mps ? e->xfersize : mps;
        if (e->cur_size == 0) {
            viol("TX FIFO write for EP%d beyond XferSize", n);
            return;
        }
    }
    t->w[(t->head + t->count) % TXF_WORDS] = v;
    t->count++;
    e->cur_words++;
    if (e->cur_words == (e->cur_size + 3) / 4) {
        t->plen[(t->phead + t->pcount) % TXF_PKTS] = e->cur_size;
        t->pcount++;
        e->xfersize -= e->cur_size;
        e->cur_words = e->cur_size = 0;
    }
}

static u32 fifo_pop(void)
{
    M.fifo_rd++;
    if (!M.cur_valid || M.cur_rd >= (M.cur.bcnt + 3) / 4) {
        viol("RX FIFO read without pending data");
        return 0;
    }
    u32 v;
    memcpy(&v, M.cur.data + M.cur_rd * 4, 4);
    M.cur_rd++;
    return v;
}

static u32 grxstsp(void)
{
    if (M.cur_valid && M.cur_rd < (M.cur.bcnt + 3) / 4)
        viol("GRXSTSP popped with %u data words of the previous entry unread",
             (M.cur.bcnt + 3) / 4 - M.cur_rd);
    if (!M.rx_count) {
        viol("GRXSTSP read with an empty RX FIFO");
        return 0;
    }
    M.cur = M.rx[M.rx_head];
    M.rx_head = (M.rx_head + 1) % RXQ;
    M.rx_count--;
    M.rx_words -= 1 + (M.cur.bcnt + 3) / 4;
    M.cur_valid = true;
    M.cur_rd = 0;
    unsigned ep = GRXSTS_EPNUM(M.cur.sts);
    switch (GRXSTS_PKTSTS(M.cur.sts)) {
    case PKTSTS_SETUP_DONE:
        M.out[0].ints |= EPINT_SETUP;
        M.out[0].epena = false;
        break;
    case PKTSTS_OUT_DONE:
        M.out[ep].ints |= EPINT_XFERCOMPL;
        break;
    case PKTSTS_GOUTNAK:
        M.goutnak_eff = true;
        M.goutnak_pending = false;
        break;
    }
    return M.cur.sts;
}

/* ------------------------------------------------------------- layout */
static void check_layout(void)
{
    u32 total = GHWCFG3_DFIFO_DEPTH(M_GHWCFG3);
    u32 rx = M.grxfsiz & 0xFFFFu;
    if (rx > CAP_RX || rx < 64)
        viol("GRXFSIZ %u words (cap %u)", rx, CAP_RX);
    u32 end = rx;
    u32 s0 = M.gnptxfsiz & 0xFFFFu, d0 = FIFOSIZE_DEPTH(M.gnptxfsiz);
    if (s0 != rx || d0 < 16 || d0 > CAP_EP0)
        viol("EP0 TX FIFO start %u depth %u (rx %u, cap %u)", s0, d0, rx, CAP_EP0);
    end = s0 + d0;
    for (unsigned f = 1; f < M_NEP; f++) {
        u32 s = M.dieptxf[f] & 0xFFFFu, dp = FIFOSIZE_DEPTH(M.dieptxf[f]);
        if (s < end || dp > CAP_TX || dp < 16)
            viol("DIEPTXF%u start %u depth %u overlaps / out of range (prev end %u)", f, s, dp, end);
        end = s + dp;
    }
    if (end > total)
        viol("FIFO RAM overcommitted: %u > %u words", end, total);
    if ((M.gdfifocfg & 0xFFFFu) != total || (M.gdfifocfg >> 16) < end)
        viol("GDFIFOCFG %08x (total %u, end %u)", M.gdfifocfg, total, end);
    M.layout_checked++;
}

/* ------------------------------------------------------------- register I/O */
u32 dwc2_rd(u32 off)
{
    M.rd++;
    tick();
    if (!M.powered) {
        viol("read %#x while the USB power domain is off", off);
        M.unpowered_access++;
        return 0;
    }
    if (off >= 0x800 && off < 0x1000 && !M.dev_mode) {
        M.gintsts |= GINT_MODEMIS;
        return 0;
    }
    if (off >= 0x1000 && off < DWC2_REG_SPAN)
        return fifo_pop();
    for (int n = 0; n < M_NEP; n++) {
        if (off == DWC2_DIEPCTL(n)) return epctl_rd(n, true);
        if (off == DWC2_DOEPCTL(n)) return epctl_rd(n, false);
        if (off == DWC2_DIEPINT(n)) return M.in[n].ints | (txfemp(n) ? EPINT_TXFEMP : 0);
        if (off == DWC2_DOEPINT(n)) return M.out[n].ints;
        if (off == DWC2_DIEPTSIZ(n)) return tsiz_rd(n, true);
        if (off == DWC2_DOEPTSIZ(n)) return tsiz_rd(n, false);
        if (off == DWC2_DTXFSTS(n)) return txf_depth((unsigned)n) - M.tx[n].count;
    }
    for (unsigned f = 1; f < 16; f++)
        if (off == DWC2_DIEPTXF(f))
            return M.dieptxf[f];
    switch (off) {
    case DWC2_GOTGCTL: {
        bool ovr = (M.gotgctl & GOTGCTL_BVALOEN) != 0;
        bool b = ovr ? (M.gotgctl & GOTGCTL_BVALOVAL) != 0 : M.vbus;
        return (M.gotgctl & (GOTGCTL_BVALOEN | GOTGCTL_BVALOVAL)) | (M.id_low ? 0 : GOTGCTL_CONID_B) |
               (b ? GOTGCTL_BSESVLD | GOTGCTL_ASESVLD : 0);
    }
    case DWC2_GOTGINT: return M.gotgint;
    case DWC2_GAHBCFG: return M.gahbcfg;
    case DWC2_GUSBCFG: return M.gusbcfg;
    case DWC2_GRSTCTL:
        return (M.in_reset ? GRSTCTL_CSFTRST : GRSTCTL_AHBIDLE);
    case DWC2_GINTSTS: return gintsts();
    case DWC2_GINTMSK: return M.gintmsk;
    case DWC2_GRXSTSR: return M.rx_count ? M.rx[M.rx_head].sts : 0;
    case DWC2_GRXSTSP: return grxstsp();
    case DWC2_GRXFSIZ: return M.grxfsiz;
    case DWC2_GNPTXFSIZ: return M.gnptxfsiz;
    case DWC2_GSNPSID: return M.bad_id ? 0x12345678u : M_GSNPSID;
    case DWC2_GHWCFG1: return 0;
    case DWC2_GHWCFG2: return M_GHWCFG2;
    case DWC2_GHWCFG3: return M_GHWCFG3;
    case DWC2_GHWCFG4: return M_GHWCFG4;
    case DWC2_GDFIFOCFG: return M.gdfifocfg;
    case DWC2_DCFG: return M.dcfg;
    case DWC2_DCTL: return M.dctl | (M.goutnak_eff ? DCTL_GOUTNAKSTS : 0);
    case DWC2_DSTS: return M.dsts;
    case DWC2_DIEPMSK: return M.diepmsk;
    case DWC2_DOEPMSK: return M.doepmsk;
    case DWC2_DAINT: return daint();
    case DWC2_DAINTMSK: return M.daintmsk;
    case DWC2_DIEPEMPMSK: return M.diepempmsk;
    case DWC2_PCGCTL: return M.pcgctl;
    default:
        viol("read of unmodelled register %#x", off);
        return 0;
    }
}

void dwc2_wr(u32 off, u32 v)
{
    M.wr++;
    tick();
    if (!M.powered) {
        viol("write %#x = %08x while the USB power domain is off", off, v);
        M.unpowered_access++;
        return;
    }
    if (off >= 0x800 && off < 0x1000 && !M.dev_mode) {
        M.gintsts |= GINT_MODEMIS;
        return;
    }
    if (off >= 0x1000 && off < DWC2_REG_SPAN) {
        fifo_push((int)((off - 0x1000) / 0x1000), v);
        return;
    }
    for (int n = 0; n < M_NEP; n++) {
        if (off == DWC2_DIEPCTL(n)) { epctl_wr(n, true, v); return; }
        if (off == DWC2_DOEPCTL(n)) { epctl_wr(n, false, v); return; }
        if (off == DWC2_DIEPINT(n)) { M.in[n].ints &= ~(v & ~EPINT_TXFEMP); return; }
        if (off == DWC2_DOEPINT(n)) { M.out[n].ints &= ~v; return; }
        if (off == DWC2_DIEPTSIZ(n)) { tsiz_wr(n, true, v); return; }
        if (off == DWC2_DOEPTSIZ(n)) { tsiz_wr(n, false, v); return; }
    }
    for (unsigned f = 1; f < 16; f++)
        if (off == DWC2_DIEPTXF(f)) {
            if (FIFOSIZE_DEPTH(v) > CAP_TX)
                viol("DIEPTXF%u depth %u above its power-on maximum", f, FIFOSIZE_DEPTH(v));
            M.dieptxf[f] = v;
            return;
        }
    switch (off) {
    case DWC2_GOTGCTL: M.gotgctl = v & (GOTGCTL_BVALOEN | GOTGCTL_BVALOVAL); return;
    case DWC2_GOTGINT: M.gotgint &= ~v; return;
    case DWC2_GAHBCFG:
        if (v & GAHBCFG_DMA_EN)
            viol("DMA enabled: the driver is PIO only");
        M.gahbcfg = v;
        return;
    case DWC2_GUSBCFG: {
        u32 phy = GUSBCFG_PHYSEL | GUSBCFG_ULPI_UTMI_SEL | GUSBCFG_PHYIF16;
        if ((v ^ M.gusbcfg) & phy)
            M.phy_dirty = true;
        if ((v & GUSBCFG_FORCEDEVMODE) && !(M.gusbcfg & GUSBCFG_FORCEDEVMODE)) {
            M.force_pending = true;
            M.mode_at = now_us + 20000;
        }
        if (!(v & GUSBCFG_FORCEDEVMODE)) {
            M.force_pending = false;
            M.dev_mode = false;
        }
        M.gusbcfg = v;
        return;
    }
    case DWC2_GRSTCTL:
        if (v & GRSTCTL_CSFTRST) {
            if (M.in_reset)
                return;
            M.in_reset = true;
            M.reset_done_at = now_us + 3;
            M.resets_done++;
            M.phy_dirty = false;
            u32 keep = M.gusbcfg & (GUSBCFG_PHYSEL | GUSBCFG_ULPI_UTMI_SEL | GUSBCFG_PHYIF16);
            M.gusbcfg = 0x00001400u | keep;
            M.dev_mode = false;
            M.force_pending = false;
            csr_defaults();
            return;
        }
        if (M.in_reset)
            viol("GRSTCTL written during a core soft reset");
        if (v & GRSTCTL_TXFFLSH) {
            unsigned f = (v >> 6) & 0x1Fu;
            for (int n = 0; n < M_NEP; n++)
                if (M.in[n].epena && !M.in[n].nak && (f == 0x10 || M.in[n].txfnum == f))
                    viol("TX FIFO %u flushed while EP%d is active", f, n);
            if (f == 0x10) {
                for (unsigned i = 0; i < M_NEP; i++)
                    txf_flush(i);
            } else {
                txf_flush(f);
            }
            M.tx_flushes++;
        }
        if (v & GRSTCTL_RXFFLSH) {
            M.rx_head = M.rx_count = M.rx_words = 0;
            M.cur_valid = false;
        }
        return;
    case DWC2_GINTSTS:
        M.gintsts &= ~(v & (GINT_USBRST | GINT_ENUMDONE | GINT_USBSUSP | GINT_ERLYSUSP |
                            GINT_WKUPINT | GINT_SESSREQINT | GINT_MODEMIS | GINT_SOF |
                            GINT_CONIDSTSCHNG));
        return;
    case DWC2_GINTMSK:
        if (v & GINT_SOF)
            viol("SOF interrupt unmasked (8000 IRQs/s)");
        M.gintmsk = v;
        return;
    case DWC2_GRXFSIZ:
        if ((v & 0xFFFFu) > CAP_RX)
            viol("GRXFSIZ above its power-on maximum");
        M.grxfsiz = v;
        return;
    case DWC2_GNPTXFSIZ:
        if (FIFOSIZE_DEPTH(v) > CAP_EP0)
            viol("GNPTXFSIZ depth above its power-on maximum");
        M.gnptxfsiz = v;
        return;
    case DWC2_GDFIFOCFG: M.gdfifocfg = v; return;
    case DWC2_DCFG:
        if (((v ^ M.dcfg) & DCFG_DEVADDR_MASK) && M.eff_addr != ((v >> 4) & 0x7Fu))
            M.pending_addr_grace = true;     /* old address until status done */
        M.dcfg = v;
        if (!M.pending_addr_grace)
            M.eff_addr = (v >> 4) & 0x7Fu;
        return;
    case DWC2_DCTL: {
        bool was_disc = (M.dctl & DCTL_SFTDISCON) != 0;
        if ((v & DCTL_SGOUTNAK) && !M.goutnak_eff && !M.goutnak_pending) {
            if (rx_push(rxsts(0, 0, 0, PKTSTS_GOUTNAK), NULL, 0))
                M.goutnak_pending = true;
            else
                viol("no RX FIFO room for the global OUT NAK entry");
        }
        if (v & DCTL_CGOUTNAK) {
            M.goutnak_eff = false;
            M.goutnak_pending = false;
        }
        M.dctl = v & ~(DCTL_SGOUTNAK | DCTL_CGOUTNAK | DCTL_SGNPINNAK | DCTL_CGNPINNAK |
                       DCTL_GOUTNAKSTS);
        if (was_disc && !(v & DCTL_SFTDISCON)) {
            if (M.phy_dirty)
                viol("PHY selection changed without a core soft reset");
            check_layout();
            M.connects++;
        }
        return;
    }
    case DWC2_DIEPMSK: M.diepmsk = v; return;
    case DWC2_DOEPMSK: M.doepmsk = v; return;
    case DWC2_DAINTMSK: M.daintmsk = v; return;
    case DWC2_DIEPEMPMSK: M.diepempmsk = v; return;
    case DWC2_PCGCTL: M.pcgctl = v; return;
    case DWC2_DSTS: return;
    default:
        viol("write of unmodelled register %#x = %08x", off, v);
    }
}

/* =====================================================================
 * simulated host: one token at a time
 * ===================================================================== */
static bool addressed(void)
{
    if (!M.powered || !M.dev_mode || (M.dctl & DCTL_SFTDISCON) || !M.vbus_effective_for_host)
        return false;
    if (H.addr == M.eff_addr)
        return true;
    return false;
}

static void setup_done_on_token(int n)
{
    if (n == 0 && M.setup_done_pending) {
        if (!rx_push(rxsts(0, 0, 0, PKTSTS_SETUP_DONE), NULL, 0))
            viol("no RX FIFO room for SETUP done");
        M.setup_done_pending = false;
    }
}

int host_setup(const u8 s[8])
{
    if (!addressed())
        return H_NORESP;
    if (!M.out[0].epena)
        M.setup_while_disabled++;
    if (!rx_push(rxsts(0, 8, 0, PKTSTS_SETUP_DATA), s, 8)) {
        viol("RX FIFO full: SETUP lost");
        return H_NORESP;
    }
    if (M.out[0].mc)
        M.out[0].mc--;
    M.setup_done_pending = true;
    M.in[0].stall = M.out[0].stall = false;
    M.in[0].nak = M.out[0].nak = true;
    M.setups++;
    return H_ACK;
}

int host_in(int n, u8 *buf, u32 *len)
{
    *len = 0;
    if (!addressed())
        return H_NORESP;
    setup_done_on_token(n);
    mep_t *e = &M.in[n];
    if (e->stall)
        return H_STALL;
    if (!e->epena || e->nak || e->pktcnt == 0)
        return H_NAK;
    mtxf_t *t = &M.tx[e->txfnum];
    u32 plen;
    if (t->pcount) {
        plen = t->plen[t->phead];
        t->phead = (t->phead + 1) % TXF_PKTS;
        t->pcount--;
        for (u32 i = 0; i < (plen + 3) / 4; i++) {
            u32 w = t->w[t->head];
            t->head = (t->head + 1) % TXF_WORDS;
            t->count--;
            u32 take = plen - i * 4 < 4 ? plen - i * 4 : 4;
            memcpy(buf + i * 4, &w, take);
        }
    } else if (e->xfersize == 0 && e->cur_words == 0) {
        plen = 0;                                    /* ZLP */
    } else {
        M.underruns++;
        return H_NAK;                                /* not loaded yet */
    }
    u32 mps = n == 0 ? 64u : e->mps;
    if (plen > mps)
        viol("EP%d IN packet of %u bytes > MPS %u", n, plen, mps);
    if (n) {
        if (e->dpid != H.tog_in[n])
            M.toggle_errors++;
        e->dpid ^= 1;
        H.tog_in[n] ^= 1;
    }
    e->pktcnt--;
    if (e->pktcnt == 0) {
        e->ints |= EPINT_XFERCOMPL;
        e->epena = false;
        if (n == 0 && M.pending_addr_grace) {        /* status stage done */
            M.pending_addr_grace = false;
            M.eff_addr = (M.dcfg >> 4) & 0x7Fu;
        }
    }
    *len = plen;
    M.in_pkts++;
    return H_ACK;
}

int host_out(int n, const u8 *data, u32 len)
{
    if (!addressed())
        return H_NORESP;
    setup_done_on_token(n);
    mep_t *e = &M.out[n];
    if (e->stall)
        return H_STALL;
    if (!e->epena || e->nak || M.goutnak_eff || M.goutnak_pending)
        return H_NAK;
    u32 mps = n == 0 ? 64u : e->mps;
    if (len > mps) {
        viol("host bug: OUT packet > MPS");
        return H_NORESP;
    }
    if (len > e->xfersize) {
        viol("EP%d OUT packet of %u bytes but XferSize %u (babble)", n, len, e->xfersize);
        return H_NORESP;
    }
    if (M.rx_words + 2 + (len + 3) / 4 > rx_depth())
        return H_NAK;                                /* RX FIFO full */
    if (n) {
        if (e->dpid != H.tog_out[n]) {
            M.toggle_errors++;
            H.tog_out[n] ^= 1;
            return H_ACK;                            /* ACKed, data dropped */
        }
        e->dpid ^= 1;
        H.tog_out[n] ^= 1;
    }
    rx_push(rxsts((unsigned)n, len, 0, PKTSTS_OUT_DATA), data, len);
    e->xfersize -= len;
    e->pktcnt--;
    if (e->pktcnt == 0 || len < mps) {
        rx_push(rxsts((unsigned)n, 0, 0, PKTSTS_OUT_DONE), NULL, 0);
        e->epena = false;
        e->nak = true;
    }
    M.out_pkts++;
    return H_ACK;
}

/* bus events */
void host_bus_reset(void)
{
    M.gintsts |= GINT_USBRST;
    M.dsts &= ~DSTS_SUSPSTS;
    M.eff_addr = 0;
    M.pending_addr_grace = false;
    M.setup_done_pending = false;
    H.addr = 0;
    memset(H.tog_in, 0, sizeof(H.tog_in));
    memset(H.tog_out, 0, sizeof(H.tog_out));
}

void host_enum_done(int hs)
{
    M.gintsts |= GINT_ENUMDONE;
    M.dsts = (M.dsts & ~6u) | ((hs ? 0u : 1u) << 1);
}

void host_suspend(void) { M.dsts |= DSTS_SUSPSTS; M.gintsts |= GINT_USBSUSP; }
void host_resume(void) { M.dsts &= ~DSTS_SUSPSTS; M.gintsts |= GINT_WKUPINT; }

void host_id(bool low)
{
    if (M.id_low != low)
        M.gintsts |= GINT_CONIDSTSCHNG;
    M.id_low = low;
}

void host_vbus(bool on)
{
    if (M.vbus && !on)
        M.gotgint |= GOTGINT_SES_END_DET;
    if (!M.vbus && on)
        M.gintsts |= GINT_SESSREQINT;
    M.vbus = on;
    M.vbus_effective_for_host = on;
}
