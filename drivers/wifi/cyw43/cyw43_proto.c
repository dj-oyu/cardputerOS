/* CYW43436 protocol helpers: SDPCM / BCDC / BDC framing, firmware events,
 * escan results, join state machine, NVRAM condensing, EROM parsing.
 * Portable (host unit tests in tests/host/wifi). Original implementation
 * written from the protocol descriptions; see docs/modules/wifi.md. */
#include "cyw43_proto.h"
#include <string.h>

/* ---- SDPCM --------------------------------------------------------------- */
void cyw_sdpcm_put(u8 *buf, u16 total_len, u8 seq, u8 chan, u8 doffset)
{
    cyw_put16(buf + 0, total_len);
    cyw_put16(buf + 2, (u16)~total_len);
    buf[4] = seq;
    buf[5] = chan & 0x0F;
    buf[6] = 0;            /* nextlen */
    buf[7] = doffset;
    buf[8] = 0;            /* flow control */
    buf[9] = 0;            /* credit (dongle -> host only) */
    buf[10] = 0;           /* version */
    buf[11] = 0;
}

int cyw_sdpcm_parse(const u8 *buf, cyw_sdpcm_t *h)
{
    u16 len = cyw_get16(buf), chk = cyw_get16(buf + 2);
    memset(h, 0, sizeof(*h));
    if (len == 0 && chk == 0)
        return 1;
    if ((u16)(len ^ chk) != 0xFFFF)
        return -CZ_EPROTO;
    if (len < CYW_SDPCM_HDR_LEN || len > CYW_MAX_FRAME)
        return -CZ_EPROTO;
    h->len = len;
    h->seq = buf[4];
    h->chan = buf[5] & 0x0F;
    h->flags = buf[5] >> 4;
    h->nextlen = buf[6];
    h->doffset = buf[7];
    h->fcmask = buf[8];
    h->window = buf[9];
    h->version = buf[10];
    if (h->doffset < CYW_SDPCM_HDR_LEN || h->doffset > len)
        return -CZ_EPROTO;
    return 0;
}

/* ---- BCDC ---------------------------------------------------------------- */
size_t cyw_ioctl_frame(u8 *buf, size_t max, u8 seq, u16 reqid, u32 cmd, bool set,
                       const void *data, size_t dlen, size_t rlen)
{
    size_t pay = set ? dlen : CZ_MAX(dlen, rlen);
    size_t total = CYW_SDPCM_HDR_LEN + CYW_CDC_HDR_LEN + pay;
    if (total > max || total > CYW_MAX_FRAME)
        return 0;
    size_t sent = pay;                          /* payload bytes in this frame */
    if (!set && total > CYW_IOCTL_MAX_TX) {     /* send the request, ask for the whole answer */
        total = CZ_MAX(CYW_SDPCM_HDR_LEN + CYW_CDC_HDR_LEN + dlen, (size_t)CYW_IOCTL_MAX_TX);
        sent = total - CYW_SDPCM_HDR_LEN - CYW_CDC_HDR_LEN;
    }
    cyw_sdpcm_put(buf, (u16)total, seq, CYW_CHAN_CTRL, CYW_SDPCM_HDR_LEN);
    u8 *c = buf + CYW_SDPCM_HDR_LEN;
    cyw_put32(c + 0, cmd);
    cyw_put32(c + 4, (u32)pay);
    cyw_put32(c + 8, ((u32)reqid << 16) | (set ? CYW_CDCF_SET : 0));   /* ifidx 0 */
    cyw_put32(c + 12, 0);
    u8 *p = c + CYW_CDC_HDR_LEN;
    memset(p, 0, sent);
    if (dlen && data)
        memcpy(p, data, dlen);
    return total;
}

