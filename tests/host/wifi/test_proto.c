/* Unit tests: SDPCM / BCDC / BDC framing, events, escan parsing, join state
 * machine, NVRAM condensing, EROM parsing (drivers/wifi/cyw43/cyw43_proto.c). */
#include "cyw43_proto.h"

int t_report(const char *name);

/* ---- builders ---------------------------------------------------------- */
static void put16be(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static void put32be(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }

/* Ethernet + bcmeth + event message (+ data). Returns frame length. */
static size_t make_event(u8 *f, u32 type, u32 status, u32 reason, u16 flags, const u8 *data, size_t dlen)
{
    memset(f, 0, 72);
    memset(f, 0xFF, 6);                                  /* dst */
    const u8 src[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    memcpy(f + 6, src, 6);
    put16be(f + 12, 0x886C);
    put16be(f + 14, 0x8001);                             /* subtype */
    put16be(f + 16, (u16)(48 + dlen + 10));              /* length */
    f[18] = 0;                                           /* version */
    f[19] = 0x00; f[20] = 0x10; f[21] = 0x18;            /* OUI */
    put16be(f + 22, 1);                                  /* usr subtype */
    u8 *m = f + 24;
    put16be(m + 0, 2);
    put16be(m + 2, flags);
    put32be(m + 4, type);
    put32be(m + 8, status);
    put32be(m + 12, reason);
    put32be(m + 16, 0);
    put32be(m + 20, (u32)dlen);
    memcpy(m + 24, src, 6);
    memcpy(m + 30, "wlan0", 5);
    if (dlen)
        memcpy(f + 72, data, dlen);
    return 72 + dlen;
}

static cyw_event_t ev_of(u32 type, u32 status, u32 reason, u16 flags)
{
    static u8 f[128];
    cyw_event_t ev;
    size_t n = make_event(f, type, status, reason, flags, NULL, 0);
    memset(&ev, 0, sizeof(ev));
    cyw_event_parse(f, n, &ev);
    return ev;
}

/* wl_bss_info record (v109 layout) with IEs. Returns length. */
static size_t make_bss(u8 *b, const char *ssid, u8 last_bssid, i16 rssi, u16 chanspec, u16 cap,
                       const u8 *ies, size_t ielen, u8 n_cap, u8 ctl_ch)
{
    size_t len = CZ_ALIGN_UP(128 + ielen, 4);
    memset(b, 0, len);
    cyw_put32(b + 0, 109);
    cyw_put32(b + 4, (u32)len);
    u8 bssid[6] = {0x02, 0x00, 0x00, 0x00, 0x00, last_bssid};
    memcpy(b + 8, bssid, 6);
    cyw_put16(b + 14, 100);
    cyw_put16(b + 16, cap);
    b[18] = (u8)strlen(ssid);
    memcpy(b + 19, ssid, strlen(ssid));
    cyw_put16(b + 72, chanspec);
    cyw_put16(b + 78, (u16)rssi);
    b[80] = (u8)-90;
    b[81] = n_cap;
    b[88] = ctl_ch;
    cyw_put16(b + 116, 128);
    cyw_put32(b + 120, (u32)ielen);
    if (ielen)
        memcpy(b + 128, ies, ielen);
    return len;
}

static const u8 ie_rsn_psk[] = { 0x30, 20, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4,
                                 1, 0, 0x00, 0x0F, 0xAC, 2, 0, 0 };
static const u8 ie_rsn_sae[] = { 0x30, 20, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4,
                                 1, 0, 0x00, 0x0F, 0xAC, 8, 0xC0, 0 };
static const u8 ie_rsn_mixed[] = { 0x30, 24, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4,
                                   2, 0, 0x00, 0x0F, 0xAC, 2, 0x00, 0x0F, 0xAC, 8, 0x80, 0 };
static const u8 ie_wpa[] = { 0x00, 0x04, 'O', 'l', 'd', '!',     /* an SSID-like IE first */
                             0xDD, 14, 0x00, 0x50, 0xF2, 0x01, 1, 0, 0x00, 0x50, 0xF2, 2, 1, 0,
                             0x00, 0x50 };

static void test_sdpcm(void)
{
    u8 f[64];
    cyw_sdpcm_t h;
    cyw_sdpcm_put(f, 40, 7, CYW_CHAN_DATA, 14);
    CHECK_EQ(cyw_get16(f), 40);
    CHECK_EQ(cyw_get16(f + 2), (u16)~40);
    CHECK_EQ(cyw_sdpcm_parse(f, &h), 0);
    CHECK_EQ(h.len, 40);
    CHECK_EQ(h.seq, 7);
    CHECK_EQ(h.chan, CYW_CHAN_DATA);
    CHECK_EQ(h.doffset, 14);
    /* dongle header fields */
    f[8] = 0x04;  f[9] = 0x2A;
    CHECK_EQ(cyw_sdpcm_parse(f, &h), 0);
    CHECK_EQ(h.fcmask, 4);
    CHECK_EQ(h.window, 0x2A);
    /* empty / corrupt */
    memset(f, 0, 12);
    CHECK_EQ(cyw_sdpcm_parse(f, &h), 1);
    cyw_sdpcm_put(f, 40, 0, 0, 12);
    f[2] ^= 1;
    CHECK_EQ(cyw_sdpcm_parse(f, &h), -CZ_EPROTO);
    cyw_sdpcm_put(f, 8, 0, 0, 12);
    CHECK_EQ(cyw_sdpcm_parse(f, &h), -CZ_EPROTO);    /* shorter than a header */
    cyw_sdpcm_put(f, 40, 0, 0, 4);
    CHECK_EQ(cyw_sdpcm_parse(f, &h), -CZ_EPROTO);    /* bad data offset */
    cyw_sdpcm_put(f, 4000, 0, 0, 12);
    CHECK_EQ(cyw_sdpcm_parse(f, &h), -CZ_EPROTO);    /* too long */
    /* credit window */
    CHECK(cyw_credit_ok(0, 1));
    CHECK(!cyw_credit_ok(5, 5));
    CHECK(cyw_credit_ok(250, 2));                    /* wraps */
    CHECK(!cyw_credit_ok(10, 5));                    /* behind */
    CHECK(cyw_credit_ok(10, 40));
}

static void test_ioctl(void)
{
    u8 f[256];
    u8 req[32];
    size_t n = cyw_iovar_put(req, sizeof(req), "cur_etheraddr", NULL, 0);
    CHECK_EQ(n, 14);
    size_t len = cyw_ioctl_frame(f, sizeof(f), 3, 0x1234, 262, false, req, n, 6);
    CHECK_EQ(len, 12 + 16 + 14);
    cyw_sdpcm_t h;
    CHECK_EQ(cyw_sdpcm_parse(f, &h), 0);
    CHECK_EQ(h.chan, CYW_CHAN_CTRL);
    CHECK_EQ(h.doffset, 12);
    CHECK_EQ(h.seq, 3);
    CHECK_EQ(cyw_get32(f + 12), 262);
    CHECK_EQ(cyw_get32(f + 16), 14);
    CHECK_EQ(cyw_get32(f + 20), 0x12340000u);        /* id << 16, GET */
    CHECK_STR((char *)f + 28, "cur_etheraddr");
    /* GET with a large response: payload sized for the response */
    len = cyw_ioctl_frame(f, sizeof(f), 0, 1, 262, false, req, n, 128);
    CHECK_EQ(len, 12 + 16 + 128);
    /* SET */
    u8 one[4] = {1, 0, 0, 0};
    len = cyw_ioctl_frame(f, sizeof(f), 0, 9, 2, true, one, 4, 0);
    CHECK_EQ(len, 32);
    CHECK_EQ(cyw_get32(f + 20), (9u << 16) | CYW_CDCF_SET);
    /* overflow */
    CHECK_EQ(cyw_ioctl_frame(f, 40, 0, 1, 262, false, req, n, 128), 0);
    /* GET with an answer larger than a control frame may be: the frame is cut
     * to CYW_IOCTL_MAX_TX, the CDC length still asks for the whole answer */
    {
        static u8 big[CYW_MAX_FRAME + 64];
        memset(big, 0xAA, sizeof(big));
        len = cyw_ioctl_frame(big, sizeof(big), 0, 2, 262, false, req, n, 1900);
        CHECK_EQ(len, CYW_IOCTL_MAX_TX);
        CHECK_EQ(cyw_get16(big), CYW_IOCTL_MAX_TX);
        CHECK_EQ(cyw_get32(big + 16), 1900);
        CHECK_STR((char *)big + 28, "cur_etheraddr");
        CHECK_EQ(big[CYW_IOCTL_MAX_TX - 1], 0);
        CHECK_EQ(big[CYW_IOCTL_MAX_TX], 0xAA);      /* nothing written past the frame */
        /* exactly the limit: unchanged */
        len = cyw_ioctl_frame(big, sizeof(big), 0, 3, 262, false, req, n, CYW_IOCTL_MAX_TX - 28);
        CHECK_EQ(len, CYW_IOCTL_MAX_TX);
        CHECK_EQ(cyw_get32(big + 16), CYW_IOCTL_MAX_TX - 28);
        /* SET frames are never cut */
        static u8 val[1600];
        len = cyw_ioctl_frame(big, sizeof(big), 0, 4, 263, true, val, sizeof(val), 0);
        CHECK_EQ(len, 28 + 1600);
    }
    /* pure TCP ACK classification (TX statistics) */
    {
        u8 e[14 + 20 + 32 + 100];
        memset(e, 0, sizeof(e));
        e[12] = 0x08; e[13] = 0x00;                 /* IPv4 */
        e[14] = 0x45; e[16] = 0; e[17] = 20 + 32;   /* total 52: TCP header with options, no data */
        e[23] = 6;                                  /* TCP */
        e[14 + 20 + 12] = 8 << 4;                   /* data offset 32 bytes */
        CHECK(cyw_is_pure_tcp_ack(e, 14 + 52));
        e[17] = 20 + 32 + 100;                      /* with 100 bytes of data */
        CHECK(!cyw_is_pure_tcp_ack(e, sizeof(e)));
        e[17] = 20 + 32;
        e[23] = 17;                                 /* UDP */
        CHECK(!cyw_is_pure_tcp_ack(e, 14 + 52));
        e[23] = 6; e[13] = 0xDD; e[12] = 0x86;      /* IPv6: not counted */
        CHECK(!cyw_is_pure_tcp_ack(e, 14 + 52));
        e[12] = 0x08; e[13] = 0x00;
        CHECK(!cyw_is_pure_tcp_ack(e, 14 + 40));    /* IP length past the frame */
        e[14 + 20 + 12] = 2 << 4;                   /* bogus data offset */
        CHECK(!cyw_is_pure_tcp_ack(e, 14 + 52));
    }
    /* iovar with value */
    n = cyw_iovar_put(req, sizeof(req), "mpc", one, 4);
    CHECK_EQ(n, 8);
    CHECK(!memcmp(req, "mpc\0\1\0\0\0", 8));
    CHECK_EQ(cyw_iovar_put(req, 6, "mpc", one, 4), 0);

    /* response parsing */
    u8 r[64];
    memset(r, 0, sizeof(r));
    cyw_put32(r + 0, 262);
    cyw_put32(r + 4, 6);
    cyw_put32(r + 8, (0x1234u << 16));
    cyw_put32(r + 12, 0);
    memcpy(r + 16, "\x02\x43\x5a\x00\x00\x01", 6);
    cyw_cdc_t c;
    CHECK_EQ(cyw_cdc_parse(r, 16 + 10, &c), 0);
    CHECK_EQ(c.id, 0x1234);
    CHECK_EQ(c.cmd, 262);
    CHECK_EQ(c.status, 0);
    CHECK_EQ(c.data_len, 6);                         /* clipped to len */
    CHECK_EQ(c.data[0], 0x02);
    cyw_put32(r + 8, (7u << 16) | CYW_CDCF_ERROR);
    cyw_put32(r + 12, (u32)-23);
    CHECK_EQ(cyw_cdc_parse(r, 32, &c), 0);
    CHECK(c.flags & CYW_CDCF_ERROR);
    CHECK_EQ(c.status, -23);
    CHECK_EQ(cyw_cdc_parse(r, 10, &c), -CZ_EPROTO);
}

static void test_data(void)
{
    u8 eth[60], f[256];
    for (int i = 0; i < 60; i++)
        eth[i] = (u8)i;
    size_t len = cyw_data_frame(f, sizeof(f), 0x55, eth, sizeof(eth));
    CHECK_EQ(len, 12 + 2 + 4 + 60);
    cyw_sdpcm_t h;
    CHECK_EQ(cyw_sdpcm_parse(f, &h), 0);
    CHECK_EQ(h.chan, CYW_CHAN_DATA);
    CHECK_EQ(h.doffset, 14);
    CHECK_EQ(f[14], 0x20);                           /* BDC version 2 */
    int off = cyw_bdc_payload(f, &h);
    CHECK_EQ(off, 18);
    CHECK(!memcmp(f + off, eth, 60));
    /* BDC data offset (in words) is honoured on receive */
    f[14 + 3] = 2;
    CHECK_EQ(cyw_bdc_payload(f, &h), 26);
    f[14 + 3] = 30;
    CHECK_EQ(cyw_bdc_payload(f, &h), -CZ_EPROTO);
    CHECK_EQ(cyw_data_frame(f, 40, 0, eth, sizeof(eth)), 0);
    CHECK_EQ(cyw_data_frame(f, sizeof(f), 0, eth, 10), 0);   /* runt */
}

static void test_events(void)
{
    u8 f[256], d[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    size_t n = make_event(f, CYW_E_LINK, 0, 0, 1, d, sizeof(d));
    CHECK(cyw_is_event(f, n));
    cyw_event_t ev;
    CHECK_EQ(cyw_event_parse(f, n, &ev), 0);
    CHECK_EQ(ev.type, CYW_E_LINK);
    CHECK_EQ(ev.flags, 1);
    CHECK_EQ(ev.datalen, 8);
    CHECK_EQ(ev.data_len, 8);
    CHECK_EQ(ev.data[7], 8);
    CHECK_EQ(ev.addr[5], 0x55);
    n = make_event(f, CYW_E_PSK_SUP, 6, 0, 0, NULL, 0);
    CHECK_EQ(cyw_event_parse(f, n, &ev), 0);
    CHECK_EQ(ev.status, 6);
    /* truncated data length is clipped */
    n = make_event(f, CYW_E_ESCAN_RESULT, 8, 0, 0, d, sizeof(d));
    CHECK_EQ(cyw_event_parse(f, n - 4, &ev), 0);
    CHECK_EQ(ev.data_len, 4);
    /* not an event */
    f[13] = 0x00;
    CHECK(!cyw_is_event(f, n));
    CHECK(cyw_event_parse(f, n, &ev) < 0);
    n = make_event(f, CYW_E_LINK, 0, 0, 1, NULL, 0);
    f[20] = 0x99;                                     /* wrong OUI */
    CHECK(cyw_event_parse(f, n, &ev) < 0);
    CHECK(cyw_event_parse(f, 50, &ev) < 0);
    CHECK_STR(cyw_event_name(CYW_E_ESCAN_RESULT), "ESCAN_RESULT");
    CHECK_STR(cyw_event_name(9999), "?");
    u8 mask[16];
    cyw_event_mask(mask);
    CHECK(mask[0] & 1);                               /* SET_SSID */
    CHECK(mask[CYW_E_LINK / 8] & (1 << (CYW_E_LINK % 8)));
    CHECK(mask[CYW_E_PSK_SUP / 8] & (1 << (CYW_E_PSK_SUP % 8)));
    CHECK(mask[CYW_E_ESCAN_RESULT / 8] & (1 << (CYW_E_ESCAN_RESULT % 8)));
    CHECK(!(mask[40 / 8] & (1 << (40 % 8))));         /* E_RADIO not wanted */
}

static void test_scan(void)
{
    u8 p[CYW_ESCAN_PARAMS_LEN];
    CHECK_EQ(cyw_escan_params(p, sizeof(p), 0x1234, false), CYW_ESCAN_PARAMS_LEN);
    CHECK_EQ(cyw_get32(p), 1);
    CHECK_EQ(cyw_get16(p + 4), 1);
    CHECK_EQ(cyw_get16(p + 6), 0x1234);
    CHECK_EQ(p[44], 0xFF);
    CHECK_EQ(p[49], 0xFF);
    CHECK_EQ(p[50], 2);
    CHECK_EQ(p[51], 0);
    CHECK_EQ(cyw_get32(p + 52), 0xFFFFFFFFu);
    CHECK_EQ(cyw_get32(p + 68), 0);
    CHECK_EQ(cyw_escan_params(p, 10, 1, true), 0);

    /* escan result with several BSS records */
    static u8 buf[4096];
    size_t off = 12;
    off += make_bss(buf + off, "HomeNet", 1, -50, 0x1006, 0x0411, ie_rsn_psk, sizeof(ie_rsn_psk), 0, 0);
    off += make_bss(buf + off, "HomeNet", 2, -40, 0x100B, 0x0411, ie_rsn_psk, sizeof(ie_rsn_psk), 1, 11);
    off += make_bss(buf + off, "Cafe", 3, -70, 0x1001, 0x0401, NULL, 0, 0, 0);
    off += make_bss(buf + off, "", 4, -30, 0x1001, 0x0411, NULL, 0, 0, 0);
    off += make_bss(buf + off, "Old", 5, -80, 0x1003, 0x0411, ie_wpa, sizeof(ie_wpa), 0, 0);
    off += make_bss(buf + off, "Sae", 6, -60, 0x1005, 0x0411, ie_rsn_sae, sizeof(ie_rsn_sae), 0, 0);
    off += make_bss(buf + off, "Mixed", 7, -61, 0x1005, 0x0411, ie_rsn_mixed, sizeof(ie_rsn_mixed), 0, 0);
    off += make_bss(buf + off, "Wep", 8, -90, 0x100D, 0x0411, NULL, 0, 0, 0);
    cyw_put32(buf, (u32)off);
    cyw_put32(buf + 4, 109);
    cyw_put16(buf + 8, 0x1234);
    cyw_put16(buf + 10, 8);
    cz_wifi_ap_t list[16];
    int n = 0;
    CHECK_EQ(cyw_escan_parse(buf, off, list, &n, 16), 8);
    CHECK_EQ(n, 6);                                   /* merged HomeNet, hidden skipped */
    CHECK_STR(list[0].ssid, "HomeNet");
    CHECK_EQ(list[0].rssi, -40);                      /* strongest BSS kept */
    CHECK_EQ(list[0].channel, 11);                    /* ctl_ch when n_cap */
    CHECK_EQ(list[0].bssid[5], 2);
    CHECK_EQ(list[0].security, CZ_WIFI_SEC_WPA2);
    CHECK_STR(list[1].ssid, "Cafe");
    CHECK_EQ(list[1].security, CZ_WIFI_SEC_OPEN);
    CHECK_EQ(list[1].channel, 1);
    CHECK_STR(list[2].ssid, "Old");
    CHECK_EQ(list[2].security, CZ_WIFI_SEC_WPA);
    CHECK_STR(list[3].ssid, "Sae");
    CHECK_EQ(list[3].security, CZ_WIFI_SEC_WPA3);
    CHECK_STR(list[4].ssid, "Mixed");
    CHECK_EQ(list[4].security, CZ_WIFI_SEC_WPA2);     /* WPA2/WPA3 transition */
    CHECK_STR(list[5].ssid, "Wep");
    CHECK_EQ(list[5].security, CZ_WIFI_SEC_WEP);
    CHECK_EQ(list[5].channel, 13);
    /* list capacity respected */
    n = 0;
    cyw_escan_parse(buf, off, list, &n, 2);
    CHECK_EQ(n, 2);
    /* malformed: record length beyond the buffer */
    cyw_put32(buf + 12 + 4, 100000);
    n = 0;
    CHECK(cyw_escan_parse(buf, off, list, &n, 16) < 0);
    CHECK_EQ(n, 0);
    CHECK(cyw_escan_parse(buf, 8, list, &n, 16) < 0);
    /* a weaker duplicate does not replace */
    cz_wifi_ap_t a = list[0], b;
    n = 0;
    memset(&a, 0, sizeof(a));
    strcpy(a.ssid, "X");
    a.rssi = -40;
    cyw_ap_merge(list, &n, 4, &a);
    b = a;
    b.rssi = -70;
    cyw_ap_merge(list, &n, 4, &b);
    CHECK_EQ(n, 1);
    CHECK_EQ(list[0].rssi, -40);
}

static void test_join(void)
{
    cyw_join_t j;
    cyw_event_t e;
    /* WPA2 success: AUTH, ASSOC, LINK up, SET_SSID, PSK_SUP keyed */
    cyw_join_start(&j, true);
    e = ev_of(CYW_E_LINK, 0, 0, 0);                   /* stale link-down before join: ignored */
    CHECK_EQ(cyw_join_event(&j, &e), 0);
    e = ev_of(CYW_E_AUTH, 0, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), 0);
    e = ev_of(CYW_E_ASSOC, 0, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), 0);
    e = ev_of(CYW_E_LINK, 0, 0, 1);
    CHECK_EQ(cyw_join_event(&j, &e), 0);              /* not keyed yet */
    e = ev_of(CYW_E_SET_SSID, 0, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), 0);
    e = ev_of(CYW_E_PSK_SUP, CYW_SUP_KEYED, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), 1);
    /* WPA2 wrong password: AP deauthenticates during the handshake */
    cyw_join_start(&j, true);
    e = ev_of(CYW_E_AUTH, 0, 0, 0);
    cyw_join_event(&j, &e);
    e = ev_of(CYW_E_LINK, 0, 0, 1);
    cyw_join_event(&j, &e);
    e = ev_of(CYW_E_DEAUTH_IND, 0, 2, 0);
    CHECK_EQ(cyw_join_event(&j, &e), -CZ_EAUTH);
    /* supplicant failure */
    cyw_join_start(&j, true);
    e = ev_of(CYW_E_PSK_SUP, 4, 15, 0);
    CHECK_EQ(cyw_join_event(&j, &e), -CZ_EAUTH);
    /* open network: link up is enough, order independent */
    cyw_join_start(&j, false);
    e = ev_of(CYW_E_SET_SSID, 0, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), 0);
    e = ev_of(CYW_E_LINK, 0, 0, 1);
    CHECK_EQ(cyw_join_event(&j, &e), 1);
    /* SSID not found */
    cyw_join_start(&j, true);
    e = ev_of(CYW_E_SET_SSID, CYW_E_STATUS_NO_NETWORKS, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), -CZ_ENOENT);
    /* 802.11 auth rejected */
    cyw_join_start(&j, false);
    e = ev_of(CYW_E_AUTH, CYW_E_STATUS_FAIL, 0, 0);
    cyw_join_event(&j, &e);
    e = ev_of(CYW_E_SET_SSID, CYW_E_STATUS_FAIL, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), -CZ_EAUTH);
    /* no answer to the 802.11 authentication: not a password problem ... */
    cyw_join_start(&j, true);
    e = ev_of(CYW_E_AUTH, CYW_E_STATUS_TIMEOUT, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), 0);
    e = ev_of(CYW_E_SET_SSID, CYW_E_STATUS_FAIL, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), -CZ_EHOSTUNREACH);
    /* ... unless it is SAE (WPA3), whose authentication checks the password */
    cyw_join_start(&j, true);
    j.sae = true;
    e = ev_of(CYW_E_AUTH, CYW_E_STATUS_TIMEOUT, 0, 0);
    cyw_join_event(&j, &e);
    e = ev_of(CYW_E_SET_SSID, CYW_E_STATUS_FAIL, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), -CZ_EAUTH);
    /* a timeout, then an answer: joins as usual */
    cyw_join_start(&j, false);
    e = ev_of(CYW_E_AUTH, CYW_E_STATUS_TIMEOUT, 0, 0);
    cyw_join_event(&j, &e);
    e = ev_of(CYW_E_AUTH, 0, 0, 0);
    cyw_join_event(&j, &e);
    e = ev_of(CYW_E_LINK, 0, 0, 1);
    CHECK_EQ(cyw_join_event(&j, &e), 1);
    /* auth failure followed by success is forgiven */
    cyw_join_start(&j, false);
    e = ev_of(CYW_E_AUTH, CYW_E_STATUS_FAIL, 0, 0);
    cyw_join_event(&j, &e);
    e = ev_of(CYW_E_AUTH, 0, 0, 0);
    cyw_join_event(&j, &e);
    e = ev_of(CYW_E_SET_SSID, CYW_E_STATUS_TIMEOUT, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), -CZ_EIO);
    /* result is sticky */
    e = ev_of(CYW_E_LINK, 0, 0, 1);
    CHECK_EQ(cyw_join_event(&j, &e), -CZ_EIO);
    /* link drop after association on open network */
    cyw_join_start(&j, false);
    e = ev_of(CYW_E_SET_SSID, 0, 0, 0);
    cyw_join_event(&j, &e);
    e = ev_of(CYW_E_LINK, 0, 0, 0);
    CHECK_EQ(cyw_join_event(&j, &e), -CZ_ECONNRESET);
}

