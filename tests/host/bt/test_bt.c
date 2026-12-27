/* Host unit tests: the CardputerOS HCI core against the controller simulator. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/types.h>
#include <cz/wireless.h>
#include <cz/bt_hci.h>
#include <cz/services.h>
#include "../../../drivers/bt/bt_internal.h"
#include "../../../emu/sim/bt/bt_sim.h"
#include "host_os.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); checks++; \
    if (_a != _b) { fails++; fprintf(stderr, "FAIL %s:%d: %s == %s (%lld != %lld)\n", __FILE__, __LINE__, #a, #b, _a, _b); } } while (0)

static const u8 HP[6]  = { 0x0C, 0xA6, 0x94, 0x11, 0x22, 0x33 };
static const u8 KBD[6] = { 0x04, 0x52, 0xC7, 0xAA, 0xBB, 0xCC };
static const u8 PH[6]  = { 0x3C, 0x28, 0x6D, 0x44, 0x55, 0x66 };

static int pair_kinds[4], pair_answer = 1;
static u32 last_passkey;
static int on_pair(int kind, const u8 addr[6], u32 pk)
{
    (void)addr;
    if (kind >= 0 && kind < 4)
        pair_kinds[kind]++;
    last_passkey = pk;
    return pair_answer;
}

static int ev_count[8];
static void on_event(int ev, const u8 addr[6], void *arg)
{
    (void)addr; (void)arg;
    if (ev >= 0 && ev < 8)
        ev_count[ev]++;
}

static bt_sim_stats_t sim(void)
{
    bt_sim_stats_t s;
    bt_sim_get_stats(&s);
    return s;
}

static cz_bt_devinfo_t info_of(const u8 a[6])
{
    cz_bt_devinfo_t i;
    memset(&i, 0, sizeof(i));
    cz_bt_device_info(a, &i);
    return i;
}

/* ---------------------------------------------------------------------------- */
static void test_h4(void)
{
    bt_h4_rx_t r;
    memset(&r, 0, sizeof(r));
    bt_h4_reset(&r);
    /* garbage, then an event split into single bytes, then ACL in one go */
    const u8 ev[] = { 0x00, 0xFF, 0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00 };
    int got = 0;
    for (size_t i = 0; i < sizeof(ev); i++) {
        size_t used;
        int n = bt_h4_put(&r, ev + i, 1, &used);
        CHECK_EQ(used, 1);
        if (n) {
            got = n;
            CHECK_EQ(n, 7);
            CHECK(!memcmp(r.buf, ev + 2, 7));
        }
    }
    CHECK_EQ(got, 7);
    CHECK_EQ(r.errors, 2);
    const u8 acl[] = { 0x02, 0x01, 0x20, 0x03, 0x00, 0xAA, 0xBB, 0xCC };
    size_t off = 0;
    int n = 0;
    while (off < sizeof(acl) && !n) {
        size_t want = bt_h4_want(&r), used;
        n = bt_h4_put(&r, acl + off, want, &used);
        off += used;
    }
    CHECK_EQ(n, 8);
    CHECK(!memcmp(r.buf, acl, 8));
    /* empty-payload event */
    const u8 e0[] = { 0x04, 0x10, 0x00 };
    size_t used;
    CHECK_EQ(bt_h4_put(&r, e0, 3, &used), 3);
    /* oversized ACL is dropped, stream stays in sync */
    u8 big[5 + 1500 + 3];
    memset(big, 0, sizeof(big));
    big[0] = 0x02; big[3] = 1500 & 0xFF; big[4] = 1500 >> 8;
    big[5 + 1500] = 0x04; big[5 + 1500 + 1] = 0x10; big[5 + 1500 + 2] = 0;
    off = 0;
    n = 0;
    while (off < sizeof(big)) {
        n = bt_h4_put(&r, big + off, sizeof(big) - off, &used);
        off += used;
        if (n)
            break;
    }
    CHECK_EQ(n, 3);
    CHECK_EQ(r.buf[1], 0x10);
}

