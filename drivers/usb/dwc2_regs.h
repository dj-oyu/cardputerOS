/* Synopsys DesignWare Hi-Speed USB 2.0 OTG controller ("DWC_otg", "DWC2"),
 * device-mode register subset.  BCM2835/2836/2837 integrate core 2.80a
 * (GSNPSID 0x4F54280A) at bus 0x7E980000 with an internal UTMI+ HS PHY.
 *
 * Offsets and bit positions follow the Synopsys databook names (the same
 * names Linux drivers/usb/dwc2/hw.h uses; that file was used as an offset
 * reference only).  Only what drivers/usb needs is defined here.          */
#pragma once

/* ---- core global registers ------------------------------------------------ */
#define DWC2_GOTGCTL            0x000u
#define  GOTGCTL_BSESVLD        (1u << 19)  /* B-session valid (VBUS > ~4 V)      */
#define  GOTGCTL_ASESVLD        (1u << 18)
#define  GOTGCTL_CONID_B        (1u << 16)  /* ID pin: 1 = B-device               */
#define  GOTGCTL_BVALOVAL       (1u << 7)   /* B-valid override value (>= 3.00a)  */
#define  GOTGCTL_BVALOEN        (1u << 6)   /* B-valid override enable            */
#define DWC2_GOTGINT            0x004u
#define  GOTGINT_SES_END_DET    (1u << 2)   /* session end: VBUS went away        */
#define DWC2_GAHBCFG            0x008u
#define  GAHBCFG_GLBL_INTR_EN   (1u << 0)
#define  GAHBCFG_DMA_EN         (1u << 5)
#define  GAHBCFG_NP_TXF_EMP_LVL (1u << 7)   /* TxFEmp = completely empty          */
#define  GAHBCFG_P_TXF_EMP_LVL  (1u << 8)
#define DWC2_GUSBCFG            0x00Cu
#define  GUSBCFG_FORCEDEVMODE   (1u << 30)
#define  GUSBCFG_FORCEHOSTMODE  (1u << 29)
#define  GUSBCFG_USBTRDTIM_MASK (0xFu << 10)
#define  GUSBCFG_USBTRDTIM(x)   ((u32)(x) << 10)
#define  GUSBCFG_HNPCAP         (1u << 9)
#define  GUSBCFG_SRPCAP         (1u << 8)
#define  GUSBCFG_PHYSEL         (1u << 6)   /* 1 = dedicated FS serial transceiver */
#define  GUSBCFG_ULPI_UTMI_SEL  (1u << 4)   /* 1 = ULPI, 0 = UTMI+                */
#define  GUSBCFG_PHYIF16        (1u << 3)   /* UTMI+ data width 16 bit            */
#define  GUSBCFG_TOUTCAL_MASK   (7u << 0)
#define  GUSBCFG_TOUTCAL(x)     ((u32)(x) << 0)
#define DWC2_GRSTCTL            0x010u
#define  GRSTCTL_AHBIDLE        (1u << 31)
#define  GRSTCTL_TXFNUM(x)      ((u32)(x) << 6)
#define  GRSTCTL_TXFNUM_ALL     0x10u
#define  GRSTCTL_TXFFLSH        (1u << 5)
#define  GRSTCTL_RXFFLSH        (1u << 4)
#define  GRSTCTL_IN_TKNQ_FLSH   (1u << 3)
#define  GRSTCTL_CSFTRST        (1u << 0)
#define DWC2_GINTSTS            0x014u
#define DWC2_GINTMSK            0x018u
#define  GINT_WKUPINT           (1u << 31)  /* resume / remote wakeup detected    */
#define  GINT_SESSREQINT        (1u << 30)  /* device mode: VBUS valid (new session) */
#define  GINT_OEPINT            (1u << 19)
#define  GINT_IEPINT            (1u << 18)
#define  GINT_ENUMDONE          (1u << 13)
#define  GINT_USBRST            (1u << 12)
#define  GINT_USBSUSP           (1u << 11)
#define  GINT_ERLYSUSP          (1u << 10)
#define  GINT_GOUTNAKEFF        (1u << 7)
#define  GINT_GINNAKEFF         (1u << 6)
#define  GINT_NPTXFEMP          (1u << 5)
#define  GINT_RXFLVL            (1u << 4)
#define  GINT_SOF               (1u << 3)
#define  GINT_OTGINT            (1u << 2)
#define  GINT_MODEMIS           (1u << 1)
#define  GINT_CURMOD_HOST       (1u << 0)
#define DWC2_GRXSTSR            0x01Cu      /* read RX status (peek)              */
#define DWC2_GRXSTSP            0x020u      /* read + pop RX status               */
#define  GRXSTS_EPNUM(v)        ((v) & 0xFu)
#define  GRXSTS_BCNT(v)         (((v) >> 4) & 0x7FFu)
#define  GRXSTS_DPID(v)         (((v) >> 15) & 3u)
#define  GRXSTS_PKTSTS(v)       (((v) >> 17) & 0xFu)
#define  PKTSTS_GOUTNAK         1u          /* global OUT NAK effective           */
#define  PKTSTS_OUT_DATA        2u          /* OUT data packet received           */
#define  PKTSTS_OUT_DONE        3u          /* OUT transfer completed             */
#define  PKTSTS_SETUP_DONE      4u          /* SETUP stage done (next token seen) */
#define  PKTSTS_SETUP_DATA      6u          /* SETUP packet received (8 bytes)    */
#define DWC2_GRXFSIZ            0x024u
#define DWC2_GNPTXFSIZ          0x028u      /* device: EP0 TX FIFO (start | depth << 16) */
#define DWC2_GNPTXSTS           0x02Cu
#define DWC2_GSNPSID            0x040u
#define  GSNPSID_ID_MASK        0xFFFF0000u
#define  GSNPSID_ID             0x4F540000u /* "OT" */
#define DWC2_GHWCFG1            0x044u
#define DWC2_GHWCFG2            0x048u
#define  GHWCFG2_ARCH(v)        (((v) >> 3) & 3u)     /* 0 slave, 1 ext DMA, 2 int DMA */
#define  GHWCFG2_HS_PHY(v)      (((v) >> 6) & 3u)     /* 1 UTMI+, 2 ULPI, 3 both      */
#define  GHWCFG2_FS_PHY(v)      (((v) >> 8) & 3u)
#define  GHWCFG2_NUM_DEV_EP(v)  (((v) >> 10) & 0xFu)  /* endpoints besides EP0        */
#define  GHWCFG2_DYNAMIC_FIFO   (1u << 19)
#define DWC2_GHWCFG3            0x04Cu
#define  GHWCFG3_XFER_W(v)      ((v) & 0xFu)          /* XferSize width - 11          */
#define  GHWCFG3_PKT_W(v)       (((v) >> 4) & 7u)     /* PktCnt width - 4             */
#define  GHWCFG3_DFIFO_DEPTH(v) (((v) >> 16) & 0xFFFFu)
#define DWC2_GHWCFG4            0x050u
#define  GHWCFG4_NUM_IN_EPS(v)  (((v) >> 26) & 0xFu)  /* dedicated TX FIFOs (1..n)    */
#define  GHWCFG4_DED_FIFO_EN    (1u << 25)
#define  GHWCFG4_UTMI_WIDTH(v)  (((v) >> 14) & 3u)    /* 0: 8, 1: 16, 2: 8 or 16 bit  */
#define DWC2_GDFIFOCFG          0x05Cu
#define DWC2_DIEPTXF(n)         (0x104u + ((u32)(n) - 1u) * 4u)   /* n = 1..15  */
#define  FIFOSIZE(start, depth) (((u32)(start) & 0xFFFFu) | ((u32)(depth) << 16))
#define  FIFOSIZE_DEPTH(v)      (((v) >> 16) & 0xFFFFu)

