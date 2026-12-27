/* Host unit tests for emu/: WiFi simulator state machine, PV byte rings,
 * SDL -> CardputerOS key mapping, skin -> matrix mapping, UTF-8 decoding. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL2/SDL_keycode.h>
#include "czemu.h"
#include "cz/keys.h"
#include "keymap.h"
#include "../../../emu/core/internal.h"

static int fails, checks;
#define CHECK(c)                                                                 \
    do {                                                                         \
        checks++;                                                                \
        if (!(c)) {                                                              \
            fails++;                                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                  \
        }                                                                        \
    } while (0)

static volatile struct czpv_wifi wifi;
static volatile struct czpv_net net;

static int wifi_cmd(czemu_wifi_t *s, uint64_t *now, uint32_t cmd, const char *ssid, const char *pass)
{
    memset((void *)wifi.ssid, 0, sizeof(wifi.ssid));
    memset((void *)wifi.pass, 0, sizeof(wifi.pass));
    if (ssid)
        strcpy((char *)wifi.ssid, ssid);
    if (pass)
        strcpy((char *)wifi.pass, pass);
    wifi.cmd = cmd;
    wifi.cmd_seq++;
    for (int i = 0; i < 500 && wifi.done_seq != wifi.cmd_seq; i++) {
        czemu_wifi_poll(s, *now);
        *now += 10;
    }
    return wifi.done_seq == wifi.cmd_seq ? wifi.status : -9999;
}

static void test_wifi(void)
{
    czemu_wifi_t *s = czemu_wifi_new(&wifi, &net);
    uint64_t now = 1000;
    CHECK(wifi.state == CZPV_WIFI_IDLE && net.link_up == 0);
    /* scan takes time, reports SCANNING meanwhile */
    wifi.cmd = CZPV_WIFI_CMD_SCAN;
    wifi.cmd_seq++;
    czemu_wifi_poll(s, now);
    CHECK(wifi.state == CZPV_WIFI_SCANNING && wifi.done_seq != wifi.cmd_seq);
    for (int i = 0; i < 100 && wifi.done_seq != wifi.cmd_seq; i++)
        czemu_wifi_poll(s, now += 10);
    CHECK(wifi.done_seq == wifi.cmd_seq && wifi.status == 0 && wifi.scan_count == 3);
    CHECK(!strcmp((const char *)wifi.scan[0].ssid, "CardputerNet") && wifi.scan[0].security == CZPV_SEC_WPA2);
    CHECK(!strcmp((const char *)wifi.scan[1].ssid, "CafeFree") && wifi.scan[1].security == CZPV_SEC_OPEN);
    CHECK(!strcmp((const char *)wifi.scan[2].ssid, "Neighbor-5G") && wifi.scan[2].rssi < -78);
    CHECK(wifi.state == CZPV_WIFI_IDLE);

    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_CONNECT, "CardputerNet", "nope") == -201);
    CHECK(wifi.state == CZPV_WIFI_FAILED && net.link_up == 0);
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_CONNECT, "Elsewhere", "") == -2);
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_CONNECT, "Neighbor-5G", "neighbor5g") == 0);
    CHECK(wifi.state == CZPV_WIFI_CONNECTED && net.link_up == 1 && wifi.rssi < -78);
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_CONNECT, "CardputerNet", "cardputer") == 0);
    CHECK(wifi.state == CZPV_WIFI_CONNECTED && net.link_up == 1 && wifi.rssi > -55);
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_SCAN, NULL, NULL) == 0);
    CHECK(wifi.state == CZPV_WIFI_CONNECTED && net.link_up == 1);
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_DISCONNECT, NULL, NULL) == 0);
    CHECK(wifi.state == CZPV_WIFI_IDLE && net.link_up == 0);
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_CONNECT, "CafeFree", "whatever") == 0);
    CHECK(net.link_up == 1);
    wifi.powersave = 1;
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_POWERSAVE, NULL, NULL) == 0);
    CHECK(wifi_cmd(s, &now, 77, NULL, NULL) == -38);
    /* a new command while connecting aborts the connect */
    wifi.cmd = CZPV_WIFI_CMD_CONNECT;
    strcpy((char *)wifi.ssid, "CardputerNet");
    strcpy((char *)wifi.pass, "cardputer");
    wifi.cmd_seq++;
    czemu_wifi_poll(s, now);
    CHECK(wifi.state == CZPV_WIFI_CONNECTING && net.link_up == 0);
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_DISCONNECT, NULL, NULL) == 0);
    CHECK(wifi.state == CZPV_WIFI_IDLE && net.link_up == 0);
    /* AP off the air: associated station loses the link, scans skip it, connects fail */
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_CONNECT, "CardputerNet", "cardputer") == 0 && net.link_up == 1);
    CHECK(czemu_wifi_set_ap(s, "Nowhere", 0) == -1);
    CHECK(czemu_wifi_set_ap(s, "CardputerNet", 0) == 0);
    czemu_wifi_poll(s, now += 10);
    CHECK(wifi.state == CZPV_WIFI_IDLE && net.link_up == 0 && wifi.rssi == 0);
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_SCAN, NULL, NULL) == 0 && wifi.scan_count == 2);
    CHECK(!strcmp((const char *)wifi.scan[0].ssid, "CafeFree"));
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_CONNECT, "CardputerNet", "cardputer") == -2);
    /* going away while associating */
    CHECK(czemu_wifi_set_ap(s, "CardputerNet", 1) == 0);
    czemu_wifi_poll(s, now += 10);
    wifi.cmd = CZPV_WIFI_CMD_CONNECT;
    wifi.cmd_seq++;
    czemu_wifi_poll(s, now += 10);
    CHECK(wifi.state == CZPV_WIFI_CONNECTING);
    czemu_wifi_set_ap(s, "CardputerNet", 0);
    for (int i = 0; i < 300 && wifi.done_seq != wifi.cmd_seq; i++)
        czemu_wifi_poll(s, now += 10);
    CHECK(wifi.status == -2 && wifi.state == CZPV_WIFI_FAILED && net.link_up == 0);
    czemu_wifi_set_ap(s, "CardputerNet", 1);
    CHECK(wifi_cmd(s, &now, CZPV_WIFI_CMD_CONNECT, "CardputerNet", "cardputer") == 0 && net.link_up == 1);
    CHECK(czemu_wifi_ap_name(0) && !strcmp(czemu_wifi_ap_name(2), "Neighbor-5G") && !czemu_wifi_ap_name(3));
    czemu_wifi_reset(s, 1);
    CHECK(net.link_up == 1 && wifi.state == CZPV_WIFI_IDLE);
    czemu_wifi_free(s);
}

