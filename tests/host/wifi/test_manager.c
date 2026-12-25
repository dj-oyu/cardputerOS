/* Unit tests: WiFi manager (drivers/wifi/manager.c) with a mock backend:
 * lazy power, scan sorting, connect errors, saved networks, autoconnect
 * selection, reconnect with exponential backoff + radio parking, idle park,
 * enable/disable, restart after a backend fault and `wifi restart`. */
#include "../../../drivers/wifi/manager.c"

int t_report(const char *name);
void t_settings_clear(void);
extern u64 t_now_ms;
extern int t_settings_saves;

/* ---- mock backend ------------------------------------------------------- */
typedef struct { const char *ssid, *pass; int rssi; u8 sec; u8 ch; bool present; } mock_ap_t;
static mock_ap_t aps[] = {
    { "Home",   "homepass1", -60, CZ_WIFI_SEC_WPA2, 6,  true },
    { "Office", "officepw1", -45, CZ_WIFI_SEC_WPA2, 1,  true },
    { "Cafe",   NULL,        -70, CZ_WIFI_SEC_OPEN, 11, true },
};
#define NAPS 3
static int m_power_calls, m_scan_calls, m_connect_calls, m_ps = -1;
static bool m_powered;
static char m_conn[33];

static int m_power_fail;
static int m_noreply;              /* connects that fail: "the AP did not answer" */
static int mock_power(bool on)
{
    m_power_calls++;
    if (on && m_power_fail)
        return m_power_fail;
    m_powered = on;
    if (!on)
        m_conn[0] = 0;
    return 0;
}
static int mock_scan(cz_wifi_ap_t *out, int max, int timeout_ms)
{
    m_scan_calls++;
    if (!m_powered)
        return -CZ_ENODEV;
    int n = 0;
    for (int i = 0; i < NAPS && n < max; i++) {
        if (!aps[i].present)
            continue;
        memset(&out[n], 0, sizeof(out[n]));
        strcpy(out[n].ssid, aps[i].ssid);
        out[n].rssi = (i8)aps[i].rssi;
        out[n].channel = aps[i].ch;
        out[n].security = aps[i].sec;
        n++;
    }
    return n;
}
static int mock_connect(const char *ssid, const char *pass, int timeout_ms)
{
    m_connect_calls++;
    if (!m_powered)
        return -CZ_ENODEV;
    for (int i = 0; i < NAPS; i++) {
        if (strcmp(aps[i].ssid, ssid) || !aps[i].present)
            continue;
        if (aps[i].pass && strcmp(aps[i].pass, pass))
            return -CZ_EAUTH;
        if (m_noreply > 0) {
            m_noreply--;
            return -CZ_EHOSTUNREACH;
        }
        strcpy(m_conn, ssid);
        return 0;
    }
    return -CZ_ENOENT;
}
static int mock_disconnect(void) { m_conn[0] = 0; return 0; }
static int mock_status(cz_wifi_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->state = !m_powered ? CZ_WIFI_OFF : m_conn[0] ? CZ_WIFI_CONNECTED : CZ_WIFI_IDLE;
    if (m_conn[0]) {
        strcpy(st->ssid, m_conn);
        st->rssi = -50;
        st->channel = 6;
    }
    return 0;
}
static int mock_ps(bool on) { m_ps = on; return 0; }
static const cz_wifi_ops_t mock_ops = {
    .name = "mock", .power = mock_power, .scan = mock_scan, .connect = mock_connect,
    .disconnect = mock_disconnect, .status = mock_status, .set_powersave = mock_ps,
};
static int ext_info(char *b, size_t l) { return snprintf(b, l, "mock backend\n"); }
static int dbg_level = -1;
static void ext_dbg(int l) { dbg_level = l; }
static const cz_wifi_ext_ops_t mock_ext = { .info = ext_info, .set_debug = ext_dbg };

static void reset_all(void)
{
    memset(&M, 0, sizeof(M));
    M.enabled = true;
    be = NULL;
    be_ext = NULL;
    t_settings_clear();
    m_power_calls = m_scan_calls = m_connect_calls = 0;
    m_ps = -1;
    m_power_fail = 0;
    m_noreply = 0;
    m_powered = false;
    m_conn[0] = 0;
    for (int i = 0; i < NAPS; i++)
        aps[i].present = true;
    cz_sem_init(&mgr_sem, 0);
    mgr_sem_ready = true;
}

