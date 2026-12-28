/* CYW43436 (brcmfmac family) host<->dongle protocol helpers.
 *
 * Pure, portable code: no hardware access, no kernel calls.  Built into the
 * kernel (drivers/wifi/cyw43) and into the host unit tests (tests/host/wifi).
 *
 * Layers (all little endian unless noted):
 *   SDPCM  12-byte bus header on every F2 frame: len, ~len, seq, channel,
 *          nextlen, data offset, flow-control mask, tx credit window, version.
 *   BCDC   16-byte control header for ioctls/iovars on the control channel.
 *   BDC    4-byte header in front of Ethernet frames (data + event channel).
 *   Events Ethernet frames with ethertype 0x886C carrying a big-endian
 *          bcm_event header (48 bytes) + event data (e.g. escan results).
 */
#pragma once
#include <cz/types.h>
#include <cz/wireless.h>

/* ---- SDPCM -------------------------------------------------------------- */
#define CYW_SDPCM_HDR_LEN   12
#define CYW_SDPCM_DATA_PAD  2      /* extra pad before BDC on data frames */
#define CYW_CHAN_CTRL       0
#define CYW_CHAN_EVENT      1
#define CYW_CHAN_DATA       2
#define CYW_CHAN_GLOM       3
#define CYW_MAX_FRAME       2048   /* largest F2 frame we accept */
#define CYW_IOCTL_MAX_TX    1500   /* largest control frame we send (see cyw_ioctl_frame) */

typedef struct {
    u16 len;        /* whole frame incl. header (0 = no frame) */
    u8  seq;
    u8  chan;       /* CYW_CHAN_* (low nibble of byte 5) */
    u8  flags;      /* high nibble of byte 5 */
    u8  nextlen;
    u8  doffset;    /* payload offset from frame start */
    u8  fcmask;     /* per-priority flow control bits from the dongle */
    u8  window;     /* highest tx seq the dongle accepts (credit) */
    u8  version;
} cyw_sdpcm_t;

/* Write a 12-byte SDPCM header. */
void cyw_sdpcm_put(u8 *buf, u16 total_len, u8 seq, u8 chan, u8 doffset);
/* Parse/validate a header. Returns 0 ok, 1 = empty (len 0: no frame pending),
 * -CZ_EPROTO bad length check / offsets. */
int  cyw_sdpcm_parse(const u8 *buf, cyw_sdpcm_t *h);
/* Credit check: may a frame with sequence `seq` be sent given window `max`? */
static inline bool cyw_credit_ok(u8 seq, u8 max)
{
    u8 d = (u8)(max - seq);
    return d != 0 && (d & 0x80) == 0;
}

/* ---- BCDC (control channel) --------------------------------------------- */
#define CYW_CDC_HDR_LEN     16
#define CYW_CDCF_ERROR      0x01
#define CYW_CDCF_SET        0x02

/* Build a complete control frame (SDPCM + CDC + payload) for an ioctl.
 *   data/dlen  bytes sent (e.g. "iovar\0" + value)
 *   rlen       bytes of response expected (GET); the payload area is
 *              max(dlen, rlen) for GET, dlen for SET.
 * The CDC length always gives the whole payload, but a GET frame is cut to
 * CYW_IOCTL_MAX_TX bytes (never below the request itself): the firmware does
 * not answer a larger control frame (seen on the 43439 with a 1928-byte
 * "counters" get; Infineon WHD cuts every ioctl frame to 1500 bytes too).
 * Returns the frame length to send, or 0 if it does not fit in max. */
size_t cyw_ioctl_frame(u8 *buf, size_t max, u8 seq, u16 reqid, u32 cmd, bool set,
                       const void *data, size_t dlen, size_t rlen);

/* An Ethernet frame carrying TCP over IPv4 without payload (a pure ACK, or a
 * SYN/FIN/RST without data).  For the TX statistics. */
bool cyw_is_pure_tcp_ack(const u8 *eth, size_t len);

typedef struct {
    u32 cmd;
    u32 len;
    u16 flags;      /* CYW_CDCF_* */
    u16 id;         /* request id */
    i32 status;     /* firmware error (negative BCME_*) */
    const u8 *data; /* response payload */
    size_t data_len;
} cyw_cdc_t;
/* Parse a CDC header + payload (frame payload after doffset). */
int  cyw_cdc_parse(const u8 *p, size_t len, cyw_cdc_t *c);

/* Assemble "name\0" + value into buf. Returns length or 0 on overflow. */
size_t cyw_iovar_put(u8 *buf, size_t max, const char *name, const void *val, size_t vlen);