static void test_rings(void)
{
    static volatile uint8_t data[16];
    volatile struct czpv_byte_ring r = {0};
    uint8_t out[32];
    CHECK(czemu_byte_ring_write(&r, data, "x", 1) == 0);   /* size 0: unusable */
    r.size = 16;
    CHECK(czemu_byte_ring_write(&r, data, "0123456789", 10) == 10);
    CHECK(czemu_byte_ring_write(&r, data, "abcdefghij", 10) == 6);   /* full */
    CHECK(czemu_byte_ring_read(&r, data, out, 4) == 4 && !memcmp(out, "0123", 4));
    CHECK(czemu_byte_ring_write(&r, data, "XYZW", 4) == 4);          /* wraps */
    CHECK(czemu_byte_ring_read(&r, data, out, 32) == 16 && !memcmp(out, "456789abcdefXYZW", 16));
    r.head = 0xfffffffe;   /* free-running counters wrap */
    r.tail = 0xfffffffe;
    CHECK(czemu_byte_ring_write(&r, data, "hello", 5) == 5 && r.head == 3);
    CHECK(czemu_byte_ring_read(&r, data, out, 5) == 5 && !memcmp(out, "hello", 5));
    r.head = 100;          /* corrupt (> size) -> resync, nothing read */
    r.tail = 0;
    CHECK(czemu_byte_ring_read(&r, data, out, 5) == 0 && r.tail == 100);
}