/* ---- device mode registers ------------------------------------------------------ */
#define DWC2_DCFG               0x800u
#define  DCFG_DEVSPD_MASK       3u
#define  DCFG_DEVSPD_HS         0u
#define  DCFG_DEVSPD_FS         1u          /* full speed on the HS (UTMI+) PHY   */
#define  DCFG_NZ_STS_OUT_HSHK   (1u << 2)
#define  DCFG_DEVADDR_MASK      (0x7Fu << 4)
#define  DCFG_DEVADDR(a)        ((u32)(a) << 4)
#define  DCFG_EPMISCNT(x)       ((u32)(x) << 18)
#define DWC2_DCTL               0x804u
#define  DCTL_CGOUTNAK          (1u << 10)
#define  DCTL_SGOUTNAK          (1u << 9)
#define  DCTL_CGNPINNAK         (1u << 8)
#define  DCTL_SGNPINNAK         (1u << 7)
#define  DCTL_GOUTNAKSTS        (1u << 3)
#define  DCTL_SFTDISCON         (1u << 1)   /* 1 = D+ pull-up off (soft disconnect) */
#define DWC2_DSTS               0x808u
#define  DSTS_SUSPSTS           (1u << 0)
#define  DSTS_ENUMSPD(v)        (((v) >> 1) & 3u)     /* 0 HS, 1 FS, 2 LS, 3 FS48     */
#define DWC2_DIEPMSK            0x810u
#define DWC2_DOEPMSK            0x814u
#define DWC2_DAINT              0x818u
#define DWC2_DAINTMSK           0x81Cu
#define  DAINT_IN(n)            (1u << (n))
#define  DAINT_OUT(n)           (1u << ((n) + 16))
#define DWC2_DIEPEMPMSK         0x834u      /* per IN EP: TxFEmp interrupt enable */