/* ---- BDC / data frames -------------------------------------------------- */
#define CYW_BDC_HDR_LEN     4
#define CYW_BDC_VERSION     2
/* Build SDPCM + pad + BDC + Ethernet frame. Returns length or 0 on overflow. */
size_t cyw_data_frame(u8 *buf, size_t max, u8 seq, const void *eth, size_t len);
/* Locate the Ethernet frame inside a data/event SDPCM frame.  Returns the
 * offset of the Ethernet header from the start of the frame, or <0. */
int  cyw_bdc_payload(const u8 *frame, const cyw_sdpcm_t *h);

/* ---- events ------------------------------------------------------------- */
#define CYW_ETHERTYPE_BRCM  0x886C
enum {
    CYW_E_SET_SSID = 0, CYW_E_JOIN = 1, CYW_E_START = 2, CYW_E_AUTH = 3, CYW_E_AUTH_IND = 4,
    CYW_E_DEAUTH = 5, CYW_E_DEAUTH_IND = 6, CYW_E_ASSOC = 7, CYW_E_ASSOC_IND = 8,
    CYW_E_REASSOC = 9, CYW_E_REASSOC_IND = 10, CYW_E_DISASSOC = 11, CYW_E_DISASSOC_IND = 12,
    CYW_E_LINK = 16, CYW_E_MIC_ERROR = 17, CYW_E_ROAM = 19, CYW_E_PRUNE = 23,
    CYW_E_SCAN_COMPLETE = 26, CYW_E_PSK_SUP = 46, CYW_E_COUNTRY_CHANGED = 47,
    CYW_E_IF = 54, CYW_E_RSSI = 56, CYW_E_ESCAN_RESULT = 69,
};
/* event status codes */
enum { CYW_E_STATUS_SUCCESS = 0, CYW_E_STATUS_FAIL = 1, CYW_E_STATUS_TIMEOUT = 2,
       CYW_E_STATUS_NO_NETWORKS = 3, CYW_E_STATUS_ABORT = 4, CYW_E_STATUS_UNSOLICITED = 6,
       CYW_E_STATUS_PARTIAL = 8 };
#define CYW_SUP_KEYED 6     /* E_PSK_SUP status: 4-way handshake complete */

typedef struct {
    u16  version, flags;
    u32  type, status, reason, auth_type, datalen;
    u8   addr[6];
    u8   ifidx, bsscfgidx;
    const u8 *data;
    size_t data_len;
} cyw_event_t;
bool cyw_is_event(const u8 *eth, size_t len);
/* Parse a Broadcom event Ethernet frame. 0 ok, <0 not an event / malformed. */
int  cyw_event_parse(const u8 *eth, size_t len, cyw_event_t *ev);
const char *cyw_event_name(u32 type);
/* Bitmask (16 bytes, events 0..127) of the events the driver needs. */
void cyw_event_mask(u8 mask[16]);

/* ---- scan --------------------------------------------------------------- */
#define CYW_ESCAN_PARAMS_LEN 76
size_t cyw_escan_params(u8 *buf, size_t max, u16 sync_id, bool passive);
/* Parse one wl_bss_info record into ap. Returns record length or <0. */
int  cyw_bss_parse(const u8 *bss, size_t len, cz_wifi_ap_t *ap);
/* Parse an E_ESCAN_RESULT event payload; merges the BSSs into list[*n]
 * (dedupe by SSID keeping the strongest; hidden SSIDs skipped).
 * Returns number of BSS records seen or <0. */
int  cyw_escan_parse(const u8 *data, size_t len, cz_wifi_ap_t *list, int *n, int max);
/* Insert/merge one AP into a list (dedupe by SSID, keep strongest RSSI). */
void cyw_ap_merge(cz_wifi_ap_t *list, int *n, int max, const cz_wifi_ap_t *ap);
/* Security from capability + IEs (CZ_WIFI_SEC_*). */
int  cyw_ie_security(u16 capability, const u8 *ies, size_t len);

/* ---- join --------------------------------------------------------------- */
#define CYW_SSID_PARAM_LEN  36
#define CYW_PMK_PARAM_LEN   68
#define CYW_COUNTRY_PARAM_LEN 12
size_t cyw_ssid_param(u8 *buf, const char *ssid);       /* {u32 len; u8 ssid[32]} */
/* wsec_pmk parameter. 8..63 chars = passphrase, 64 hex chars = raw PMK.
 * Returns CYW_PMK_PARAM_LEN or 0 if the key is invalid. */
size_t cyw_pmk_param(u8 *buf, const char *pass);
size_t cyw_country_param(u8 *buf, const char *cc);      /* "DE" -> params, 0 invalid */

/* Security configuration for a join (values for wsec / wpa_auth / auth / mfp).
 * sup: the firmware's own supplicant runs the 4-way handshake ("sup_wpa");
 * psk: give it the passphrase / PMK (wsec_pmk); sae: give it the SAE password
 * ("sae_password", WPA3-Personal, done in the chip by firmware with "sae"). */