static void test_keymap(void)
{
    CHECK(czb_sdl_to_cz('a') == CZ_KEY_A && czb_sdl_to_cz('q') == CZ_KEY_Q && czb_sdl_to_cz('m') == CZ_KEY_M);
    CHECK(czb_sdl_to_cz('1') == CZ_KEY_1 && czb_sdl_to_cz('0') == CZ_KEY_0 && czb_sdl_to_cz('9') == CZ_KEY_9);
    CHECK(czb_sdl_to_cz(SDLK_RETURN) == CZ_KEY_ENTER && czb_sdl_to_cz(SDLK_BACKSPACE) == CZ_KEY_BACKSPACE);
    CHECK(czb_sdl_to_cz(SDLK_UP) == CZ_KEY_UP && czb_sdl_to_cz(SDLK_F12) == CZ_KEY_F12);
    CHECK(czb_sdl_to_cz(SDLK_F3) == CZ_KEY_F3 && czb_sdl_to_cz(SDLK_HOME) == CZ_KEY_HOME);
    CHECK(czb_sdl_to_cz('/') == CZ_KEY_SLASH && czb_sdl_to_cz(' ') == CZ_KEY_SPACE);
    CHECK(czb_sdl_to_cz(SDLK_LSHIFT) == CZ_KEY_LEFTSHIFT && czb_is_modifier(CZ_KEY_LEFTSHIFT));
    CHECK(czb_sdl_to_cz(SDLK_KP_5) == CZ_KEY_5);
    CHECK(czb_sdl_to_cz(0x12345) == 0);
    CHECK(czb_sdl_to_cz(SDLK_POWER) == 0);   /* power goes via power_btn_count only */
    CHECK(czb_us_char(CZ_KEY_A, 0) == 'a' && czb_us_char(CZ_KEY_A, 1) == 'A');
    CHECK(czb_us_char(CZ_KEY_2, 1) == '@' && czb_us_char(CZ_KEY_SLASH, 1) == '?');
    CHECK(czb_us_char(CZ_KEY_ENTER, 0) == '\r' && czb_us_char(CZ_KEY_BACKSPACE, 0) == '\b');
    CHECK(czb_us_char(CZ_KEY_TAB, 0) == '\t' && czb_us_char(CZ_KEY_ESC, 0) == 0x1b);
    CHECK(czb_us_char(CZ_KEY_UP, 0) == 0);
    int r = -1, c = -1;
    CHECK(czb_skin_matrix('1', &r, &c) && r == 4 && c == 4);
    CHECK(czb_skin_matrix('2', &r, &c) && r == 0 && c == 0);
    CHECK(czb_skin_matrix('0', &r, &c) && r == 0 && c == 8);
    CHECK(czb_skin_matrix(SDLK_BACKSPACE, &r, &c) && r == 0 && c == 9);
    CHECK(czb_skin_matrix('q', &r, &c) && r == 1 && c == 0);
    CHECK(czb_skin_matrix('l', &r, &c) && r == 2 && c == 8);
    CHECK(czb_skin_matrix(SDLK_RETURN, &r, &c) && r == 2 && c == 9);
    CHECK(czb_skin_matrix('z', &r, &c) && r == 3 && c == 2);
    CHECK(czb_skin_matrix('m', &r, &c) && r == 3 && c == 8);
    CHECK(czb_skin_matrix(' ', &r, &c) && r == 3 && c == 9);
    CHECK(czb_skin_matrix(SDLK_ESCAPE, &r, &c) && r == 4 && c == 0);
    CHECK(czb_skin_matrix(SDLK_TAB, &r, &c) && r == 4 && c == 9);
    CHECK(!czb_skin_matrix(SDLK_HOME, &r, &c));
    CHECK(czb_fn_layer(CZ_KEY_F) == CZ_KEY_UP && czb_fn_layer(CZ_KEY_Z) == CZ_KEY_LEFT);
    CHECK(czb_fn_layer(CZ_KEY_X) == CZ_KEY_DOWN && czb_fn_layer(CZ_KEY_C) == CZ_KEY_RIGHT);
    CHECK(czb_fn_layer(CZ_KEY_1) == CZ_KEY_F1 && czb_fn_layer(CZ_KEY_BACKSPACE) == CZ_KEY_DELETE);
    CHECK(czb_fn_layer(CZ_KEY_G) == CZ_KEY_G);
    uint32_t cp = 0;
    CHECK(czb_utf8_decode("A", &cp) == 1 && cp == 'A');
    CHECK(czb_utf8_decode("\xc3\xa9", &cp) == 2 && cp == 0xe9);
    CHECK(czb_utf8_decode("\xe2\x82\xac", &cp) == 3 && cp == 0x20ac);
    CHECK(czb_utf8_decode("\xf0\x9f\x98\x80", &cp) == 4 && cp == 0x1f600);
    CHECK(czb_utf8_decode("", &cp) == 0);
}

/* The demo remote presses a key every 1.5 s while the guest listens; a signal of the guest is
 * reported once. */
static void test_ir(void)
{
    uint8_t *pv = calloc(1, CZPV_OFF_FB);
    volatile struct czpv_ir *p = (volatile struct czpv_ir *)(pv + CZPV_OFF_IR);
    czemu_ir_t ir = { 0 };
    CHECK(sizeof(struct czpv_ir) <= CZPV_OFF_FB - CZPV_OFF_IR);
    CHECK(!czemu_ir_poll(&ir, pv, 1000) && !czemu_ir_poll(&ir, pv, 9000) && p->rx_seq == 0);
    p->rx_on = 1;
    czemu_ir_poll(&ir, pv, 10000);
    czemu_ir_poll(&ir, pv, 11400);
    CHECK(p->rx_seq == 0);
    czemu_ir_poll(&ir, pv, 11500);
    CHECK(p->rx_seq == 1 && p->rx_count == 67 && p->rx[0] == 9060);
    uint32_t cmd = 0;
    for (int i = 0; i < 8; i++)
        cmd |= (uint32_t)(p->rx[3 + 2 * (16 + i)] > 1000) << i;
    CHECK(cmd == 0x08);
    czemu_ir_poll(&ir, pv, 11600);
    CHECK(p->rx_seq == 1);
    czemu_ir_poll(&ir, pv, 13000);
    CHECK(p->rx_seq == 2);
    p->tx_seq = 1;
    CHECK(czemu_ir_poll(&ir, pv, 13001) && !czemu_ir_poll(&ir, pv, 13002));
    free(pv);
}

int main(void)
{
    test_ir();
    test_wifi();
    test_rings();
    test_keymap();
    printf("%d checks, %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