static void test_addr(void)
{
    u8 a[6];
    char s[18];
    CHECK_EQ(cz_bt_addr_parse("0C:A6:94:11:22:33", a), 0);
    CHECK(!memcmp(a, HP, 6));
    CHECK_EQ(cz_bt_addr_parse("0ca694112233", a), 0);
    CHECK(!memcmp(a, HP, 6));
    CHECK(cz_bt_addr_parse("0C:A6:94:11:22", a) < 0);
    CHECK(cz_bt_addr_parse("zz:A6:94:11:22:33", a) < 0);
    cz_bt_addr_str(HP, s);
    CHECK(!strcmp(s, "0C:A6:94:11:22:33"));
}

static void test_power(void)
{
    CHECK_EQ(cz_bt_state(), CZ_BT_OFF);
    u8 a[6];
    CHECK(cz_bt_local_addr(a) < 0);
    CHECK(cz_bt_scan(NULL, 0, 1000) == -CZ_EAGAIN);
    CHECK_EQ(cz_bt_power(true), 0);
    CHECK_EQ(cz_bt_state(), CZ_BT_ON);
    CHECK_EQ(cz_bt_local_addr(a), 0);
    static const u8 sim_addr[6] = { 0xB8, 0x27, 0xEB, 0xC2, 0x0B, 0x07 };
    CHECK(!memcmp(a, sim_addr, 6));
    cz_bt_info_t in;
    cz_bt_info(&in);
    CHECK(in.ssp);
    CHECK(in.le);
    CHECK_EQ(in.manufacturer, 15);
    CHECK_EQ(in.lmp_subversion, 0x410C);
    CHECK_EQ(in.acl_mtu, 1021);
    CHECK_EQ(in.acl_pkts, 8);
    CHECK_EQ(in.le_mtu, 251);
    CHECK(!strcmp(cz_setting_get("bt.enabled", ""), "1"));
    CHECK_EQ(sim().unknown_cmds, 0);
    /* local name + class reached the controller */
    u8 r[256];
    int n = cz_bt_hci_command(HCI_READ_LOCAL_NAME, NULL, 0, r, sizeof(r), 1000);
    CHECK_EQ(n, 249);
    CHECK(!strcmp((char *)r + 1, "Cardputer"));
    n = cz_bt_hci_command(HCI_OP(3, 0x0023), NULL, 0, r, sizeof(r), 1000);
    CHECK_EQ(n, 4);
    CHECK_EQ(r[1] | r[2] << 8 | r[3] << 16, 0x200110);
    n = cz_bt_hci_command(HCI_OP(3, 0x0019), NULL, 0, r, sizeof(r), 1000);
    CHECK_EQ(r[1], 0x02);                         /* page scan only */
}

static void test_scan(void)
{
    cz_bt_device_t d[16];
    int n = cz_bt_scan(d, 16, 5000);
    CHECK_EQ(n, 4);
    bool hp = false, kb = false, ph = false;
    for (int i = 0; i < n; i++) {
        if (!strcmp(d[i].name, "CZ Headphones")) {
            hp = true;
            CHECK(!memcmp(d[i].addr, HP, 6));
            CHECK_EQ(d[i].cod, 0x240404);
            CHECK(!d[i].le);
            CHECK(d[i].rssi < -40 && d[i].rssi > -60);
        } else if (!strcmp(d[i].name, "BT Keyboard")) {
            kb = true;                              /* name from remote name request */
            CHECK_EQ(d[i].cod, 0x002540);
        } else if (!strcmp(d[i].name, "Pixel Phone")) {
            ph = true;
            CHECK(d[i].le);
            cz_bt_devinfo_t di = info_of(PH);
            CHECK(di.bredr);
            CHECK_EQ(di.appearance, 0x0040);
            CHECK_EQ(di.ad_flags, 0x1A);
        }
        if (i > 0)
            CHECK(d[i - 1].rssi >= d[i].rssi);
    }
    CHECK(hp && kb && ph);
    CHECK_EQ(cz_bt_state(), CZ_BT_ON);
    CHECK(ev_count[CZ_BT_EV_DEVICE_FOUND] >= 3);
    u8 a[6];
    CHECK_EQ(cz_bt_find("cz head", a), 0);
    CHECK(!memcmp(a, HP, 6));
    CHECK_EQ(cz_bt_find("pixel", a), 0);
    CHECK(!memcmp(a, PH, 6));
    CHECK(cz_bt_find("nothing", a) < 0);
    /* a short scan again still finds everyone, inquiry was cancelled cleanly */
    n = cz_bt_scan(d, 16, 2000);
    CHECK_EQ(n, 4);
    CHECK_EQ(sim().unknown_cmds, 0);
}

