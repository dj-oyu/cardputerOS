/* Unit tests: PV WiFi backend (drivers/wifi/pv_wifi.c) against a simulated
 * host that follows the same rules as emu/core/wifi_sim.c (asynchronous
 * completion: done_seq is written when the command has finished). */
#include <cz/pv.h>

static struct czpv_wifi fake;
#define PVW ((volatile struct czpv_wifi *)&fake)
#include "../../../drivers/wifi/pv_wifi.c"

int t_report(const char *name);
extern void (*t_sleep_hook)(u32 ms);
extern cz_pv_poll_fn t_pv_poller;
extern u64 t_now_ms;

/* ---- stubs for the manager side ---------------------------------------- */
static const cz_wifi_ops_t *registered;
static int link_notes;
void cz_wifi_register_backend(const cz_wifi_ops_t *ops) { registered = ops; }
void cz_wifi_register_ext(const cz_wifi_ext_ops_t *e) { (void)e; }
void cz_wifi_notify_link(bool up) { if (!up) link_notes++; }

/* ---- simulated host ------------------------------------------------------ */
static u32 seen_seq;
static int host_delay_ms;        /* completion latency */
static int host_pending_ms = -1;
static u32 host_pending_seq;
static bool host_dead, host_lazy_state;
static int lazy_steps;

static void host_fill_scan(void)
{
    static const struct { const char *s; int8_t r; uint8_t ch, sec; } a[] = {
        { "CardputerNet", -48, 6, CZPV_SEC_WPA2 }, { "CafeFree", -63, 11, CZPV_SEC_OPEN },
        { "", -20, 1, CZPV_SEC_OPEN }, { "Legacy", -88, 3, CZPV_SEC_WEP },
    };
    for (int i = 0; i < 4; i++) {
        memset(&fake.scan[i], 0, sizeof(fake.scan[i]));
        strcpy(fake.scan[i].ssid, a[i].s);
        fake.scan[i].rssi = a[i].r;
        fake.scan[i].channel = a[i].ch;
        fake.scan[i].security = a[i].sec;
        fake.scan[i].bssid[5] = (uint8_t)i;
    }
    fake.scan_count = 4;
}

static void host_finish(void)
{
    u32 cmd = fake.cmd;
    int st = 0;
    switch (cmd) {
    case CZPV_WIFI_CMD_SCAN:
        host_fill_scan();
        break;
    case CZPV_WIFI_CMD_CONNECT:
        if (!strcmp(fake.ssid, "CardputerNet")) {
            if (strcmp(fake.pass, "cardputer"))
                st = -CZ_EAUTH;
        } else if (strcmp(fake.ssid, "CafeFree")) {
            st = -CZ_ENOENT;
        }
        if (st)
            fake.state = CZPV_WIFI_FAILED;
        else if (host_lazy_state) {
            fake.state = CZPV_WIFI_CONNECTING;   /* reports done before the state settles */
            lazy_steps = 3;
        } else {
            fake.state = CZPV_WIFI_CONNECTED;
            fake.rssi = -50;
        }
        break;
    case CZPV_WIFI_CMD_DISCONNECT:
        fake.state = CZPV_WIFI_IDLE;
        break;
    case CZPV_WIFI_CMD_POWERSAVE:
        st = fake.powersave <= 1 ? 0 : -CZ_EINVAL;
        break;
    default:
        st = -CZ_ENOSYS;
    }
    fake.status = st;
    __sync_synchronize();
    fake.done_seq = host_pending_seq;
}

static void host_step(u32 ms)
{
    if (host_dead)
        return;
    if (lazy_steps > 0 && --lazy_steps == 0) {
        fake.state = CZPV_WIFI_CONNECTED;
        fake.rssi = -52;
    }
    if (fake.cmd_seq != seen_seq) {
        seen_seq = fake.cmd_seq;
        host_pending_seq = seen_seq;
        host_pending_ms = host_delay_ms;
        if (fake.cmd == CZPV_WIFI_CMD_CONNECT)
            fake.state = CZPV_WIFI_CONNECTING;
    }
    if (host_pending_ms >= 0) {
        host_pending_ms -= (int)ms;
        if (host_pending_ms < 0)
            host_finish();
    }
}