bool cyw_is_pure_tcp_ack(const u8 *eth, size_t len)
{
    if (len < 14 + 20 + 20 || cyw_get16be(eth + 12) != 0x0800)
        return false;
    const u8 *ip = eth + 14;
    size_t ihl = (size_t)(ip[0] & 0x0F) * 4, tot = cyw_get16be(ip + 2);
    if ((ip[0] >> 4) != 4 || ip[9] != 6 || ihl < 20 || tot < ihl + 20 || 14 + tot > len)
        return false;
    size_t thl = (size_t)(ip[ihl + 12] >> 4) * 4;
    return thl >= 20 && tot == ihl + thl;
}

int cyw_cdc_parse(const u8 *p, size_t len, cyw_cdc_t *c)
{
    if (len < CYW_CDC_HDR_LEN)
        return -CZ_EPROTO;
    u32 flags = cyw_get32(p + 8);
    c->cmd = cyw_get32(p);
    c->len = cyw_get32(p + 4);
    c->flags = (u16)(flags & 0xFFFF);
    c->id = (u16)(flags >> 16);
    c->status = (i32)cyw_get32(p + 12);
    c->data = p + CYW_CDC_HDR_LEN;
    c->data_len = len - CYW_CDC_HDR_LEN;
    if (c->data_len > c->len)
        c->data_len = c->len;
    return 0;
}

size_t cyw_iovar_put(u8 *buf, size_t max, const char *name, const void *val, size_t vlen)
{
    size_t n = strlen(name) + 1;
    if (n + vlen > max)
        return 0;
    memcpy(buf, name, n);
    if (vlen && val)
        memcpy(buf + n, val, vlen);
    return n + vlen;
}

/* ---- BDC / data ---------------------------------------------------------- */
size_t cyw_data_frame(u8 *buf, size_t max, u8 seq, const void *eth, size_t len)
{
    size_t off = CYW_SDPCM_HDR_LEN + CYW_SDPCM_DATA_PAD;
    size_t total = off + CYW_BDC_HDR_LEN + len;
    if (total > max || total > CYW_MAX_FRAME || len < 14)
        return 0;
    cyw_sdpcm_put(buf, (u16)total, seq, CYW_CHAN_DATA, (u8)off);
    buf[12] = buf[13] = 0;
    buf[off + 0] = CYW_BDC_VERSION << 4;   /* flags: version 2 */
    buf[off + 1] = 0;                      /* priority (best effort) */
    buf[off + 2] = 0;                      /* flags2: interface 0 */
    buf[off + 3] = 0;                      /* data offset (words) */
    memcpy(buf + off + CYW_BDC_HDR_LEN, eth, len);
    return total;
}

int cyw_bdc_payload(const u8 *frame, const cyw_sdpcm_t *h)
{
    size_t off = h->doffset;
    if (off + CYW_BDC_HDR_LEN > h->len)
        return -CZ_EPROTO;
    size_t eth = off + CYW_BDC_HDR_LEN + (size_t)frame[off + 3] * 4;
    if (eth + 14 > h->len)
        return -CZ_EPROTO;
    return (int)eth;
}

/* ---- events -------------------------------------------------------------- */
bool cyw_is_event(const u8 *eth, size_t len)
{
    return len >= 14 && cyw_get16be(eth + 12) == CYW_ETHERTYPE_BRCM;
}

#define EV_BCMETH_OFF  14
#define EV_MSG_OFF     24
#define EV_MSG_LEN     48

int cyw_event_parse(const u8 *eth, size_t len, cyw_event_t *ev)
{
    if (!cyw_is_event(eth, len) || len < EV_MSG_OFF + EV_MSG_LEN)
        return -CZ_EPROTO;
    const u8 *b = eth + EV_BCMETH_OFF;
    /* bcmeth header: subtype 0x8001, length, version, OUI 00:10:18, usr subtype 1 */
    if (cyw_get16be(b) != 0x8001 || b[5] != 0x00 || b[6] != 0x10 || b[7] != 0x18 ||
        cyw_get16be(b + 8) != 1)
        return -CZ_EPROTO;
    const u8 *m = eth + EV_MSG_OFF;
    memset(ev, 0, sizeof(*ev));
    ev->version = cyw_get16be(m + 0);
    ev->flags = cyw_get16be(m + 2);
    ev->type = cyw_get32be(m + 4);
    ev->status = cyw_get32be(m + 8);
    ev->reason = cyw_get32be(m + 12);
    ev->auth_type = cyw_get32be(m + 16);
    ev->datalen = cyw_get32be(m + 20);
    memcpy(ev->addr, m + 24, 6);
    ev->ifidx = m[46];
    ev->bsscfgidx = m[47];
    ev->data = m + EV_MSG_LEN;
    size_t avail = len - (EV_MSG_OFF + EV_MSG_LEN);
    ev->data_len = ev->datalen < avail ? ev->datalen : avail;
    return 0;
}