static void test_pair_headphones(void)
{
    memset(pair_kinds, 0, sizeof(pair_kinds));
    cz_bt_set_pairing_handler(on_pair);
    pair_answer = 1;
    CHECK_EQ(cz_bt_pair(HP, 10000), 0);
    cz_bt_devinfo_t di = info_of(HP);
    CHECK(di.d.paired);
    CHECK(di.d.connected);
    CHECK(di.encrypted);
    CHECK_EQ(di.key_type, 4);                    /* unauthenticated (just works) */
    CHECK_EQ(pair_kinds[CZ_BT_PAIR_CONFIRM], 1);
    CHECK(strlen(cz_setting_get("bt.key.0CA694112233", "")) == 34);
    CHECK(strstr(cz_setting_get("bt.paired", ""), "0CA694112233") != NULL);
    CHECK(sim().paired_mask & 1);
    CHECK(sim().connected_mask & 1);
    CHECK(ev_count[CZ_BT_EV_PAIRED] >= 1);

    CHECK_EQ(cz_bt_disconnect(HP), 0);
    CHECK(!info_of(HP).d.connected);
    CHECK_EQ(sim().connected_mask & 1, 0);
    CHECK(cz_bt_disconnect(HP) == -CZ_ENOTCONN);

    /* reconnect: authenticates with the stored key, no new pairing */
    memset(pair_kinds, 0, sizeof(pair_kinds));
    CHECK_EQ(cz_bt_connect(HP, 10000), 0);
    di = info_of(HP);
    CHECK(di.d.connected);
    CHECK(di.encrypted);
    CHECK_EQ(pair_kinds[CZ_BT_PAIR_CONFIRM], 0);
    CHECK_EQ(cz_bt_disconnect(HP), 0);
}

static void test_pair_keyboard(void)
{
    memset(pair_kinds, 0, sizeof(pair_kinds));
    CHECK_EQ(cz_bt_pair(KBD, 10000), 0);
    CHECK_EQ(pair_kinds[CZ_BT_PAIR_DISPLAY], 1);  /* passkey shown, "typed" on the keyboard */
    CHECK(last_passkey < 1000000);
    CHECK_EQ(info_of(KBD).key_type, 5);           /* authenticated */
    CHECK(info_of(KBD).d.paired);
    /* without a handler the passkey goes to the UI notification */
    cz_bt_set_pairing_handler(NULL);
    host_last_notify[0] = 0;
    CHECK_EQ(cz_bt_disconnect(KBD), 0);
    CHECK_EQ(cz_bt_pair(KBD, 10000), 0);
    CHECK(strstr(host_last_notify, "BT Keyboard") != NULL);
    CHECK_EQ(cz_bt_disconnect(KBD), 0);
    cz_bt_set_pairing_handler(on_pair);
}