#define DWC2_DIEPCTL(n)         (0x900u + (u32)(n) * 0x20u)
#define DWC2_DIEPINT(n)         (0x908u + (u32)(n) * 0x20u)
#define DWC2_DIEPTSIZ(n)        (0x910u + (u32)(n) * 0x20u)
#define DWC2_DTXFSTS(f)         (0x918u + (u32)(f) * 0x20u)   /* f = TX FIFO number */
#define DWC2_DOEPCTL(n)         (0xB00u + (u32)(n) * 0x20u)
#define DWC2_DOEPINT(n)         (0xB08u + (u32)(n) * 0x20u)
#define DWC2_DOEPTSIZ(n)        (0xB10u + (u32)(n) * 0x20u)
/* DxEPCTL */
#define  EPCTL_EPENA            (1u << 31)
#define  EPCTL_EPDIS            (1u << 30)
#define  EPCTL_SETD1PID         (1u << 29)
#define  EPCTL_SETD0PID         (1u << 28)
#define  EPCTL_SNAK             (1u << 27)
#define  EPCTL_CNAK             (1u << 26)
#define  EPCTL_TXFNUM_MASK      (0xFu << 22)
#define  EPCTL_TXFNUM(f)        ((u32)(f) << 22)
#define  EPCTL_GET_TXFNUM(v)    (((v) >> 22) & 0xFu)
#define  EPCTL_STALL            (1u << 21)
#define  EPCTL_EPTYPE_MASK      (3u << 18)
#define  EPCTL_EPTYPE(t)        ((u32)(t) << 18)      /* CZ_USB_EP_* values match */
#define  EPCTL_NAKSTS           (1u << 17)
#define  EPCTL_DPID             (1u << 16)
#define  EPCTL_USBACTEP         (1u << 15)
#define  EPCTL_MPS_MASK         0x7FFu
#define  EPCTL_ACTION_BITS      (EPCTL_EPDIS | EPCTL_SETD1PID | EPCTL_SETD0PID | EPCTL_SNAK | EPCTL_CNAK)
#define  EP0CTL_MPS_64          0u          /* EP0: MPS field (bits 1:0) encoding  */
/* DxEPINT */
#define  EPINT_XFERCOMPL        (1u << 0)
#define  EPINT_EPDISBLD         (1u << 1)
#define  EPINT_AHBERR           (1u << 2)
#define  EPINT_SETUP            (1u << 3)   /* OUT: SETUP phase done              */
#define  EPINT_TIMEOUT          (1u << 3)   /* IN: timeout (control)              */
#define  EPINT_OUTTKNEPDIS      (1u << 4)
#define  EPINT_STSPHSERCVD      (1u << 5)
#define  EPINT_INEPNAKEFF       (1u << 6)   /* IN: NAK effective                  */
#define  EPINT_B2BSETUP         (1u << 6)   /* OUT: > 3 back-to-back SETUPs       */
#define  EPINT_TXFEMP           (1u << 7)   /* IN: TX FIFO empty (status, not W1C) */
/* DxEPTSIZ */
#define  TSIZ_XFERSIZE(x)       ((u32)(x) & 0x7FFFFu)
#define  TSIZ_PKTCNT(x)         (((u32)(x) & 0x3FFu) << 19)
#define  TSIZ_GET_XFERSIZE(v)   ((v) & 0x7FFFFu)
#define  TSIZ_GET_PKTCNT(v)     (((v) >> 19) & 0x3FFu)
#define  TSIZ_MC(x)             (((u32)(x) & 3u) << 29)
#define  TSIZ_SUPCNT(x)         (((u32)(x) & 3u) << 29)  /* DOEPTSIZ0 only */

