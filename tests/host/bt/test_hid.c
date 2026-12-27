/* Host tests: Bluetooth keyboards and mice, over BR/EDR and over LE, against
 * the simulated ones; the Security Manager's functions against the sample
 * data of the specification (Core Vol 3 Part H, Appendix D). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/crypto.h>
#include <cz/services.h>
#include <cz/input_kbd.h>
#include <cz/pointer.h>
#include <cz/audio_in.h>
#include "host_os.h"
#include "../../../emu/sim/bt/bt_sim.h"
#include "../../../emu/sim/bt/aac_dec.h"
#include <math.h>
#include <cz/audio_drv.h>

void bt_test_check(int ok, const char *what, int line);
#define CHECK(c) bt_test_check(!!(c), "(test_hid.c) " #c, __LINE__)

static const u8 KBD[6] = { 0x04, 0x52, 0xC7, 0xAA, 0xBB, 0xCC };
static const u8 LEK[6] = { 0xF4, 0x3E, 0x9D, 0x77, 0x88, 0x99 };

/* ---- the input system ---- */
static char keys[256];
static int kbds, ptrs, dx, dy, buttons;
static cz_kbd_state_cb_t led_fn;
void cz_keyboard_hid_usage(u32 u, bool down)
{
    size_t l = strlen(keys);
    snprintf(keys + l, sizeof(keys) - l, "%c%x ", down ? '+' : '-', (unsigned)(u & 0xFFFF));
}
void cz_keyboard_hid_attach(bool on, u8 country) { (void)country; kbds += on ? 1 : -1; }
void cz_keyboard_get_state(cz_kbd_state_t *st) { memset(st, 0, sizeof(*st)); st->ext_leds = CZ_KBD_EXT_LED_NUM; }
int  cz_keyboard_add_state_listener(cz_kbd_state_cb_t fn, void *arg) { (void)arg; led_fn = fn; return 0; }
void cz_pointer_attach(bool on) { ptrs += on ? 1 : -1; }
void cz_pointer_report(const cz_pointer_report_t *r) { dx += r->dx; dy += r->dy; buttons = r->buttons; }

static bool typed(const char *want)
{
    bool ok = !strcmp(keys, want);
    if (!ok)
        fprintf(stderr, "keys: \"%s\", expected \"%s\"\n", keys, want);
    keys[0] = 0;
    return ok;
}

static u32 shown;
static int on_pair(int kind, const u8 addr[6], u32 pk)
{
    (void)addr;
    if (kind == CZ_BT_PAIR_DISPLAY) {
        shown = pk;
        bt_sim_le_passkey(pk);                       /* the user types it */
    }
    return 1;
}
static int on_pair_typo(int kind, const u8 addr[6], u32 pk) { return on_pair(kind, addr, kind == CZ_BT_PAIR_DISPLAY ? pk ^ 0x10 : pk); }

static void use(const char *name, const char *what)
{
    static const u8 a_down[] = { 1, 0x02, 0, 0x04, 0, 0, 0, 0, 0 }, up[] = { 1, 0, 0, 0, 0, 0, 0, 0, 0 };
    static const u8 move[] = { 2, 1, 5, 0xFE, 0 }, still[] = { 2, 0, 0, 0, 0 };
    (void)what;
    keys[0] = 0;
    dx = dy = 0;
    CHECK(bt_sim_hid_report(name, a_down, sizeof(a_down)) == 0);
    CHECK(bt_sim_hid_report(name, up, sizeof(up)) == 0);
    CHECK(bt_sim_hid_report(name, move, sizeof(move)) == 0);
    host_advance(50);
    CHECK(typed("+e1 +4 -4 -e1 "));
    CHECK(dx == 5 && dy == -2 && buttons == 1);
    bt_sim_hid_report(name, still, sizeof(still));
    host_advance(20);
    CHECK(buttons == 0);
    /* Caps Lock reaches the keyboard's lights */
    cz_kbd_state_t st;
    memset(&st, 0, sizeof(st));
    st.ext_leds = 3;
    CHECK(led_fn != NULL);
    led_fn(&st, NULL);
    host_advance(50);
    CHECK(bt_sim_hid_leds(name) == 3);
}

