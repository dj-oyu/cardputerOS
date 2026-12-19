/* Bluetooth end-to-end self test (emulator + PV BT controller simulator).
 * Build: python3 tools/build.py -B build/bt -D CZ_SELFTEST_BT
 * Run:   python3 tests/host/bt/qemu_bt.py -k build/bt/kernel8.img --expect "BT SELFTEST PASSED" */
#ifdef CZ_SELFTEST_BT
#include <string.h>
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/audio_drv.h>
#include "bt_internal.h"

#define CHECK(c) do { if (!(c)) { fails++; CZ_LOGE("bt-test", "FAIL line %d: %s", __LINE__, #c); } } while (0)

#ifdef CZ_SELFTEST_BT_AUDIO
static i16 tone_buf[441 * 2];
static volatile int writer_short, writer_done;
static void fill_tone(int blk)
{
    for (int i = 0; i < 441; i++) {
        int ph = (blk * 441 + i) % 44;              /* ~1 kHz square wave */
        tone_buf[2 * i] = tone_buf[2 * i + 1] = (i16)(ph < 22 ? 8000 : -8000);
    }
}
static void writer(void *arg)
{
    int blocks = (int)(uintptr_t)arg;
    if (cz_audio_open(44100, 2) < 0)
        writer_short++;
    for (int blk = 0; blk < blocks; blk++) {
        fill_tone(blk);
        if (cz_audio_write(tone_buf, 441) != 441)
            writer_short++;
    }
    cz_audio_close();
    writer_done = 1;
}
static const char *audio_out(void)
{
    cz_audio_status_t st;
    return cz_audio_status(&st) == 0 && st.backend ? st.backend : "?";
}
#endif

static void bt_selftest(void *arg)
{
    (void)arg;
    int fails = 0, r;
    cz_sleep_ms(300);
    CZ_LOGI("bt-test", "start");
    r = cz_bt_power(true);
    CHECK(r == 0);
    if (r) {
        CZ_LOGE("bt-test", "BT SELFTEST FAILED (power on %d)", r);
        return;
    }
    u8 me[6];
    char s[18];
    cz_bt_local_addr(me);
    cz_bt_addr_str(me, s);
    CZ_LOGI("bt-test", "local address %s", s);
    cz_bt_device_t d[8];
    u64 t0 = cz_time_ms();
    int n = cz_bt_scan(d, 8, 4000);
    CZ_LOGI("bt-test", "scan: %d devices in %u ms", n, (unsigned)(cz_time_ms() - t0));
    for (int i = 0; i < n; i++) {
        cz_bt_addr_str(d[i].addr, s);
        CZ_LOGI("bt-test", "  %s %d dBm cod %06x %s%s", s, d[i].rssi, (unsigned)d[i].cod, d[i].name,
                d[i].le ? " (LE)" : "");
    }
    CHECK(n == 3);
    u8 hp[6], kb[6], ph[6];
    CHECK(cz_bt_find("CZ Headphones", hp) == 0);
    CHECK(cz_bt_find("BT Keyboard", kb) == 0);
    CHECK(cz_bt_find("Pixel Phone", ph) == 0);
    t0 = cz_time_ms();
    r = cz_bt_pair(hp, 20000);
    CZ_LOGI("bt-test", "pair headphones: %d (%u ms)", r, (unsigned)(cz_time_ms() - t0));
    CHECK(r == 0);
    CHECK(cz_bt_pair(kb, 20000) == 0);
    CHECK(cz_bt_disconnect(kb) == 0);
    CHECK(cz_bt_disconnect(hp) == 0);
    r = cz_bt_connect(hp, 10000);
    CHECK(r == 0);
    cz_bt_devinfo_t di;
    CHECK(cz_bt_device_info(hp, &di) == 0 && di.d.paired && di.d.connected && di.encrypted);
#ifdef CZ_SELFTEST_BT_AUDIO
    r = cz_bt_audio_connect(hp);
    CZ_LOGI("bt-test", "a2dp connect: %d", r);
    CHECK(r == 0);
    if (r == 0) {
        /* 1 s of a 1 kHz tone through the audio core (BT sink while connected) */
        CHECK(!strcmp(audio_out(), "bt-a2dp"));
        t0 = cz_time_ms();
        writer((void *)(uintptr_t)100);
        u64 took = cz_time_ms() - t0;
        CZ_LOGI("bt-test", "a2dp: 1 s of audio written in %u ms, %u packets", (unsigned)took,
                (unsigned)bt_a2dp_packets());
        CHECK(writer_short == 0);
        CHECK(took >= 800 && took <= 1500);
        CHECK(cz_bt_audio_active());
        CHECK(cz_bt_audio_disconnect() == 0);
        CHECK(strcmp(audio_out(), "bt-a2dp") != 0);
        /* link loss while a writer thread plays: output falls back to local */
        CHECK(cz_bt_audio_connect(hp) == 0);
        writer_done = 0;
        writer_short = 0;
        cz_thread_create("bt-test-w", writer, (void *)(uintptr_t)100, 0, CZ_PRIO_NORMAL);
        cz_sleep_ms(300);
        CHECK(cz_bt_disconnect(hp) == 0);
        for (int i = 0; i < 300 && !writer_done; i++)
            cz_sleep_ms(10);
        CHECK(writer_done && writer_short == 0);
        CHECK(!cz_bt_audio_active());
        CHECK(strcmp(audio_out(), "bt-a2dp") != 0);
        CZ_LOGI("bt-test", "a2dp link loss: output %s, writer %s", audio_out(),
                writer_done ? "finished" : "stuck");
        CHECK(cz_bt_connect(hp, 10000) == 0);
    }
#endif
    CHECK(cz_bt_set_name("CZ Selftest") == 0);
    CHECK(cz_bt_set_discoverable(true) == 0);
    CHECK(cz_bt_set_discoverable(false) == 0);
    CHECK(cz_bt_disconnect(hp) == 0);
    CHECK(cz_bt_power(false) == 0);
    CHECK(cz_bt_state() == CZ_BT_OFF);
    CHECK(cz_bt_power(true) == 0);
    CHECK(cz_bt_device_info(hp, &di) == 0 && di.d.paired);
    CHECK(cz_bt_power(false) == 0);
    cz_bt_info_t in;
    cz_bt_info(&in);
    CZ_LOGI("bt-test", "cmds %u events %u errors %u", (unsigned)in.cmds_sent, (unsigned)in.events,
            (unsigned)in.errors);
    CZ_LOGI("bt-test", "BT SELFTEST %s (%d failures)", fails ? "FAILED" : "PASSED", fails);
}

static int bt_selftest_init(void)
{
    cz_thread_create("bt-test", bt_selftest, NULL, 0, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(bt_selftest_init, CZ_INIT_APP);
#endif