static void test_no_backend(void)
{
    reset_all();
    cz_wifi_ap_t ap[4];
    CHECK_EQ(cz_wifi_scan(ap, 4, 100), -CZ_ENODEV);
    CHECK_EQ(cz_wifi_connect("x", "12345678", 100), -CZ_ENODEV);
    cz_wifi_status_t st;
    CHECK_EQ(cz_wifi_status(&st), -CZ_ENODEV);
    CHECK_EQ(st.state, CZ_WIFI_OFF);
    CHECK_EQ(cz_wifi_autoconnect(), -CZ_ENODEV);
    CHECK_STR(cz_wifi_backend_name(), "none");
    CHECK(!cz_wifi_has_backend());
}

static void test_scan_connect(void)
{
    reset_all();
    cz_wifi_register_backend(&mock_ops);
    cz_wifi_register_ext(&mock_ext);
    cz_wifi_status_t st;
    cz_wifi_status(&st);
    CHECK_EQ(st.state, CZ_WIFI_IDLE);                 /* enabled, radio parked */
    CHECK_EQ(m_power_calls, 0);
    cz_wifi_ap_t ap[8];
    int n = cz_wifi_scan(ap, 8, 1000);
    CHECK_EQ(n, 3);
    CHECK_EQ(m_power_calls, 1);                       /* powered lazily */
    CHECK_STR(ap[0].ssid, "Office");                  /* strongest first */
    CHECK_STR(ap[1].ssid, "Home");
    CHECK_STR(ap[2].ssid, "Cafe");
    CHECK_EQ(cz_wifi_scan(ap, 2, 1000), 2);           /* clipped to max */
    CHECK_EQ(m_power_calls, 1);
    cz_wifi_ap_t last[8];
    CHECK_EQ(cz_wifi_last_scan(last, 8), 3);
    CHECK_STR(last[2].ssid, "Cafe");

    u32 seq = cz_wifi_status_seq();
    CHECK_EQ(cz_wifi_connect("Home", "badpass12", 1000), -CZ_EAUTH);
    CHECK_EQ(cz_wifi_last_error(), -CZ_EAUTH);
    CHECK(cz_wifi_status_seq() != seq);
    cz_wifi_status_cached(&st);
    CHECK_EQ(st.state, CZ_WIFI_FAILED);
    CHECK_EQ(cz_wifi_connect("Nowhere", "whatever1", 1000), -CZ_ENOENT);
    CHECK_EQ(cz_wifi_connect("", "x", 1000), -CZ_EINVAL);
    CHECK_EQ(cz_wifi_connect("0123456789012345678901234567890123", "x", 1000), -CZ_EINVAL);

    CHECK_EQ(cz_wifi_connect("Home", "homepass1", 1000), 0);
    CHECK_EQ(m_ps, 1);                                /* power save on by default */
    cz_wifi_status(&st);
    CHECK_EQ(st.state, CZ_WIFI_CONNECTED);
    CHECK_STR(st.ssid, "Home");
    cz_wifi_status_cached(&st);
    CHECK_EQ(st.state, CZ_WIFI_CONNECTED);
    cz_setting_set_int("wifi.powersave", 0);
    CHECK_EQ(cz_wifi_connect("Cafe", "", 1000), 0);   /* open network */
    CHECK_EQ(m_ps, 0);
    CHECK_EQ(cz_wifi_save_current(), 0);
    CHECK(cz_wifi_is_saved("Cafe"));
    CHECK_EQ(cz_wifi_disconnect(), 0);
    CHECK_EQ(cz_wifi_save_current(), -CZ_ENOTCONN);
    cz_wifi_status(&st);
    CHECK_EQ(st.state, CZ_WIFI_IDLE);

    char info[256];
    CHECK(cz_wifi_info(info, sizeof(info)) > 0);
    CHECK(strstr(info, "mock backend") != NULL);
    cz_wifi_set_debug(2);
    CHECK_EQ(dbg_level, 2);
}