static void test_classic(void)
{
    cz_bt_set_pairing_handler(on_pair);
    cz_bt_unpair(KBD);
    cz_bt_device_t d[8];
    CHECK(cz_bt_scan(d, 8, 5000) >= 3);
    CHECK(cz_bt_pair(KBD, 30000) == 0);
    CHECK(kbds == 1 && ptrs == 1 && cz_bt_is_input_active(KBD));
    host_advance(50);
    CHECK(bt_sim_hid_leds("BT K") == 1);              /* Num Lock from the start */
    use("BT K", "after pairing");
    /* a key held when the link goes away is released */
    static const u8 b_down[] = { 1, 0, 0, 0x05, 0, 0, 0, 0, 0 };
    bt_sim_hid_report("BT K", b_down, sizeof(b_down));
    host_advance(20);
    CHECK(bt_sim_link_drop("BT K", 0x13) == 0);
    host_advance(50);
    CHECK(typed("+5 -5 ") && !kbds && !ptrs && !cz_bt_is_input_active(KBD));
    /* a key press: the keyboard connects to us */
    CHECK(bt_sim_remote_connect("BT K") == 0);
    host_advance(1000);
    CHECK(host_run_hid_thread() && kbds == 1);
    use("BT K", "after its own connection");
    CHECK(cz_bt_disconnect(KBD) == 0 && !kbds);
    /* from the device list */
    CHECK(cz_bt_connect(KBD, 10000) == 0 && kbds == 1);
    use("BT K", "after our connection");
    /* after a restart: the pairing is in the settings */
    CHECK(cz_bt_power(false) == 0 && !kbds && !ptrs);
    CHECK(cz_bt_power(true) == 0);
    host_run_thread();
    CHECK(bt_sim_remote_connect("BT K") == 0);
    host_advance(1000);
    CHECK(host_run_hid_thread() && kbds == 1);
    /* a paired device that is no longer on the list may not type */
    cz_bt_disconnect(KBD);
    bt_hid_allow(KBD, false);
    CHECK(bt_sim_remote_connect("BT K") == 0);
    host_advance(1000);
    CHECK(!host_run_hid_thread() && !kbds);
    CHECK(cz_bt_unpair(KBD) == 0);
    CHECK(!strstr(cz_setting_get("bt.hid", ""), "0452C7"));
}

static void le_cycle(const char *what)
{
    cz_bt_devinfo_t i;
    CHECK(cz_bt_device_info(LEK, &i) == 0 && i.d.paired && i.d.connected && i.encrypted);
    CHECK(kbds == 1 && ptrs == 1);
    use("LE K", what);
    CHECK(bt_sim_link_drop("LE K", 0x13) == 0);
    host_advance(200);
    CHECK(!kbds && !ptrs);
    CHECK(bt_sim_remote_connect("LE K") == 0);        /* it advertises: the controller connects */
    host_advance(500);
    CHECK(host_run_hid_thread() && kbds == 1);
    use("LE K", what);
}

static void test_le(void)
{
    cz_bt_device_t d[8];
    CHECK(cz_bt_scan(d, 8, 3000) >= 3);
    cz_bt_devinfo_t i;
    CHECK(cz_bt_device_info(LEK, &i) == 0 && i.addr_type == 1 && i.appearance == 0x03C1 && !strcmp(i.d.name, "LE Keyboard"));
    /* legacy, just works; then the whole life */
    CHECK(cz_bt_pair(LEK, 30000) == 0);
    le_cycle("legacy");
    CHECK(cz_bt_device_info(LEK, &i) == 0 && i.key_type == 4);
    /* a scan while the controller waits for it, and afterwards it still does */
    bt_sim_link_drop("LE K", 0x08);
    host_advance(100);
    CHECK(cz_bt_scan(d, 8, 3000) >= 3);
    host_advance(100);
    CHECK(bt_sim_remote_connect("LE K") == 0);
    host_advance(500);
    CHECK(host_run_hid_thread() && kbds == 1);
    /* restart */
    CHECK(cz_bt_power(false) == 0 && !kbds);
    CHECK(cz_bt_power(true) == 0);
    host_run_thread();
    host_advance(100);
    CHECK(bt_sim_remote_connect("LE K") == 0);
    host_advance(500);
    CHECK(host_run_hid_thread() && kbds == 1);
    use("LE K", "after a restart");
    CHECK(cz_bt_disconnect(LEK) == 0 && !kbds);
    CHECK(cz_bt_connect(LEK, 5000) == 0 && kbds == 1);
    /* legacy with a passkey: wrong, right */
    CHECK(cz_bt_unpair(LEK) == 0 && !kbds);
    bt_sim_le_mode(1, 0);
    cz_bt_set_pairing_handler(on_pair_typo);
    CHECK(cz_bt_pair(LEK, 30000) == -CZ_EAUTH && !kbds);
    CHECK(cz_bt_device_info(LEK, &i) == 0 && !i.d.paired && !i.d.connected);
    cz_bt_set_pairing_handler(on_pair);
    CHECK(cz_bt_pair(LEK, 30000) == 0);
    CHECK(cz_bt_device_info(LEK, &i) == 0 && i.key_type == 5);
    le_cycle("legacy, passkey");
    CHECK(cz_bt_unpair(LEK) == 0);
    /* the keyboard lost the bond: we forget it, too */
    CHECK(cz_bt_pair(LEK, 30000) == 0);
    cz_bt_disconnect(LEK);
    bt_sim_factory_reset();
    cz_bt_power(false);
    cz_bt_power(true);
    host_advance(100);
    CHECK(bt_sim_remote_connect("LE K") == 0);
    host_advance(500);
    CHECK(host_run_hid_thread() && !kbds);
    CHECK(cz_bt_device_info(LEK, &i) == 0 && !i.d.paired && !i.d.connected);
    CHECK(bt_sim_remote_connect("LE K") == -1);       /* nobody waits for it any more */
}