const char *cyw_event_name(u32 type)
{
    switch (type) {
    case CYW_E_SET_SSID: return "SET_SSID";
    case CYW_E_JOIN: return "JOIN";
    case CYW_E_START: return "START";
    case CYW_E_AUTH: return "AUTH";
    case CYW_E_AUTH_IND: return "AUTH_IND";
    case CYW_E_DEAUTH: return "DEAUTH";
    case CYW_E_DEAUTH_IND: return "DEAUTH_IND";
    case CYW_E_ASSOC: return "ASSOC";
    case CYW_E_ASSOC_IND: return "ASSOC_IND";
    case CYW_E_REASSOC: return "REASSOC";
    case CYW_E_REASSOC_IND: return "REASSOC_IND";
    case CYW_E_DISASSOC: return "DISASSOC";
    case CYW_E_DISASSOC_IND: return "DISASSOC_IND";
    case CYW_E_LINK: return "LINK";
    case CYW_E_MIC_ERROR: return "MIC_ERROR";
    case CYW_E_ROAM: return "ROAM";
    case CYW_E_PRUNE: return "PRUNE";
    case CYW_E_SCAN_COMPLETE: return "SCAN_COMPLETE";
    case CYW_E_PSK_SUP: return "PSK_SUP";
    case CYW_E_COUNTRY_CHANGED: return "COUNTRY_CHANGED";
    case CYW_E_IF: return "IF";
    case CYW_E_RSSI: return "RSSI";
    case CYW_E_ESCAN_RESULT: return "ESCAN_RESULT";
    default: return "?";
    }
}

void cyw_event_mask(u8 mask[16])
{
    static const u8 wanted[] = {
        CYW_E_SET_SSID, CYW_E_JOIN, CYW_E_AUTH, CYW_E_DEAUTH, CYW_E_DEAUTH_IND,
        CYW_E_ASSOC, CYW_E_REASSOC, CYW_E_DISASSOC, CYW_E_DISASSOC_IND, CYW_E_LINK,
        CYW_E_MIC_ERROR, CYW_E_ROAM, CYW_E_PRUNE, CYW_E_PSK_SUP, CYW_E_ESCAN_RESULT,
    };
    memset(mask, 0, 16);
    for (size_t i = 0; i < sizeof(wanted); i++)
        mask[wanted[i] / 8] |= (u8)(1u << (wanted[i] % 8));
}

/* ---- scan ---------------------------------------------------------------- */
size_t cyw_escan_params(u8 *buf, size_t max, u16 sync_id, bool passive)
{
    if (max < CYW_ESCAN_PARAMS_LEN)
        return 0;
    memset(buf, 0, CYW_ESCAN_PARAMS_LEN);
    cyw_put32(buf + 0, 1);          /* version */
    cyw_put16(buf + 4, 1);          /* action: start */
    cyw_put16(buf + 6, sync_id);
    /* 8: ssid {u32 len = 0; u8 ssid[32]} -> broadcast */
    memset(buf + 44, 0xFF, 6);      /* bssid: any */
    buf[50] = 2;                    /* bss type: any */
    buf[51] = passive ? 1 : 0;      /* scan type */
    cyw_put32(buf + 52, 0xFFFFFFFF);/* nprobes: default */
    cyw_put32(buf + 56, 0xFFFFFFFF);/* active dwell: default */
    cyw_put32(buf + 60, 0xFFFFFFFF);/* passive dwell: default */
    cyw_put32(buf + 64, 0xFFFFFFFF);/* home time: default */
    cyw_put32(buf + 68, 0);         /* channels: all, ssids: none */
    return CYW_ESCAN_PARAMS_LEN;
}