static void test_params(void)
{
    u8 b[128];
    CHECK_EQ(cyw_ssid_param(b, "CardputerNet"), 36);
    CHECK_EQ(cyw_get32(b), 12);
    CHECK(!memcmp(b + 4, "CardputerNet", 12));
    CHECK_EQ(b[16], 0);
    CHECK_EQ(cyw_ssid_param(b, "0123456789012345678901234567890123456789"), 36);
    CHECK_EQ(cyw_get32(b), 32);

    CHECK_EQ(cyw_pmk_param(b, "cardputer"), CYW_PMK_PARAM_LEN);
    CHECK_EQ(cyw_get16(b), 9);
    CHECK_EQ(cyw_get16(b + 2), 1);                    /* passphrase */
    CHECK(!memcmp(b + 4, "cardputer", 9));
    CHECK_EQ(b[13], 0);
    CHECK_EQ(cyw_pmk_param(b, "short"), 0);
    char hex[65];
    for (int i = 0; i < 64; i++)
        hex[i] = "0123456789abcdef"[i % 16];
    hex[64] = 0;
    CHECK_EQ(cyw_pmk_param(b, hex), CYW_PMK_PARAM_LEN);
    CHECK_EQ(cyw_get16(b), 64);
    CHECK_EQ(cyw_get16(b + 2), 0);                    /* raw PMK as hex */
    hex[10] = 'z';
    CHECK_EQ(cyw_pmk_param(b, hex), 0);

    CHECK_EQ(cyw_country_param(b, "de"), 12);
    CHECK(!memcmp(b, "DE\0\0", 4));
    CHECK_EQ(cyw_get32(b + 4), 0xFFFFFFFFu);
    CHECK(!memcmp(b + 8, "DE\0\0", 4));
    CHECK_EQ(cyw_country_param(b, "D"), 0);
    CHECK_EQ(cyw_country_param(b, "1A"), 0);

    cyw_secparams_t sp;
    CHECK_EQ(cyw_sec_params(CZ_WIFI_SEC_WPA2, &sp), 0);
    CHECK_EQ(sp.wsec, 6);
    CHECK_EQ(sp.wpa_auth, 0x80);
    CHECK(sp.sup && sp.psk && !sp.sae);
    CHECK_EQ(sp.auth, 0);
    CHECK_EQ(sp.mfp, 0);
    CHECK_EQ(cyw_sec_params(CZ_WIFI_SEC_WPA, &sp), 0);
    CHECK_EQ(sp.wpa_auth, 0x04);
    CHECK(sp.psk);
    CHECK_EQ(cyw_sec_params(CZ_WIFI_SEC_OPEN, &sp), 0);
    CHECK_EQ(sp.wsec, 0);
    CHECK(!sp.sup && !sp.psk && !sp.sae);
    CHECK_EQ(cyw_sec_params(CZ_WIFI_SEC_WEP, &sp), -CZ_ENOSYS);
    /* WPA3-Personal: AES, SAE AKM, SAE auth, PMF required, in-chip SAE */
    CHECK_EQ(cyw_sec_params(CZ_WIFI_SEC_WPA3, &sp), 0);
    CHECK_EQ(sp.wsec, 4);
    CHECK_EQ(sp.wpa_auth, 0x40000);
    CHECK_EQ(sp.auth, 3);
    CHECK_EQ(sp.mfp, 2);
    CHECK(sp.sup && sp.sae && !sp.psk);

    u8 sae[CYW_SAE_PARAM_LEN + 8];
    memset(sae, 0xEE, sizeof(sae));
    CHECK_EQ(cyw_sae_password_param(sae, "pw"), CYW_SAE_PARAM_LEN);
    CHECK_EQ(cyw_get16(sae), 2);
    CHECK(!memcmp(sae + 2, "pw\0\0", 4));            /* short passwords are fine for SAE */
    CHECK_EQ(sae[CYW_SAE_PARAM_LEN - 1], 0);
    CHECK_EQ(sae[CYW_SAE_PARAM_LEN], 0xEE);            /* no overrun */
    char longpw[130];
    memset(longpw, 'a', 128); longpw[128] = 0;
    CHECK_EQ(cyw_sae_password_param(sae, longpw), CYW_SAE_PARAM_LEN);
    CHECK_EQ(cyw_get16(sae), 128);
    longpw[128] = 'a'; longpw[129] = 0;
    CHECK_EQ(cyw_sae_password_param(sae, longpw), 0);  /* 129: too long */
    CHECK_EQ(cyw_sae_password_param(sae, ""), 0);
}