static int ec_keygen(u8 priv[32], u8 pub[64])
{
    u8 p[CZ_EC_MAX_PUB], s[CZ_EC_MAX_PRIV];
    size_t pl, sl;
    cz_ec_keygen(CZ_EC_P256, s, &sl, p, &pl);
    memcpy(priv, s, 32);
    memcpy(pub, p + 1, 64);
    return 0;
}
static int ec_dh(const u8 priv[32], const u8 peer[64], u8 x[32])
{
    u8 p[65] = { 4 }, o[CZ_EC_MAX_PRIV];
    memcpy(p + 1, peer, 64);
    if (cz_ecdh(CZ_EC_P256, priv, 32, p, 65, o) != 32)
        return -1;
    memcpy(x, o, 32);
    return 0;
}

static void test_le_secure(void)
{
    cz_bt_device_t d[8];
    cz_bt_devinfo_t i;
    bt_sim_set_ec(ec_keygen, ec_dh);
    CHECK(cz_bt_scan(d, 8, 3000) >= 3);
    bt_sim_le_mode(0, 1);
    CHECK(cz_bt_pair(LEK, 30000) == 0);
    CHECK(cz_bt_device_info(LEK, &i) == 0 && i.key_type == 4);
    le_cycle("secure connections");
    CHECK(cz_bt_unpair(LEK) == 0);
    bt_sim_le_mode(1, 1);
    cz_bt_set_pairing_handler(on_pair_typo);
    CHECK(cz_bt_pair(LEK, 30000) == -CZ_EAUTH && !kbds);
    cz_bt_set_pairing_handler(on_pair);
    CHECK(cz_bt_pair(LEK, 30000) == 0);
    CHECK(cz_bt_device_info(LEK, &i) == 0 && i.key_type == 5);
    le_cycle("secure connections, passkey");
    CHECK(cz_bt_unpair(LEK) == 0 && !kbds && !ptrs);
}

static const u8 *hex(const char *s, u8 *out)
{
    size_t n = 0;
    for (; *s; s++) {
        if (*s == ' ')
            continue;
        unsigned v;
        sscanf(s, "%2x", &v);
        out[n++] = (u8)v;
        s++;
    }
    return out;
}