static void test_saved(void)
{
    reset_all();
    cz_wifi_register_backend(&mock_ops);
    char s[33];
    CHECK_EQ(cz_wifi_saved_count(), 0);
    CHECK_EQ(cz_wifi_saved_get(0, s), -CZ_ENOENT);
    CHECK_EQ(cz_wifi_save_network("Home", "homepass1"), 0);
    CHECK_EQ(cz_wifi_save_network("Office", "officepw1"), 0);
    CHECK(t_settings_saves > 0);
    CHECK_EQ(cz_wifi_saved_count(), 2);
    cz_wifi_saved_get(0, s);
    CHECK_STR(s, "Office");                           /* most recent first */
    cz_wifi_saved_get(1, s);
    CHECK_STR(s, "Home");
    CHECK_EQ(cz_wifi_save_network("Home", "newpass12"), 0);   /* update moves to front */
    CHECK_EQ(cz_wifi_saved_count(), 2);
    cz_wifi_saved_get(0, s);
    CHECK_STR(s, "Home");
    CHECK_STR(cz_setting_get("wifi.net.0.pass", ""), "newpass12");
    CHECK_STR(cz_setting_get("wifi.net.1.ssid", ""), "Office");
    /* connect with NULL password uses the saved one */
    aps[0].pass = "newpass12";
    CHECK_EQ(cz_wifi_connect("Home", NULL, 1000), 0);
    aps[0].pass = "homepass1";
    /* capacity */
    for (int i = 0; i < 12; i++) {
        char n[16];
        snprintf(n, sizeof(n), "Net%d", i);
        cz_wifi_save_network(n, "password");
    }
    CHECK_EQ(cz_wifi_saved_count(), CZ_WIFI_MAX_SAVED);
    cz_wifi_saved_get(0, s);
    CHECK_STR(s, "Net11");
    CHECK(!cz_wifi_is_saved("Home"));                 /* oldest dropped */
    /* forget compacts the list */
    CHECK_EQ(cz_wifi_forget_network("Net9"), 0);
    CHECK_EQ(cz_wifi_saved_count(), CZ_WIFI_MAX_SAVED - 1);
    cz_wifi_saved_get(1, s);
    CHECK_STR(s, "Net10");
    cz_wifi_saved_get(2, s);
    CHECK_STR(s, "Net8");
    CHECK_STR(cz_setting_get("wifi.net.7.ssid", "x"), "");
    CHECK_EQ(cz_wifi_forget_network("Net9"), -CZ_ENOENT);
    CHECK_EQ(cz_wifi_save_network("", "x"), -CZ_EINVAL);
    /* forgetting the connected network disconnects */
    reset_all();
    cz_wifi_register_backend(&mock_ops);
    cz_wifi_save_network("Office", "officepw1");
    CHECK_EQ(cz_wifi_connect("Office", NULL, 1000), 0);
    cz_wifi_status_t st;
    cz_wifi_status(&st);
    CHECK_EQ(cz_wifi_forget_network("Office"), 0);
    CHECK_EQ(m_conn[0], 0);
}

static void test_autoconnect(void)
{
    reset_all();
    cz_wifi_register_backend(&mock_ops);
    CHECK_EQ(cz_wifi_autoconnect(), -CZ_ENOENT);      /* nothing saved */
    cz_wifi_save_network("Office", "officepw1");
    cz_wifi_save_network("Home", "homepass1");        /* Home is most recent */
    CHECK_EQ(cz_wifi_autoconnect(), 0);
    CHECK_STR(m_conn, "Office");                      /* but Office is stronger */
    cz_wifi_disconnect();
    M.have_target = false;
    aps[1].present = false;
    CHECK_EQ(cz_wifi_autoconnect(), 0);
    CHECK_STR(m_conn, "Home");
    /* wrong saved password -> falls through to the next candidate */
    cz_wifi_disconnect();
    M.have_target = false;
    aps[1].present = true;
    cz_wifi_save_network("Office", "WRONGpass");
    CHECK_EQ(cz_wifi_autoconnect(), 0);
    CHECK_STR(m_conn, "Home");
    /* nothing known in range */
    cz_wifi_disconnect();
    M.have_target = false;
    M.user_disc = false;
    aps[0].present = aps[1].present = false;
    CHECK_EQ(cz_wifi_autoconnect(), -CZ_ENOENT);
    /* candidates: target first, no duplicates; scan failure keeps all */
    cand_t c[10];
    M.have_target = true;
    strcpy(M.cur_ssid, "Home");
    strcpy(M.cur_pass, "homepass1");
    int n = build_candidates(c, 10, NULL, -CZ_EIO, true);
    CHECK_EQ(n, 2);
    CHECK_STR(c[0].ssid, "Home");
    CHECK_STR(c[1].ssid, "Office");
    CHECK_EQ(build_candidates(c, 10, NULL, -CZ_EIO, false), 1);
}