static void test_pair_phone_reject_then_accept(void)
{
    pair_answer = 0;
    int r = cz_bt_pair(PH, 10000);
    CHECK(r == -CZ_EAUTH);
    CHECK(!info_of(PH).d.paired);
    CHECK(ev_count[CZ_BT_EV_PAIR_FAILED] >= 1);
    pair_answer = 1;
    CHECK_EQ(cz_bt_pair(PH, 10000), 0);
    CHECK_EQ(info_of(PH).key_type, 5);            /* numeric comparison, both DisplayYesNo */
    CHECK_EQ(cz_bt_disconnect(PH), 0);
    /* deferred confirmation through cz_bt_pairing_reply */
    CHECK_EQ(cz_bt_unpair(PH), 0);
    CHECK(!info_of(PH).d.paired);
    CHECK(strlen(cz_setting_get("bt.key.3C286D445566", "")) == 0);
}

static void test_incoming(void)
{
    /* paired phone connects to us: accepted, authenticated with the key, encrypted */
    CHECK_EQ(cz_bt_pair(PH, 10000), 0);
    CHECK_EQ(cz_bt_disconnect(PH), 0);
    CHECK_EQ(bt_sim_remote_connect("Pixel"), 0);
    host_advance(1000);
    cz_bt_devinfo_t di = info_of(PH);
    CHECK(di.d.connected);
    CHECK(di.encrypted);
    CHECK_EQ(cz_bt_disconnect(PH), 0);

    /* unknown device while not discoverable: rejected */
    CHECK_EQ(cz_bt_unpair(KBD), 0);
    CHECK_EQ(bt_sim_remote_connect("BT Key"), 0);
    host_advance(1000);
    CHECK(!info_of(KBD).d.connected);
    CHECK_EQ(sim().connected_mask & 2, 0);

    /* discoverable: accepted and paired (remote initiated SSP) */
    CHECK_EQ(cz_bt_set_discoverable(true), 0);
    CHECK(cz_bt_is_discoverable());
    u8 r[8];
    cz_bt_hci_command(HCI_OP(3, 0x0019), NULL, 0, r, sizeof(r), 1000);
    CHECK_EQ(r[1], 0x03);
    CHECK_EQ(bt_sim_remote_connect("BT Key"), 0);
    host_advance(2000);
    di = info_of(KBD);
    CHECK(di.d.connected);
    CHECK(di.d.paired);
    CHECK(di.encrypted);
    CHECK_EQ(cz_bt_disconnect(KBD), 0);

    /* discoverable times out (bt.discoverable_s) */
    cz_setting_set("bt.discoverable_s", "2");
    CHECK_EQ(cz_bt_set_discoverable(true), 0);
    host_advance(3000);
    CHECK(!cz_bt_is_discoverable());
    cz_bt_hci_command(HCI_OP(3, 0x0019), NULL, 0, r, sizeof(r), 1000);
    CHECK_EQ(r[1], 0x02);
}

static void test_remote_lost_key(void)
{
    /* the headphones are reset and forget us: our key no longer works */
    bt_sim_factory_reset();
    /* (the simulated controller restarted too: power-cycle our side) */
    CHECK_EQ(cz_bt_power(false), 0);
    CHECK_EQ(cz_bt_power(true), 0);
    CHECK(info_of(HP).d.paired);                  /* keys reloaded from settings */
    int r = cz_bt_connect(HP, 10000);
    CHECK(r == -CZ_EAUTH);
    CHECK(!info_of(HP).d.paired);                 /* stale key dropped */
    CHECK(strlen(cz_setting_get("bt.key.0CA694112233", "")) == 0);
    if (info_of(HP).d.connected)
        cz_bt_disconnect(HP);
    host_advance(200);
    /* pair again works */
    CHECK_EQ(cz_bt_pair(HP, 10000), 0);
    CHECK_EQ(cz_bt_disconnect(HP), 0);
}