typedef struct { u32 wsec, wpa_auth, auth, mfp; bool sup, psk, sae; } cyw_secparams_t;
int  cyw_sec_params(int security, cyw_secparams_t *p);  /* -CZ_ENOSYS for WEP */
/* sae_password parameter {u16 len; u8 password[128]}: 1..128 characters.
 * Returns CYW_SAE_PARAM_LEN or 0 if the password is invalid. */
#define CYW_SAE_PARAM_LEN   130
size_t cyw_sae_password_param(u8 *buf, const char *pass);

/* Join progress state machine fed with firmware events. */
typedef struct {
    bool secure;        /* expecting a 4-way handshake */
    bool ssid_ok, link, keyed, auth_fail;
    bool sae;           /* WPA3: the 802.11 authentication is SAE, it checks the password */
    bool auth_noreply;  /* the AP did not answer the 802.11 authentication */
    int  result;        /* 0 pending, 1 done, <0 -CZ_E* */
} cyw_join_t;
void cyw_join_start(cyw_join_t *j, bool secure);
/* Returns 0 still pending, 1 joined, <0 failed (-CZ_ENOENT no network,
 * -CZ_EAUTH auth/handshake failed, -CZ_EHOSTUNREACH the AP did not answer
 * the 802.11 authentication: not a password problem, -CZ_EIO other). */
int  cyw_join_event(cyw_join_t *j, const cyw_event_t *ev);

/* ---- NVRAM / firmware ---------------------------------------------------- */
/* Condense an NVRAM text file in place into the "k=v\0k=v\0\0" image the
 * firmware expects (comments/blank lines removed), zero padded to a
 * multiple of 4.  buf must have room for len + 5 bytes. Returns new length. */
size_t cyw_nvram_condense(char *buf, size_t len);
/* Length token written to the last word of RAM. */
static inline u32 cyw_nvram_token(size_t padded_len)
{
    u32 words = (u32)(padded_len / 4);
    return (~words << 16) | (words & 0xFFFF);
}
/* A firmware set: file names (no directory) of the firmware image, its NVRAM
 * and the optional CLM blob (NULL = the firmware's built-in table). */
typedef struct {
    const char *fw, *nvram, *clm;
    const char *what;                 /* chip / board variant, for the log */
} cyw_fwset_t;
/* Firmware sets to try, best first, for the chip read from the backplane
 * (chip id + rev of chipcommon).  The order follows the Raspberry Pi OS
 * mapping for the Compute Module 0 (RPi-Distro/firmware-nonfree symlinks
 * brcmfmac43430-sdio.raspberrypi,0-compute-module.* and
 * brcmfmac43439-sdio.raspberrypi,0-compute-module.*): the CM0 has no
 * external 32 kHz LPO, so the ".nolpo.txt" NVRAM comes first.  Returns the
 * number of sets (0 = chip not supported). */
int  cyw_fw_candidates(u32 chipid, u32 chiprev, cyw_fwset_t *out, int max);
#define CYW_CHIP_43430  43430         /* 0xA9A6: CYW43438 (rev 1), CYW43436s (rev 1), CYW43436 (rev 2+) */
#define CYW_CHIP_43439  43439         /* 0xA9AF: CYW43439 (CM0 variant, Pico W) */

/* ---- silicon backplane enumeration ROM ---------------------------------- */
#define CYW_CORE_CHIPCOMMON 0x800
#define CYW_CORE_D11        0x812
#define CYW_CORE_SOCRAM     0x80E
#define CYW_CORE_SDIO_DEV   0x829
#define CYW_CORE_ARM_CM3    0x82A
#define CYW_CORE_ARM_7TDMI  0x825
#define CYW_CORE_ARM_CR4    0x83E
typedef struct {
    u32 chipcommon;            /* core register bases (slave port 0) */
    u32 sdio, socram, arm, d11;
    u32 arm_wrap, socram_wrap, d11_wrap, sdio_wrap;  /* agent/wrapper regs */
    u16 arm_core;              /* CYW_CORE_ARM_* */
    u8  sdio_rev, socram_rev;
} cyw_cores_t;
/* Parse EROM words (little endian bytes). Returns number of cores found
 * or <0. Fields of cores not present are left untouched. */
int  cyw_erom_parse(const u8 *erom, size_t len, cyw_cores_t *c);
/* Known layout of the CYW43430/43436 (used if the EROM scan fails). */
void cyw_cores_default_43430(cyw_cores_t *c);

/* ---- little helpers ------------------------------------------------------ */
static inline void cyw_put16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static inline void cyw_put32(u8 *p, u32 v)
{
    p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24);
}
static inline u16 cyw_get16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static inline u32 cyw_get32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}
static inline u16 cyw_get16be(const u8 *p) { return (u16)((p[0] << 8) | p[1]); }
static inline u32 cyw_get32be(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}