/* wifi.autoconnect=0: no joining saved networks unprompted, but a dropped
 * user-chosen network is still re-joined */
static void test_autoconnect_setting(void)
{
    reset_all();
    cz_wifi_register_backend(&mock_ops);
    cz_setting_set_int("wifi.autoconnect", 0);
    cz_wifi_save_network("Home", "homepass1");
    M.ev_kick = true;
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry, 0);
    CHECK_EQ(m_connect_calls, 0);
    CHECK_EQ(cz_wifi_connect("Office", "officepw1", 1000), 0);
    m_conn[0] = 0;
    cz_wifi_notify_link(false);
    mgr_step(t_now_ms);
    CHECK(M.next_retry != 0);
    aps[1].present = false;                           /* Office gone, Home visible */
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK_EQ(m_conn[0], 0);                           /* Home not joined on its own */
    CHECK(M.next_retry != 0);                         /* keeps trying Office */
    aps[1].present = true;
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK_STR(m_conn, "Office");
    /* an explicit autoconnect still uses saved networks */
    cz_wifi_disconnect();
    M.have_target = false;
    aps[1].present = false;
    CHECK_EQ(cz_wifi_autoconnect(), 0);
    CHECK_STR(m_conn, "Home");
}

static void test_reconnect_backoff(void)
{
    reset_all();
    cz_wifi_register_backend(&mock_ops);
    cz_setting_set_int("wifi.idle_off_s", 120);
    cz_wifi_save_network("Home", "homepass1");
    CHECK_EQ(cz_wifi_connect("Home", NULL, 1000), 0);
    /* AP disappears */
    aps[0].present = false;
    m_conn[0] = 0;
    cz_wifi_notify_link(false);
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry, t_now_ms + 1000);
    CHECK_EQ(mgr_next_wait(t_now_ms), 1000);
    u32 expect[] = { 5000, 10000, 20000, 40000, 80000, 160000, 300000, 300000 };
    for (int i = 0; i < 8; i++) {
        t_now_ms = M.next_retry;
        mgr_step(t_now_ms);
        CHECK_EQ(M.next_retry - t_now_ms, expect[i]);
        if (expect[i] >= PARK_BACKOFF_MS)
            CHECK(!m_powered);                        /* radio parked between retries */
        else
            CHECK(m_powered);
    }
    /* AP comes back: next retry reconnects */
    aps[0].present = true;
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK_STR(m_conn, "Home");
    CHECK_EQ(M.retry_n, 0);
    CHECK_EQ(M.next_retry, 0);
    CHECK_EQ(mgr_next_wait(t_now_ms), -1);            /* connected: nothing to do */

    /* user disconnect: no automatic reconnect */
    cz_wifi_disconnect();
    cz_wifi_notify_link(false);
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry, 0);
    CHECK_EQ(m_conn[0], 0);
    /* explicit kick (e.g. `wifi on`) clears it */
    CHECK_EQ(cz_wifi_set_enabled(true), 0);
    mgr_step(t_now_ms);
    CHECK_STR(m_conn, "Home");
}

/* The backend reports that the chip stopped working: the radio is powered off
 * and on, the network rejoined; faults again within a minute back off. */