static void test_vectors(void)
{
    u8 u[32], v[32], x[16], y[16], w[32], a1[7], a2[7], r[16], io[3], o[16], o2[16], e[16], z[16] = { 0 };
    hex("20b003d2 f297be2c 5e2c83a7 e9f9a5b9 eff49111 acf4fddb cc030148 0e359de6", u);
    hex("55188b3d 32f6bb9a 900afcfb eed4e72a 59cb9ac2 f19d7cfb 6b4fdd49 f47fc5fd", v);
    hex("d5cb8454 d177733e ffffb2ec 712baeab", x);
    hex("a6e8e7cc 25a75f6e 216583f7 ff3dc4cf", y);
    hex("00561237 37bfce", a1);
    hex("00a71370 2dcfc1", a2);
    bt_smp_f4(u, v, x, 0, o);
    CHECK(!memcmp(o, hex("f2c916f1 07a9bd1c f1eda1be a974872d", e), 16));
    bt_smp_f5(hex("ec0234a3 57c8ad05 341010a6 0a397d9b 99796b13 b4f866f1 868d34f3 73bfa698", w), x, y, a1, a2, o, o2);
    CHECK(!memcmp(o, hex("2965f176 a1084a02 fd3f6a20 ce636e20", e), 16));
    CHECK(!memcmp(o2, hex("69867911 69d7cd23 980522b5 94750a38", e), 16));
    bt_smp_f6(o, x, y, hex("12a3343b b453bb54 08da42d2 0c2d0fc8", r), hex("010102", io), a1, a2, o2);
    CHECK(!memcmp(o2, hex("e3c47398 9cd0e8c5 d26c0b09 da958f61", e), 16));
    CHECK(bt_smp_g2(u, v, x, y) == 0x2f9ed5ba);
    static const u8 preq[7] = { 1, 1, 0, 0, 0x10, 7, 7 }, pres[7] = { 2, 3, 0, 0, 8, 0, 5 };
    u8 ia[6], ra[6];
    bt_smp_c1(z, hex("5783D521 56AD6F0E 6388274E C6702EE0", r), preq, pres, 1, hex("A1A2A3A4A5A6", ia), 0,
              hex("B1B2B3B4B5B6", ra), o);
    CHECK(!memcmp(o, hex("1e1e3fef 878988ea d2a74dc5 bef13b86", e), 16));
    bt_smp_s1(z, hex("000F0E0D 0C0B0A09 11223344 55667788", x), hex("01020304 05060708 99AABBCC DDEEFF00", y), o);
    CHECK(!memcmp(o, hex("9a1fe1f0 e8b0f49b 5b4216ae 796da062", e), 16));
    u8 a[6];
    CHECK(bt_smp_resolve(hex("ec0234a3 57c8ad05 341010a6 0a397d9b", r), hex("7081940dfbaa", a)));
    a[5] ^= 1;
    CHECK(!bt_smp_resolve(r, a));
}

/* ---- music as AAC ---- */
const cz_audio_ops_t *host_sink(void);                   /* test_a2dp.c */
static void test_aac(void)
{
    static const u8 HP[6] = { 0x0C, 0xA6, 0x94, 0x11, 0x22, 0x33 };
    static i16 in[44100 * 2], out[60000 * 2];
    char fmt[64];
    cz_setting_set("bt.codec", "auto");
    bt_sim_set_aac(sim_aac_decoder());
    cz_bt_unpair(HP);                                    /* test_le() reset the simulated devices */
    bt_sim_stats_t a, b;
    CHECK(cz_bt_audio_connect(HP) == 0);
    CHECK(cz_bt_audio_format(fmt, sizeof(fmt)) == 0 && !strncmp(fmt, "AAC 44.1 kHz stereo, up to 25", 29));
    while (bt_sim_audio_read(out, 60000) > 0)
        ;
    bt_sim_get_stats(&a);
    for (int i = 0; i < 44100; i++) {
        in[2 * i] = (i16)(8000 * sin(i * 2 * M_PI * 440 / 44100));
        in[2 * i + 1] = (i16)(5000 * sin(i * 2 * M_PI * 1500 / 44100));
    }
    const cz_audio_ops_t *s = host_sink();
    CHECK(s && s->open(44100, 2) == 0);
    for (int i = 0; i < 44100; i += 441)
        CHECK(s->write(in + 2 * i, 441) == 441);
    s->close();
    host_advance(300);
    bt_sim_get_stats(&b);
    CHECK(b.a2dp_bad == a.a2dp_bad && b.a2dp_frames - a.a2dp_frames == 44 + 2 && b.sbc_bitpool == 0);
    size_t n = 0, r;
    while (n < 60000 && (r = bt_sim_audio_read(out + 2 * n, 60000 - n)) > 0)
        n += r;
    CHECK(n == 46 * 1024);
    double sig = 0, err = 0;
    for (int i = 0; i < 2 * 44100; i++) {                /* all of it arrives, the end included */
        double e = out[i + 2 * 2048] - in[i];
        sig += (double)in[i] * in[i];
        err += e * e;
    }
    CHECK(sig > 1000 * err);
    CHECK(cz_bt_audio_disconnect() == 0);
    cz_setting_set("bt.codec", "sbc");                   /* the user prefers SBC */
    CHECK(cz_bt_audio_connect(HP) == 0);
    CHECK(cz_bt_audio_format(fmt, sizeof(fmt)) == 0 && !strncmp(fmt, "SBC", 3));
    cz_bt_audio_disconnect();
    bt_sim_set_aac(NULL);
}