/* RSN / WPA information elements -> CZ_WIFI_SEC_* */
static int rsn_security(const u8 *ie, size_t len)
{
    /* version(2) group(4) npairwise(2) pairwise(4n) nakm(2) akm(4m) */
    if (len < 2 + 4 + 2)
        return CZ_WIFI_SEC_WPA2;
    size_t off = 2 + 4;
    u16 np = cyw_get16(ie + off);
    off += 2 + (size_t)np * 4;
    if (off + 2 > len)
        return CZ_WIFI_SEC_WPA2;
    u16 na = cyw_get16(ie + off);
    off += 2;
    bool psk = false, sae = false, other = false;
    for (u16 i = 0; i < na && off + 4 <= len; i++, off += 4) {
        const u8 *s = ie + off;
        if (s[0] == 0x00 && s[1] == 0x0F && s[2] == 0xAC) {
            if (s[3] == 2 || s[3] == 6)
                psk = true;
            else if (s[3] == 8 || s[3] == 24)
                sae = true;
            else
                other = true;
        } else {
            other = true;
        }
    }
    if (psk || other)
        return CZ_WIFI_SEC_WPA2;    /* transition mode joins as WPA2-PSK */
    if (sae)
        return CZ_WIFI_SEC_WPA3;
    return CZ_WIFI_SEC_WPA2;
}

int cyw_ie_security(u16 capability, const u8 *ies, size_t len)
{
    bool wpa = false;
    int rsn = -1;
    size_t off = 0;
    while (off + 2 <= len) {
        u8 id = ies[off], l = ies[off + 1];
        if (off + 2 + l > len)
            break;
        const u8 *d = ies + off + 2;
        if (id == 0x30)
            rsn = rsn_security(d, l);
        else if (id == 0xDD && l >= 4 && d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xF2 && d[3] == 0x01)
            wpa = true;
        off += 2 + (size_t)l;
    }
    if (rsn >= 0)
        return rsn;
    if (wpa)
        return CZ_WIFI_SEC_WPA;
    if (capability & 0x0010)        /* privacy */
        return CZ_WIFI_SEC_WEP;
    return CZ_WIFI_SEC_OPEN;
}

#define BSS_MIN_LEN 128

int cyw_bss_parse(const u8 *bss, size_t len, cz_wifi_ap_t *ap)
{
    if (len < BSS_MIN_LEN)
        return -CZ_EPROTO;
    u32 rec = cyw_get32(bss + 4);
    if (rec < BSS_MIN_LEN - 4 || rec > len)
        return -CZ_EPROTO;
    memset(ap, 0, sizeof(*ap));
    memcpy(ap->bssid, bss + 8, 6);
    u16 cap = cyw_get16(bss + 16);
    u8 sl = bss[18];
    if (sl > 32)
        sl = 32;
    memcpy(ap->ssid, bss + 19, sl);
    ap->ssid[sl] = 0;
    u16 chanspec = cyw_get16(bss + 72);
    i16 rssi = (i16)cyw_get16(bss + 78);
    u8 n_cap = bss[81], ctl_ch = bss[88];
    ap->channel = (n_cap && ctl_ch) ? ctl_ch : (u8)(chanspec & 0xFF);
    ap->rssi = (i8)CZ_CLAMP(rssi, -128, 127);
    u32 ie_off = cyw_get16(bss + 116), ie_len = cyw_get32(bss + 120);
    if (ie_off >= rec || ie_len > rec - ie_off)
        ie_len = 0;
    ap->security = (u8)cyw_ie_security(cap, ie_len ? bss + ie_off : NULL, ie_len);
    return (int)rec;
}