#define DWC2_PCGCTL             0xE00u      /* power and clock gating             */
#define DWC2_FIFO(n)            (0x1000u + (u32)(n) * 0x1000u)  /* EP n push / RX pop */

#define DWC2_REG_SPAN           0x11000u

/* ---- host mode (dwc2_host.c) ------------------------------------------------------ */
#define  GOTGCTL_HSTSETHNPEN    (1u << 10)
#define  GINT_CONIDSTSCHNG      (1u << 28)  /* ID pin changed (the Host/Slave switch) */
#define  GINT_DISCONNINT        (1u << 29)  /* host: device disconnected          */
#define  GINT_HCHINT            (1u << 25)  /* host: a channel interrupt (HAINT)  */
#define  GINT_PRTINT            (1u << 24)  /* host: root port changed (HPRT0)    */
#define  GAHBCFG_HBSTLEN(x)     ((u32)(x) << 1)       /* 3 = INCR4                    */
#define  GHWCFG2_NUM_HOST_CH(v) ((((v) >> 14) & 0xFu) + 1u)
#define DWC2_HPTXFSIZ           0x100u      /* host periodic TX FIFO (start | depth << 16) */
#define DWC2_HCFG               0x400u
#define  HCFG_FSLSPCLKSEL_MASK  3u          /* 0 = 30/60 MHz (UTMI+ PHY)          */
#define  HCFG_FSLSSUPP          (1u << 2)
#define DWC2_HFIR               0x404u
#define  HFIR_FRINT_MASK        0xFFFFu
#define DWC2_HFNUM              0x408u
#define DWC2_HPTXSTS            0x410u
#define DWC2_HAINT              0x414u
#define DWC2_HAINTMSK           0x418u
#define DWC2_HPRT0              0x440u
#define  HPRT_CONNSTS           (1u << 0)
#define  HPRT_CONNDET           (1u << 1)   /* W1C                                */
#define  HPRT_ENA               (1u << 2)   /* W1C: writing 1 disables the port   */
#define  HPRT_ENCHNG            (1u << 3)   /* W1C                                */
#define  HPRT_OVRCURRACT        (1u << 4)
#define  HPRT_OVRCURRCHNG       (1u << 5)   /* W1C                                */
#define  HPRT_RES               (1u << 6)
#define  HPRT_SUSP              (1u << 7)
#define  HPRT_RST               (1u << 8)
#define  HPRT_LNSTS(v)          (((v) >> 10) & 3u)
#define  HPRT_PWR               (1u << 12)
#define  HPRT_SPD(v)            (((v) >> 17) & 3u)    /* 0 high, 1 full, 2 low speed   */
#define  HPRT_W1C               (HPRT_CONNDET | HPRT_ENA | HPRT_ENCHNG | HPRT_OVRCURRCHNG)
#define DWC2_HCCHAR(n)          (0x500u + (u32)(n) * 0x20u)
#define  HCCHAR_MPS(x)          ((u32)(x) & 0x7FFu)
#define  HCCHAR_EPNUM(x)        (((u32)(x) & 0xFu) << 11)
#define  HCCHAR_EPDIR_IN        (1u << 15)
#define  HCCHAR_LSPDDEV         (1u << 17)
#define  HCCHAR_EPTYPE(t)       (((u32)(t) & 3u) << 18)  /* CZ_USB_EP_* values      */
#define  HCCHAR_MC(x)           (((u32)(x) & 3u) << 20)
#define  HCCHAR_DEVADDR(a)      (((u32)(a) & 0x7Fu) << 22)
#define  HCCHAR_ODDFRM          (1u << 29)
#define  HCCHAR_CHDIS           (1u << 30)
#define  HCCHAR_CHENA           (1u << 31)
#define DWC2_HCSPLT(n)          (0x504u + (u32)(n) * 0x20u)
#define  HCSPLT_PRTADDR(p)      ((u32)(p) & 0x7Fu)       /* the TT hub's port        */
#define  HCSPLT_HUBADDR(a)      (((u32)(a) & 0x7Fu) << 7)
#define  HCSPLT_XACTPOS_ALL     (3u << 14)
#define  HCSPLT_COMPSPLT        (1u << 16)
#define  HCSPLT_SPLTENA         (1u << 31)
#define DWC2_HCINT(n)           (0x508u + (u32)(n) * 0x20u)
#define DWC2_HCINTMSK(n)        (0x50Cu + (u32)(n) * 0x20u)
#define  HCINT_XFERCOMPL        (1u << 0)
#define  HCINT_CHHLTD           (1u << 1)
#define  HCINT_AHBERR           (1u << 2)
#define  HCINT_STALL            (1u << 3)
#define  HCINT_NAK              (1u << 4)
#define  HCINT_ACK              (1u << 5)
#define  HCINT_NYET             (1u << 6)
#define  HCINT_XACTERR          (1u << 7)
#define  HCINT_BBLERR           (1u << 8)
#define  HCINT_FRMOVRUN         (1u << 9)
#define  HCINT_DATATGLERR       (1u << 10)
#define  HCINT_ALL              0x7FFu
#define DWC2_HCTSIZ(n)          (0x510u + (u32)(n) * 0x20u)
#define  HCTSIZ_XFERSIZE(x)     ((u32)(x) & 0x7FFFFu)
#define  HCTSIZ_PKTCNT(x)       (((u32)(x) & 0x3FFu) << 19)
#define  HCTSIZ_PID(p)          (((u32)(p) & 3u) << 29)
#define  HCTSIZ_DOPNG           (1u << 31)
#define  HCTSIZ_GET_XFERSIZE(v) ((v) & 0x7FFFFu)
#define  HCTSIZ_GET_PKTCNT(v)   (((v) >> 19) & 0x3FFu)
#define  HCTSIZ_GET_PID(v)      (((v) >> 29) & 3u)
#define  HC_PID_DATA0           0u
#define  HC_PID_DATA2           1u
#define  HC_PID_DATA1           2u
#define  HC_PID_SETUP           3u          /* MDATA for periodic OUT              */
#define DWC2_HCDMA(n)           (0x514u + (u32)(n) * 0x20u)
#define DWC2_MAX_HOST_CH        16
