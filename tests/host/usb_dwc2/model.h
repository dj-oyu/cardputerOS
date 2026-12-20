/* DWC2 device-mode register model + simulated host (tests/host/usb_dwc2). */
#pragma once
#include "dwc2_priv.h"

/* BCM2837 core identity / configuration */
#define M_GSNPSID   0x4F54280Au
#define M_GHWCFG2   0x228DDD50u     /* int DMA arch, UTMI+, 7+1 EPs, dynamic FIFO */
#define M_GHWCFG3   0x0FF000E8u     /* 4080-word FIFO RAM, 19/10-bit counters     */
#define M_GHWCFG4   0x1FF00020u     /* 7 IN EPs, dedicated FIFOs, 8-bit UTMI+     */
#define CAP_RX      0x1000u         /* power-on depths = per-FIFO maxima          */
#define CAP_EP0     0x100u
#define CAP_TX      0x200u
#define MODEL_MAX_PKTS 1023u
#define MODEL_MAX_XFER 0x7FFFFu

#define M_NEP     8
#define TXF_WORDS 4096
#define TXF_PKTS  512
#define RXQ       1024

typedef struct {
    u32 mps, type, txfnum;
    bool usbactep, stall, epena, nak;
    u32 dpid;
    u32 xfersize, pktcnt, mc;
    u32 ints;
    u32 cur_size, cur_words;          /* IN: packet being loaded */
} mep_t;

typedef struct {
    u32 w[TXF_WORDS];
    u32 head, count;
    u32 plen[TXF_PKTS];
    u32 phead, pcount;
} mtxf_t;

typedef struct {
    u32 sts, bcnt;
    u8  data[1024];
} mrx_t;

typedef struct {
    bool powered, host_only, reset_hang, bad_id, vbus, vbus_effective_for_host;
    bool id_low;                      /* USB switch on Host: ID pin grounded */
    bool dev_mode, force_pending, in_reset, phy_dirty;
    u32  gusbcfg_por;                 /* power-on GUSBCFG (0: 0x1400) */
    u64  mode_at, reset_done_at;
    u32  gotgctl, gotgint, gahbcfg, gusbcfg, gintsts, gintmsk;
    u32  grxfsiz, gnptxfsiz, dieptxf[16], gdfifocfg;
    u32  dcfg, dctl, dsts, diepmsk, doepmsk, daintmsk, diepempmsk, pcgctl;
    bool goutnak_eff, goutnak_pending;
    mep_t in[M_NEP], out[M_NEP];
    mtxf_t tx[M_NEP];
    mrx_t rx[RXQ];
    u32  rx_head, rx_count, rx_words;
    mrx_t cur;
    bool cur_valid;
    u32  cur_rd;
    bool setup_done_pending;
    u32  eff_addr;
    bool pending_addr_grace;
    /* statistics / findings */
    u32  violations, unpowered_access, setup_while_disabled, toggle_errors, underruns;
    u32  resets_done, connects, layout_checked, tx_flushes, setups, in_pkts, out_pkts;
    u64  rd, wr, fifo_rd, fifo_wr;
} model_t;

typedef struct {
    u8 addr;
    u8 tog_in[16], tog_out[16];
} host_t;

extern model_t M;
extern host_t H;
extern u64 now_us;

enum { H_ACK = 0, H_NAK, H_STALL, H_NORESP };

void viol(const char *fmt, ...);
void model_power_on(void);
bool model_irq_line(void);
int  host_setup(const u8 s[8]);
int  host_in(int ep, u8 *buf, u32 *len);
int  host_out(int ep, const u8 *data, u32 len);
void host_bus_reset(void);
void host_enum_done(int hs);
void host_suspend(void);
void host_resume(void);
void host_vbus(bool on);
void host_id(bool low);           /* flip the board's Host/Slave switch */