static void test_nvram(void)
{
    char buf[256];
    const char *src = "# Cypress 43436 NVRAM\nboardflags=0x00404201\r\n\n  xtalfreq=37400  \n"
                      "nocolon\n   # indented comment\naa2g=1";
    size_t len = strlen(src);
    memcpy(buf, src, len);
    size_t n = cyw_nvram_condense(buf, len);
    const char expect[] = "boardflags=0x00404201\0xtalfreq=37400\0aa2g=1\0";
    CHECK_EQ(n, 48);
    CHECK_EQ(n % 4, 0);
    CHECK(!memcmp(buf, expect, sizeof(expect)));      /* includes the list terminator */
    CHECK_EQ(buf[45], 0);
    CHECK_EQ(cyw_nvram_token(48), 0xFFF3000Cu);
    /* empty file -> just the terminator, padded */
    n = cyw_nvram_condense(buf, 0);
    CHECK_EQ(n, 4);
    /* worst case growth stays within len + 5 */
    memcpy(buf, "a=1", 3);
    n = cyw_nvram_condense(buf, 3);
    CHECK_EQ(n, 8);
    CHECK(!memcmp(buf, "a=1\0\0\0\0\0", 8));

    /* firmware sets (names as tools/fetch_firmware.py puts them on the card) */
    cyw_fwset_t fw[6];
    /* 43430 rev 1 = CYW43436s on the CM0: nolpo NVRAM first (RPi OS mapping) */
    CHECK_EQ(cyw_fw_candidates(43430, 1, fw, 6), 3);
    CHECK_STR(fw[0].fw, "brcmfmac43436s-sdio.bin");
    CHECK_STR(fw[0].nvram, "brcmfmac43436s-sdio.nolpo.txt");
    CHECK(fw[0].clm == NULL);
    CHECK_STR(fw[1].nvram, "brcmfmac43436s-sdio.txt");
    CHECK_STR(fw[2].fw, "brcmfmac43430-sdio.bin");          /* CYW43438 last resort */
    CHECK_STR(fw[2].clm, "brcmfmac43430-sdio.clm_blob");
    /* 43430 rev 2+ = CYW43436 */
    CHECK_EQ(cyw_fw_candidates(43430, 2, fw, 6), 2);
    CHECK_STR(fw[0].fw, "brcmfmac43436-sdio.bin");
    CHECK_STR(fw[0].nvram, "brcmfmac43436-sdio.nolpo.txt");
    CHECK_STR(fw[0].clm, "brcmfmac43436-sdio.clm_blob");
    CHECK_STR(fw[1].nvram, "brcmfmac43436-sdio.txt");
    CHECK_EQ(cyw_fw_candidates(43430, 3, fw, 6), 2);
    /* CYW43439 (CM0 variant): never a 4343x firmware */
    CHECK_EQ(cyw_fw_candidates(43439, 0, fw, 6), 2);
    CHECK_STR(fw[0].fw, "brcmfmac43439-sdio.bin");
    CHECK_STR(fw[0].nvram, "brcmfmac43439-sdio.txt");
    CHECK_STR(fw[1].fw, "cyfmac43439-sdio.bin");
    /* unknown chip / 43430A0: nothing (no wrong-firmware fallback) */
    CHECK_EQ(cyw_fw_candidates(43430, 0, fw, 6), 0);
    CHECK_EQ(cyw_fw_candidates(4345, 6, fw, 6), 0);
    CHECK_EQ(cyw_fw_candidates(43430, 1, fw, 1), 1);
    CHECK_STR(fw[0].nvram, "brcmfmac43436s-sdio.nolpo.txt");
}