static void test_pv(void)
{
    host_fill_scan();
    fake.scan_count = 0;
    t_sleep_hook = host_step;
    host_delay_ms = 300;
    /* registration requires the host feature bit; here we call the ops directly */
    const cz_wifi_ops_t *o = &pv_ops;
    CHECK_STR(o->name, "pv-wifi");
    cz_wifi_ap_t ap[8];
    cz_wifi_status_t st;
    o->status(&st);
    CHECK_EQ(st.state, CZ_WIFI_OFF);
    CHECK_EQ(o->scan(ap, 8, 1000), -CZ_ENODEV);       /* not powered */
    CHECK_EQ(o->power(true), 0);
    o->status(&st);
    CHECK_EQ(st.state, CZ_WIFI_IDLE);
    int n = o->scan(ap, 8, 2000);
    CHECK_EQ(n, 3);                                   /* hidden entry skipped */
    CHECK_STR(ap[0].ssid, "CardputerNet");
    CHECK_EQ(ap[0].security, CZ_WIFI_SEC_WPA2);
    CHECK_EQ(ap[0].channel, 6);
    CHECK_EQ(ap[0].rssi, -48);
    CHECK_EQ(ap[1].security, CZ_WIFI_SEC_OPEN);
    CHECK_STR(ap[2].ssid, "Legacy");
    CHECK_EQ(ap[2].security, CZ_WIFI_SEC_WEP);
    CHECK_EQ(ap[2].bssid[5], 3);
    CHECK_EQ(o->scan(ap, 1, 2000), 1);

    CHECK_EQ(o->connect("CardputerNet", "wrong", 5000), -CZ_EAUTH);
    CHECK_EQ(fake.pass[0], 0);                        /* secret wiped after use */
    CHECK_EQ(o->connect("Nope", "", 5000), -CZ_ENOENT);
    CHECK_EQ(o->connect("CardputerNet", "cardputer", 5000), 0);
    o->status(&st);
    CHECK_EQ(st.state, CZ_WIFI_CONNECTED);
    CHECK_STR(st.ssid, "CardputerNet");
    CHECK_EQ(st.channel, 6);
    CHECK_EQ(st.rssi, -50);
    CHECK_EQ(o->set_powersave(true), 0);
    CHECK_EQ(fake.powersave, 1);

    /* host-side link loss is detected by the poller */
    CHECK(t_pv_poller == NULL);                       /* pv_wifi_init not run in tests */
    pv_poll();
    CHECK_EQ(link_notes, 0);
    fake.state = CZPV_WIFI_IDLE;
    pv_poll();
    CHECK_EQ(link_notes, 1);
    pv_poll();
    CHECK_EQ(link_notes, 1);                          /* reported once */

    /* user disconnect does not count as link loss */
    CHECK_EQ(o->connect("CafeFree", "", 5000), 0);
    pv_poll();
    CHECK_EQ(o->disconnect(), 0);
    pv_poll();
    CHECK_EQ(link_notes, 1);

    /* completion reported before CONNECTED: backend waits for the state */
    host_lazy_state = true;
    CHECK_EQ(o->connect("CardputerNet", "cardputer", 5000), 0);
    CHECK_EQ(fake.state, CZPV_WIFI_CONNECTED);
    host_lazy_state = false;

    /* connect without a prior scan: the backend scans to learn the channel */
    fake.scan_count = 0;
    CHECK_EQ(o->connect("CafeFree", "", 5000), 0);
    o->status(&st);
    CHECK_EQ(st.channel, 11);

    /* power off disconnects */
    CHECK_EQ(o->power(false), 0);
    CHECK_EQ(fake.state, CZPV_WIFI_IDLE);
    o->status(&st);
    CHECK_EQ(st.state, CZ_WIFI_OFF);

    /* dead host: commands time out */
    o->power(true);
    host_dead = true;
    u64 t0 = t_now_ms;
    CHECK_EQ(o->scan(ap, 8, 500), -CZ_ETIMEDOUT);
    CHECK(t_now_ms - t0 >= 500);
    host_dead = false;
    char info[256];
    CHECK(pv_info(info, sizeof(info)) > 0);
    CHECK(strstr(info, "timeouts 1") != NULL);
}

int main(void)
{
    test_pv();
    return t_report("wifi pv backend");
}