/* ---- the headphones' microphone ---- */
static const cz_mic_ops_t *mic;
void cz_mic_set_bluetooth(const cz_mic_ops_t *ops) { mic = ops; }

static void test_mic(void)
{
    static const u8 HP[6] = { 0x0C, 0xA6, 0x94, 0x11, 0x22, 0x33 };
    static i16 pcm[8000];
    int call;
    u32 sent, before;
    CHECK(mic && !mic->available() && mic->start() < 0);
    cz_bt_unpair(HP);                                    /* test_le() reset the simulated devices: start afresh */
    CHECK(cz_bt_audio_connect(HP) == 0 && mic->available());
    for (int round = 0; round < 2; round++) {            /* the second time over the same connection */
        CHECK(mic->start() == 8000);
        bt_sim_hfp_state(&call, &before);
        CHECK(call == 1);
        int got = 0, zc = 0, r;
        while (got < 8000 && (r = mic->read(pcm + got, (size_t)(8000 - got), 1000)) > 0)
            got += r;
        for (int i = 1; i < got; i++)
            zc += (pcm[i - 1] < 0) != (pcm[i] < 0);
        CHECK(got == 8000 && zc >= 1190 && zc <= 1210);
        CHECK(bt_sim_hfp_state(&call, &sent) == 0 && sent - before >= 15000);
        mic->stop();
        host_advance(50);
        CHECK(bt_sim_hfp_state(&call, &sent) == 0 && call == 0);
    }
    /* most headphones open the hands-free connection themselves: the microphone uses that one */
    cz_bt_audio_disconnect();
    cz_bt_disconnect(HP);
    host_advance(50);
    CHECK(cz_bt_audio_connect(HP) == 0);
    CHECK(bt_sim_hfp_connect() == 0);
    host_advance(200);
    CHECK(bt_sim_hfp_connect() < 0);                     /* it is open */
    CHECK(mic->start() == 8000 && mic->read(pcm, 800, 1000) > 0);
    CHECK(bt_sim_hfp_state(&call, &sent) == 0 && call == 1);
    mic->stop();
    host_advance(50);
    CHECK(bt_sim_hfp_state(&call, &sent) == 0 && call == 0);
    /* music while the microphone is on: suspended, played on in real time but unheard, then heard again */
    static const i16 music[2 * 4410];
    bt_sim_stats_t st;
    const cz_audio_ops_t *o = host_sink();
    CHECK(o && o->open(44100, 2) == 0 && o->write(music, 4410) == 4410);
    bt_sim_get_stats(&st);
    CHECK(st.a2dp_state == 3);
    CHECK(mic->start() == 8000);
    bt_sim_get_stats(&st);
    u32 frames = st.a2dp_frames;
    CHECK(st.a2dp_state == 2);
    CHECK(o->write(music, 4410) == 4410 && mic->read(pcm, 800, 1000) > 0);
    bt_sim_get_stats(&st);
    CHECK(st.a2dp_state == 2 && st.a2dp_frames == frames);
    mic->stop();
    CHECK(o->write(music, 4410) == 4410);
    bt_sim_get_stats(&st);
    CHECK(st.a2dp_state == 3 && st.a2dp_frames > frames && !st.a2dp_bad);
    o->close();
    /* the headphones go away while recording */
    CHECK(mic->start() == 8000);
    bt_sim_link_drop("CZ", 0x13);
    host_advance(20);
    int r;
    while ((r = mic->read(pcm, 8000, 100)) > 0)
        ;
    CHECK(r == -CZ_ENOTCONN && !mic->available());
    mic->stop();
    cz_bt_audio_disconnect();
}

void test_hid(void)
{
    test_vectors();
    CHECK(cz_bt_state() == CZ_BT_ON || cz_bt_power(true) == 0);
    test_classic();
    test_le();
    test_le_secure();
    test_aac();
    test_mic();
    cz_bt_set_pairing_handler(NULL);
}