static void test_errors(void)
{
    static const u8 nobody[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
    int r = cz_bt_connect(nobody, 5000);
    CHECK(r == -CZ_EHOSTUNREACH);
    CHECK_EQ(cz_bt_last_hci_status(), HCI_ST_PAGE_TIMEOUT);
    /* timeout shorter than the page: cancelled cleanly */
    r = cz_bt_connect(nobody, 300);
    CHECK(r == -CZ_ETIMEDOUT);
    CHECK_EQ(cz_bt_state(), CZ_BT_ON);
    /* unknown raw command is answered (status 0x01) */
    u8 rsp[4];
    int n = cz_bt_hci_command(HCI_OP(4, 0x0099), NULL, 0, rsp, sizeof(rsp), 1000);
    CHECK_EQ(n, 1);
    CHECK_EQ(rsp[0], 0x01);
}

static void test_name_and_power(void)
{
    CHECK_EQ(cz_bt_set_name("Zero Two"), 0);
    char nm[64];
    cz_bt_get_name(nm, sizeof(nm));
    CHECK(!strcmp(nm, "Zero Two"));
    u8 r[256];
    cz_bt_hci_command(HCI_READ_LOCAL_NAME, NULL, 0, r, sizeof(r), 1000);
    CHECK(!strcmp((char *)r + 1, "Zero Two"));
    CHECK(!strcmp(cz_setting_get("bt.name", ""), "Zero Two"));

    CHECK_EQ(cz_bt_connect(HP, 10000), 0);
    int closes = host_closes;
    CHECK_EQ(cz_bt_power(false), 0);              /* disconnects, closes the transport */
    CHECK_EQ(cz_bt_state(), CZ_BT_OFF);
    CHECK_EQ(host_closes, closes + 1);
    CHECK(!strcmp(cz_setting_get("bt.enabled", ""), "0"));
    CHECK(!info_of(HP).d.connected);
    cz_bt_device_t d[8];
    int n = cz_bt_devices(d, 8);
    int paired = 0;
    for (int i = 0; i < n; i++)
        paired += d[i].paired;
    CHECK(paired >= 2);
    /* fresh boot: state from settings only */
    bt_hci_reset_state();
    CHECK_EQ(cz_bt_power(true), 0);
    cz_bt_get_name(nm, sizeof(nm));
    CHECK(!strcmp(nm, "Zero Two"));
    CHECK(info_of(HP).d.paired);
    CHECK(info_of(KBD).d.paired);
    CHECK_EQ(cz_bt_connect(HP, 10000), 0);        /* key from settings is accepted */
    CHECK(info_of(HP).encrypted);
    CHECK_EQ(cz_bt_disconnect(HP), 0);
}

static void test_l2cap(void)
{
    CHECK_EQ(cz_bt_connect(HP, 10000), 0);
    u16 h = bt_handle_of_addr(HP);
    CHECK(h != 0xFFFF);
    bt_l2cap_chan_t *c = NULL;
    CHECK(bt_l2cap_connect(h, 0x1001, &c, 3000) == -CZ_ECONNREFUSED);
    CHECK_EQ(bt_l2cap_connect(h, L2CAP_PSM_AVDTP, &c, 3000), 0);
    CHECK(c && c->state == L2CAP_ST_OPEN);
    CHECK_EQ(c->rmtu, 895);
    CHECK_EQ(bt_l2cap_disconnect(c, 2000), 0);
    CHECK_EQ(cz_bt_disconnect(HP), 0);
}

void test_a2dp(void);   /* test_a2dp.c */
void test_hid(void);    /* test_hid.c */

int main(void)
{
    host_init();
    cz_bt_add_listener(on_event, NULL);
    test_h4();
    test_addr();
    test_power();
    test_scan();
    test_pair_headphones();
    test_pair_keyboard();
    test_pair_phone_reject_then_accept();
    test_incoming();
    test_remote_lost_key();
    test_errors();
    test_name_and_power();
    test_l2cap();
    test_a2dp();
    test_hid();
    bt_sim_stats_t s = sim();
    printf("sim: %u commands, %u events, %u unknown commands\n", s.cmds, s.events, s.unknown_cmds);
    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails ? 1 : 0;
}

int bt_test_fails(void) { return fails; }
void bt_test_check(int ok, const char *what, int line)
{
    checks++;
    if (!ok) {
        fails++;
        fprintf(stderr, "FAIL test_a2dp.c:%d: %s\n", line, what);
    }
}