static void test_fault_restart(void)
{
    reset_all();
    cz_wifi_register_backend(&mock_ops);
    cz_wifi_save_network("Home", "homepass1");
    CHECK_EQ(cz_wifi_connect("Home", NULL, 1000), 0);
    int calls = m_power_calls;
    /* the driver takes the link down, then reports the fault */
    m_conn[0] = 0;
    cz_wifi_notify_link(false);
    cz_wifi_notify_fault("no send credit");
    mgr_step(t_now_ms);
    CHECK_EQ(m_power_calls, calls + 1);                 /* powered off */
    CHECK(!m_powered);
    CHECK_EQ(M.restarts, 1);
    CHECK_STR(M.fault_why, "no send credit");
    CHECK_EQ(M.next_retry, t_now_ms + FAULT_RETRY_MS);
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK(m_powered);                                   /* on again */
    CHECK_STR(m_conn, "Home");
    char info[512];
    cz_wifi_info(info, sizeof(info));
    CHECK(strstr(info, "restarts after a fault 1, last: no send credit") != NULL);
    /* again 10 s later: 5 s backoff, then 10 s */
    t_now_ms += 10000;
    m_conn[0] = 0;
    cz_wifi_notify_fault("ioctls unanswered");
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry - t_now_ms, 5000);
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK_STR(m_conn, "Home");
    t_now_ms += 10000;
    m_conn[0] = 0;
    cz_wifi_notify_fault("ioctls unanswered");
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry - t_now_ms, 10000);
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK_STR(m_conn, "Home");
    /* a fault long after the last one: quick again */
    t_now_ms += FAULT_AGAIN_MS + 1;
    m_conn[0] = 0;
    cz_wifi_notify_fault("no send credit");
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry, t_now_ms + FAULT_RETRY_MS);
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK_STR(m_conn, "Home");
    CHECK_EQ(M.restarts, 4);
    /* radio parked (not powered): a late fault report changes nothing */
    cz_wifi_radio_off();
    calls = m_power_calls;
    cz_wifi_notify_fault("late");
    mgr_step(t_now_ms);
    CHECK_EQ(m_power_calls, calls);
    CHECK_EQ(M.restarts, 4);
    /* user disconnected: restarted, but stays disconnected */
    CHECK_EQ(cz_wifi_connect("Home", NULL, 1000), 0);
    cz_wifi_disconnect();
    m_conn[0] = 0;
    cz_wifi_notify_fault("no send credit");
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry, 0);
    CHECK(!m_powered);
}

/* `wifi restart`: off, on, rejoin; refused while WiFi is switched off. */
static void test_restart_cmd(void)
{
    reset_all();
    CHECK_EQ(cz_wifi_restart(), -CZ_ENODEV);
    cz_wifi_register_backend(&mock_ops);
    cz_wifi_save_network("Home", "homepass1");
    CHECK_EQ(cz_wifi_connect("Home", NULL, 1000), 0);
    int calls = m_power_calls;
    CHECK_EQ(cz_wifi_restart(), 0);
    CHECK_EQ(m_power_calls, calls + 2);                 /* off, on */
    CHECK_STR(m_conn, "Home");
    /* the AP ignores the first join after the power cycle: the manager retries */
    m_noreply = 1;
    CHECK_EQ(cz_wifi_restart(), -CZ_EHOSTUNREACH);
    CHECK(m_powered);
    CHECK_EQ(m_conn[0], 0);
    mgr_step(t_now_ms);                                 /* the kick: retried at once */
    CHECK_STR(m_conn, "Home");
    m_power_fail = -CZ_EIO;                             /* the chip does not come up */
    CHECK_EQ(cz_wifi_restart(), -CZ_EIO);
    CHECK(!m_powered);
    m_power_fail = 0;
    CHECK_EQ(cz_wifi_set_enabled(false), 0);
    CHECK_EQ(cz_wifi_restart(), -CZ_EPERM);
}

/* An AP that does not answer our authentication (we left it a moment ago)
 * is retried once after 1 s, then with the usual backoff. */
static void test_noreply_retry(void)
{
    reset_all();
    cz_wifi_register_backend(&mock_ops);
    cz_wifi_save_network("Home", "homepass1");
    aps[1].present = aps[2].present = false;
    m_noreply = 3;
    CHECK_EQ(cz_wifi_set_enabled(true), 0);
    mgr_step(t_now_ms);
    CHECK_EQ(m_conn[0], 0);
    CHECK_EQ(M.next_retry - t_now_ms, QUICK_RETRY_MS);
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry - t_now_ms, 5000);          /* only once: then the backoff */
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry - t_now_ms, 10000);
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK_STR(m_conn, "Home");
    CHECK(!M.quick_retried);                          /* armed again after the success */
    /* a wrong password is not retried quickly */
    cz_wifi_disconnect();
    aps[0].pass = "changed12";
    CHECK_EQ(cz_wifi_set_enabled(true), 0);
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry - t_now_ms, 5000);
    aps[0].pass = "homepass1";
}