void cyw_ap_merge(cz_wifi_ap_t *list, int *n, int max, const cz_wifi_ap_t *ap)
{
    if (!ap->ssid[0])
        return;                       /* hidden network */
    for (int i = 0; i < *n; i++) {
        if (!strcmp(list[i].ssid, ap->ssid)) {
            if (ap->rssi > list[i].rssi)
                list[i] = *ap;
            return;
        }
    }
    if (*n < max)
        list[(*n)++] = *ap;
}

int cyw_escan_parse(const u8 *data, size_t len, cz_wifi_ap_t *list, int *n, int max)
{
    if (len < 12)
        return -CZ_EPROTO;
    u32 buflen = cyw_get32(data);
    if (buflen < 12)
        return -CZ_EPROTO;
    if (buflen < len)
        len = buflen;
    u16 count = cyw_get16(data + 10);
    size_t off = 12;
    int seen = 0;
    for (u16 i = 0; i < count && off < len; i++) {
        cz_wifi_ap_t ap;
        int r = cyw_bss_parse(data + off, len - off, &ap);
        if (r < 0)
            return seen ? seen : r;
        cyw_ap_merge(list, n, max, &ap);
        seen++;
        off += (size_t)r;
    }
    return seen;
}

/* ---- join ----------------------------------------------------------------- */
size_t cyw_ssid_param(u8 *buf, const char *ssid)
{
    size_t l = strlen(ssid);
    if (l > 32)
        l = 32;
    memset(buf, 0, CYW_SSID_PARAM_LEN);
    cyw_put32(buf, (u32)l);
    memcpy(buf + 4, ssid, l);
    return CYW_SSID_PARAM_LEN;
}

static bool is_hex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

size_t cyw_pmk_param(u8 *buf, const char *pass)
{
    size_t l = strlen(pass);
    u16 flags = 1;                    /* passphrase */
    if (l == 64) {
        for (size_t i = 0; i < 64; i++)
            if (!is_hex(pass[i]))
                return 0;
        flags = 0;                    /* hex PMK */
    } else if (l < 8 || l > 63) {
        return 0;
    }
    memset(buf, 0, CYW_PMK_PARAM_LEN);
    cyw_put16(buf, (u16)l);
    cyw_put16(buf + 2, flags);
    memcpy(buf + 4, pass, l);
    return CYW_PMK_PARAM_LEN;
}

size_t cyw_country_param(u8 *buf, const char *cc)
{
    if (!cc || strlen(cc) != 2)
        return 0;
    char a = cc[0], b = cc[1];
    if (a >= 'a' && a <= 'z') a = (char)(a - 32);
    if (b >= 'a' && b <= 'z') b = (char)(b - 32);
    if (a < 'A' || a > 'Z' || b < 'A' || b > 'Z')
        return 0;
    memset(buf, 0, CYW_COUNTRY_PARAM_LEN);
    buf[0] = (u8)a; buf[1] = (u8)b;           /* country_abbrev */
    cyw_put32(buf + 4, 0xFFFFFFFF);           /* rev: -1 = default */
    buf[8] = (u8)a; buf[9] = (u8)b;           /* ccode */
    return CYW_COUNTRY_PARAM_LEN;
}

int cyw_sec_params(int security, cyw_secparams_t *p)
{
    memset(p, 0, sizeof(*p));
    switch (security) {
    case CZ_WIFI_SEC_OPEN:
        return 0;
    case CZ_WIFI_SEC_WPA:
        p->wsec = 2 | 4;              /* TKIP | AES */
        p->wpa_auth = 0x04;           /* WPA_AUTH_PSK */
        p->sup = p->psk = true;
        return 0;
    case CZ_WIFI_SEC_WPA2:            /* also WPA2/WPA3 transition networks */
        p->wsec = 2 | 4;
        p->wpa_auth = 0x80;           /* WPA2_AUTH_PSK */
        p->sup = p->psk = true;
        return 0;
    case CZ_WIFI_SEC_WPA3:            /* WPA3-Personal only (SAE AKM, no PSK): as WHD does it */
        p->wsec = 4;                  /* AES (CCMP) */
        p->wpa_auth = 0x40000;        /* WPA3_AUTH_SAE_PSK */
        p->auth = 3;                  /* WL_AUTH_SAE */
        p->mfp = 2;                   /* WL_MFP_REQUIRED: WPA3 mandates PMF */
        p->sup = p->sae = true;
        return 0;
    default:                          /* WEP (obsolete) */
        return -CZ_ENOSYS;
    }
}