static void put_w(u8 *b, int *i, u32 w) { cyw_put32(b + 4 * (*i)++, w); }

static void test_erom(void)
{
    u8 b[256];
    int i = 0;
    /* chipcommon */
    put_w(b, &i, (0x4BFu << 20) | (0x800u << 8) | 0x1);
    put_w(b, &i, (0x39u << 24) | 0x1);
    put_w(b, &i, 0x18000000 | 0x5);
    put_w(b, &i, 0x18100000 | (2 << 6) | 0x5);
    /* D11 with a 64-bit address descriptor (high word follows) */
    put_w(b, &i, (0x4BFu << 20) | (0x812u << 8) | 0x1);
    put_w(b, &i, (0x2Bu << 24) | 0x1);
    put_w(b, &i, 0x18001000 | 0x5);
    put_w(b, &i, 0x18005000 | 0x8 | 0x5);
    put_w(b, &i, 0x00000000);                         /* high address word */
    put_w(b, &i, 0x18101000 | (2 << 6) | 0x5);
    /* ARM CM3 with master port + master wrapper */
    put_w(b, &i, (0x4BFu << 20) | (0x82Au << 8) | 0x1);
    put_w(b, &i, (0x07u << 24) | 0x1);
    put_w(b, &i, 0x00000103);                         /* master port descriptor */
    put_w(b, &i, 0x18003000 | 0x5);
    put_w(b, &i, 0x18103000 | (3 << 6) | 0x5);
    /* SOCRAM: second slave region with a size descriptor */
    put_w(b, &i, (0x4BFu << 20) | (0x80Eu << 8) | 0x1);
    put_w(b, &i, (0x10u << 24) | 0x1);
    put_w(b, &i, 0x18004000 | 0x5);
    put_w(b, &i, 0x00000000 | (3 << 4) | 0x5);
    put_w(b, &i, 0x00080000);                         /* size descriptor */
    put_w(b, &i, 0x18104000 | (2 << 6) | 0x5);
    /* SDIO device core */
    put_w(b, &i, (0x4BFu << 20) | (0x829u << 8) | 0x1);
    put_w(b, &i, (0x15u << 24) | 0x1);
    put_w(b, &i, 0x18002000 | 0x5);
    put_w(b, &i, 0x18102000 | (2 << 6) | 0x5);
    put_w(b, &i, 0x0000000F);                         /* END */
    put_w(b, &i, (0x4BFu << 20) | (0x800u << 8) | 0x1);   /* garbage after END */
    cyw_cores_t c;
    memset(&c, 0, sizeof(c));
    CHECK_EQ(cyw_erom_parse(b, (size_t)i * 4, &c), 5);
    CHECK_EQ(c.chipcommon, 0x18000000u);
    CHECK_EQ(c.d11, 0x18001000u);
    CHECK_EQ(c.d11_wrap, 0x18101000u);
    CHECK_EQ(c.arm_core, CYW_CORE_ARM_CM3);
    CHECK_EQ(c.arm, 0x18003000u);
    CHECK_EQ(c.arm_wrap, 0x18103000u);
    CHECK_EQ(c.socram, 0x18004000u);
    CHECK_EQ(c.socram_wrap, 0x18104000u);
    CHECK_EQ(c.socram_rev, 0x10);
    CHECK_EQ(c.sdio, 0x18002000u);
    CHECK_EQ(c.sdio_wrap, 0x18102000u);
    CHECK_EQ(c.sdio_rev, 0x15);
    cyw_cores_t d;
    cyw_cores_default_43430(&d);
    CHECK_EQ(d.arm_wrap, c.arm_wrap);
    CHECK_EQ(d.socram_wrap, c.socram_wrap);
    CHECK_EQ(d.d11_wrap, c.d11_wrap);
    /* truncated CI */
    memset(&c, 0, sizeof(c));
    CHECK(cyw_erom_parse(b, 4, &c) < 0);

    /* SOCRAM whose first slave region is the RAM itself (size descriptor,
     * not a 4 KiB register block) and a 64-bit register descriptor */
    i = 0;
    put_w(b, &i, (0x4BFu << 20) | (0x80Eu << 8) | 0x1);
    put_w(b, &i, (0x17u << 24) | 0x1);
    put_w(b, &i, 0x00000000 | (3 << 4) | 0x5);      /* RAM @0 with size descriptor */
    put_w(b, &i, 0x00080000);
    put_w(b, &i, 0x18004000 | 0x8 | 0x5);           /* 64-bit 4K register block */
    put_w(b, &i, 0x00000000);                       /* high word */
    put_w(b, &i, 0x18104000 | (2 << 6) | 0x5);
    put_w(b, &i, 0x0000000F);
    memset(&c, 0, sizeof(c));
    CHECK_EQ(cyw_erom_parse(b, (size_t)i * 4, &c), 1);
    CHECK_EQ(c.socram, 0x18004000u);
    CHECK_EQ(c.socram_wrap, 0x18104000u);
    CHECK_EQ(c.socram_rev, 0x17);
}

int main(int argc, char **argv)
{
    test_sdpcm();
    test_ioctl();
    test_data();
    test_events();
    test_scan();
    test_join();
    test_params();
    test_nvram();
    test_erom();
    return t_report("wifi proto");
}