static void test_enable_idle(void)
{
    reset_all();
    cz_wifi_register_backend(&mock_ops);
    cz_setting_set_int("wifi.idle_off_s", 120);
    cz_wifi_ap_t ap[4];
    CHECK_EQ(cz_wifi_scan(ap, 4, 100), 3);
    CHECK(m_powered);
    /* idle: parked after wifi.idle_off_s */
    int w = mgr_next_wait(t_now_ms);
    CHECK_EQ(w, 120000);
    t_now_ms += 119000;
    mgr_step(t_now_ms);
    CHECK(m_powered);
    t_now_ms += 1000;
    mgr_step(t_now_ms);
    CHECK(!m_powered);
    cz_wifi_status_t st;
    cz_wifi_status(&st);
    CHECK_EQ(st.state, CZ_WIFI_IDLE);
    /* disabled */
    CHECK_EQ(cz_wifi_set_enabled(false), 0);
    CHECK_EQ(cz_setting_get_int("wifi.enabled", 1), 0);
    CHECK(!cz_wifi_is_enabled());
    cz_wifi_status(&st);
    CHECK_EQ(st.state, CZ_WIFI_OFF);
    CHECK_EQ(cz_wifi_scan(ap, 4, 100), -CZ_EPERM);
    CHECK_EQ(cz_wifi_connect("Home", "homepass1", 100), -CZ_EPERM);
    CHECK_EQ(cz_wifi_autoconnect(), -CZ_EPERM);
    CHECK(!m_powered);
    CHECK_EQ(cz_wifi_set_enabled(true), 0);
    CHECK_EQ(cz_setting_get_int("wifi.enabled", 0), 1);
    CHECK(m_powered);
    /* idle_off_s = 0 disables parking */
    cz_setting_set_int("wifi.idle_off_s", 0);
    t_now_ms += 10000000;
    mgr_step(t_now_ms);
    CHECK(m_powered);
    CHECK_EQ(mgr_next_wait(t_now_ms), -1);
}

/* broken radio: error reported, no endless power cycling */
static void test_power_fail(void)
{
    reset_all();
    cz_wifi_register_backend(&mock_ops);
    cz_wifi_save_network("Home", "homepass1");
    m_power_fail = -CZ_ENODEV;
    cz_wifi_ap_t ap[4];
    CHECK_EQ(cz_wifi_scan(ap, 4, 100), -CZ_ENODEV);
    CHECK_EQ(cz_wifi_last_error(), -CZ_ENODEV);
    CHECK(!m_powered);
    M.next_retry = t_now_ms;
    int calls = m_power_calls;
    mgr_step(t_now_ms);
    CHECK_EQ(M.next_retry, 0);                        /* no hardware: give up */
    CHECK_EQ(m_power_calls, calls + 1);
    /* transient failure (e.g. firmware file not readable yet): retried */
    m_power_fail = -CZ_EIO;
    M.next_retry = t_now_ms;
    mgr_step(t_now_ms);
    CHECK(M.next_retry > t_now_ms);
    m_power_fail = 0;
    t_now_ms = M.next_retry;
    mgr_step(t_now_ms);
    CHECK_STR(m_conn, "Home");
}

static void test_helpers(void)
{
    CHECK_EQ(cz_wifi_rssi_bars(-40), 4);
    CHECK_EQ(cz_wifi_rssi_bars(-60), 3);
    CHECK_EQ(cz_wifi_rssi_bars(-70), 2);
    CHECK_EQ(cz_wifi_rssi_bars(-85), 1);
    CHECK_EQ(cz_wifi_rssi_bars(-100), 0);
    CHECK_EQ(cz_wifi_rssi_bars(0), 0);
    CHECK_STR(cz_wifi_state_name(CZ_WIFI_CONNECTED), "connected");
    CHECK_STR(cz_wifi_sec_name(CZ_WIFI_SEC_WPA2), "WPA2");
    CHECK(strstr(cz_wifi_strerror(-CZ_EAUTH), "password") != NULL);
    CHECK(strstr(cz_wifi_strerror(-CZ_EHOSTUNREACH), "did not answer") != NULL);
    CHECK_EQ(backoff_ms(0), 5000);
    CHECK_EQ(backoff_ms(3), 40000);
    CHECK_EQ(backoff_ms(100), 300000);
}

int main(void)
{
    test_no_backend();
    test_scan_connect();
    test_saved();
    test_autoconnect();
    test_autoconnect_setting();
    test_reconnect_backoff();
    test_noreply_retry();
    test_fault_restart();
    test_restart_cmd();
    test_enable_idle();
    test_power_fail();
    test_helpers();
    return t_report("wifi manager");
}