size_t cyw_sae_password_param(u8 *buf, const char *pass)
{
    size_t l = pass ? strlen(pass) : 0;
    if (l < 1 || l > CYW_SAE_PARAM_LEN - 2)
        return 0;
    memset(buf, 0, CYW_SAE_PARAM_LEN);
    cyw_put16(buf, (u16)l);
    memcpy(buf + 2, pass, l);
    return CYW_SAE_PARAM_LEN;
}

void cyw_join_start(cyw_join_t *j, bool secure)
{
    memset(j, 0, sizeof(*j));
    j->secure = secure;
}

int cyw_join_event(cyw_join_t *j, const cyw_event_t *ev)
{
    if (j->result)
        return j->result;
    switch (ev->type) {
    case CYW_E_SET_SSID:
        if (ev->status == CYW_E_STATUS_SUCCESS)
            j->ssid_ok = true;
        else if (ev->status == CYW_E_STATUS_NO_NETWORKS)
            j->result = j->auth_fail ? -CZ_EAUTH : -CZ_ENOENT;
        else
            j->result = j->auth_fail ? -CZ_EAUTH : j->auth_noreply ? -CZ_EHOSTUNREACH : -CZ_EIO;
        break;
    case CYW_E_AUTH:
        /* status TIMEOUT: our authentication frames got no answer.  Except
         * with SAE (WPA3), this step is open authentication and the password
         * comes later, in the 4-way handshake: so it is not a wrong password.
         * Seen on the device when joining again soon after leaving the AP
         * (gaps up to 40 s, HW_BRINGUP runs 23-24); the next attempt joins. */
        if (ev->status == CYW_E_STATUS_SUCCESS)
            j->auth_fail = j->auth_noreply = false;
        else if (ev->status == CYW_E_STATUS_TIMEOUT && !j->sae)
            j->auth_noreply = true;
        else if (ev->status != CYW_E_STATUS_UNSOLICITED)
            j->auth_fail = true;
        break;
    case CYW_E_LINK:
        if (ev->status != 0)
            break;
        if (ev->flags & 1)
            j->link = true;
        else if (j->link || j->ssid_ok)
            j->result = (j->secure && !j->keyed) ? -CZ_EAUTH : -CZ_ECONNRESET;
        break;
    case CYW_E_PSK_SUP:
        if (ev->status == CYW_SUP_KEYED)
            j->keyed = true;
        else if (j->secure)
            j->result = -CZ_EAUTH;
        break;
    case CYW_E_DEAUTH_IND:
    case CYW_E_DISASSOC_IND:
        if (j->secure && !j->keyed)
            j->result = -CZ_EAUTH;
        else if (j->link)
            j->result = -CZ_ECONNRESET;
        break;
    default:
        break;
    }
    if (!j->result && j->link && (!j->secure || j->keyed))
        j->result = 1;
    return j->result;
}

/* ---- NVRAM ---------------------------------------------------------------- */
size_t cyw_nvram_condense(char *buf, size_t len)
{
    size_t in = 0, out = 0;
    while (in < len) {
        size_t s = in, e;
        while (in < len && buf[in] != '\n' && buf[in] != '\0')
            in++;
        e = in;
        in++;                                     /* skip newline */
        while (s < e && (buf[s] == ' ' || buf[s] == '\t' || buf[s] == '\r'))
            s++;
        while (e > s && (buf[e - 1] == ' ' || buf[e - 1] == '\t' || buf[e - 1] == '\r'))
            e--;
        if (s == e || buf[s] == '#')
            continue;
        if (!memchr(buf + s, '=', e - s))
            continue;
        memmove(buf + out, buf + s, e - s);       /* out <= s always */
        out += e - s;
        buf[out++] = '\0';
    }
    buf[out++] = '\0';                            /* list terminator */
    while (out & 3)
        buf[out++] = '\0';
    return out;
}

/* Chip -> firmware mapping.  Linux (raspberrypi/linux brcmfmac sdio.c) names
 * 43430 rev 1 "brcmfmac43430-sdio" and rev >= 2 "brcmfmac43430b0-sdio"; Raspberry
 * Pi OS then symlinks per board (firmware-nonfree debian/added-firmware/brcm):
 *   CM0      43430 rev 1 -> brcmfmac43436s-sdio.bin + brcmfmac43436s-sdio.nolpo.txt
 *   CM0      43439       -> cyfmac43439-sdio.bin/.txt/.clm_blob
 *   Zero 2 W 43430 rev 1 -> brcmfmac43436s-sdio.bin + brcmfmac43436s-sdio.txt
 *   Zero 2 W 43430 rev 2 -> brcmfmac43436-sdio.bin/.txt/.clm_blob
 *   Pi 3B / Zero W 43430 rev 1 (CYW43438) -> cyfmac43430-sdio (our brcmfmac43430-sdio.*)
 * 43430 rev 1 is ambiguous (CYW43436s or CYW43438): the Cardputer Zero is a
 * CM0, so the 43436s sets come first and the 43438 one is the last resort. */
static const cyw_fwset_t fw_43430_r1[] = {
    { "brcmfmac43436s-sdio.bin", "brcmfmac43436s-sdio.nolpo.txt", NULL, "CYW43436s, no external LPO (CM0)" },
    { "brcmfmac43436s-sdio.bin", "brcmfmac43436s-sdio.txt", NULL, "CYW43436s, external LPO (Zero 2 W)" },
    { "brcmfmac43430-sdio.bin", "brcmfmac43430-sdio.txt", "brcmfmac43430-sdio.clm_blob", "CYW43438 (Pi 3B / Zero W)" },
};
static const cyw_fwset_t fw_43430_r2[] = {
    { "brcmfmac43436-sdio.bin", "brcmfmac43436-sdio.nolpo.txt", "brcmfmac43436-sdio.clm_blob", "CYW43436, no external LPO" },
    { "brcmfmac43436-sdio.bin", "brcmfmac43436-sdio.txt", "brcmfmac43436-sdio.clm_blob", "CYW43436, external LPO (Zero 2 W)" },
};
static const cyw_fwset_t fw_43439[] = {
    { "brcmfmac43439-sdio.bin", "brcmfmac43439-sdio.txt", "brcmfmac43439-sdio.clm_blob", "CYW43439 (CM0 variant)" },
    { "cyfmac43439-sdio.bin", "cyfmac43439-sdio.txt", "cyfmac43439-sdio.clm_blob", "CYW43439 (CM0 variant)" },
};

int cyw_fw_candidates(u32 chipid, u32 chiprev, cyw_fwset_t *out, int max)
{
    const cyw_fwset_t *src;
    int n;
    if (chipid == CYW_CHIP_43430 && chiprev == 1) {
        src = fw_43430_r1; n = (int)CZ_ARRAY_SIZE(fw_43430_r1);
    } else if (chipid == CYW_CHIP_43430 && chiprev >= 2) {
        src = fw_43430_r2; n = (int)CZ_ARRAY_SIZE(fw_43430_r2);
    } else if (chipid == CYW_CHIP_43439) {
        src = fw_43439; n = (int)CZ_ARRAY_SIZE(fw_43439);
    } else {
        return 0;                /* 43430 rev 0 (A0) or another chip: no firmware shipped */
    }
    if (n > max)
        n = max;
    for (int i = 0; i < n; i++)
        out[i] = src[i];
    return n;
}

/* ---- EROM ------------------------------------------------------------------ */
static void assign_core(cyw_cores_t *c, u16 id, u8 rev, u32 base, bool wrapper)
{
    switch (id) {
    case CYW_CORE_CHIPCOMMON:
        if (!wrapper && !c->chipcommon) c->chipcommon = base;
        break;
    case CYW_CORE_SDIO_DEV:
        if (wrapper) { if (!c->sdio_wrap) c->sdio_wrap = base; }
        else if (!c->sdio) c->sdio = base;
        c->sdio_rev = rev;
        break;
    case CYW_CORE_SOCRAM:
        if (wrapper) { if (!c->socram_wrap) c->socram_wrap = base; }
        else if (!c->socram) c->socram = base;
        c->socram_rev = rev;
        break;
    case CYW_CORE_D11:
        if (wrapper) { if (!c->d11_wrap) c->d11_wrap = base; }
        else if (!c->d11) c->d11 = base;
        break;
    case CYW_CORE_ARM_CM3:
    case CYW_CORE_ARM_7TDMI:
    case CYW_CORE_ARM_CR4:
        c->arm_core = id;
        if (wrapper) { if (!c->arm_wrap) c->arm_wrap = base; }
        else if (!c->arm) c->arm = base;
        break;
    default:
        break;
    }
}

int cyw_erom_parse(const u8 *erom, size_t len, cyw_cores_t *c)
{
    size_t n = len / 4, i = 0;
    int cores = 0;
    u16 id = 0;
    u8 rev = 0;
    bool slave_seen = true, wrap_seen = true;   /* nothing before the first CI */
    while (i < n) {
        u32 w = cyw_get32(erom + 4 * i++);
        if ((w & 0xF) == 0xF)
            return cores;                       /* END */
        switch (w & 0xF) {
        case 0x1: {                             /* component info A (+B) */
            if (i >= n)
                return -CZ_EPROTO;
            u32 cib = cyw_get32(erom + 4 * i);
            if ((cib & 0xF) != 0x1)
                break;
            i++;
            id = (u16)((w >> 8) & 0xFFF);
            rev = (u8)(cib >> 24);
            slave_seen = wrap_seen = false;
            cores++;
            break;
        }
        case 0x3:                               /* master port: ignore */
            break;
        case 0x5:                               /* address descriptor (32-bit) */
        case 0xD: {                             /* address descriptor, 64-bit: high word follows */
            u32 base = w & 0xFFFFF000u;
            u32 type = (w >> 6) & 3, size = (w >> 4) & 3;
            if (w & 0x8)
                i++;                            /* skip the high address word */
            if (size == 3 && i < n) {           /* size descriptor follows */
                u32 sd = cyw_get32(erom + 4 * i++);
                if (sd & 0x8)
                    i++;
            }
            /* Like Linux brcmf_chip_dmp_get_regaddr: only 4 KiB regions are
             * register blocks (a core may also map e.g. its RAM). */
            if (size != 0)
                break;
            if (type == 0 && !slave_seen) {
                slave_seen = true;
                assign_core(c, id, rev, base, false);
            } else if (type >= 2 && !wrap_seen) {
                wrap_seen = true;
                assign_core(c, id, rev, base, true);
            }
            break;
        }
        default:
            break;
        }
    }
    return cores;
}

void cyw_cores_default_43430(cyw_cores_t *c)
{
    memset(c, 0, sizeof(*c));
    c->chipcommon = 0x18000000;
    c->d11 = 0x18001000;
    c->sdio = 0x18002000;
    c->arm = 0x18003000;
    c->socram = 0x18004000;
    c->d11_wrap = c->d11 + 0x100000;
    c->sdio_wrap = c->sdio + 0x100000;
    c->arm_wrap = c->arm + 0x100000;
    c->socram_wrap = c->socram + 0x100000;
    c->arm_core = CYW_CORE_ARM_CM3;
}
