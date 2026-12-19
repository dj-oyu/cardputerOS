/* Host unit tests for the portable parts of net/core:
 * IP/URL/HTTP helpers (net_util.c) and the PV NIC frame rings (pv_netring.h). */
#define PVR_BARRIER() __sync_synchronize()
#include "net_util.h"
#include "pv_netring.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void test_ip(void)
{
    char s[16];
    cz_ip_to_str(0x0100007f, s);
    CHECK(!strcmp(s, "127.0.0.1"));
    cz_ip_to_str(0xffffffff, s);
    CHECK(!strcmp(s, "255.255.255.255"));
    cz_ip_to_str(0, s);
    CHECK(!strcmp(s, "0.0.0.0"));
    cz_ip_to_str(0x0f02000a, s);
    CHECK(!strcmp(s, "10.0.2.15"));
    u32 ip = 0;
    CHECK(cz_ip_from_str("10.0.2.15", &ip) == 0 && ip == 0x0f02000a);
    CHECK(cz_ip_from_str("255.255.255.255", &ip) == 0 && ip == 0xffffffff);
    CHECK(cz_ip_from_str("0.0.0.0", &ip) == 0 && ip == 0);
    const char *bad[] = { "", "1.2.3", "1.2.3.4.5", "256.1.1.1", "1..2.3", "a.b.c.d", "1.2.3.4 ",
                          "1.2.3.-4", "1234.1.1.1", "example.com", "1.2.3.", NULL };
    for (int i = 0; bad[i]; i++) {
        CHECK(cz_ip_from_str(bad[i], &ip) == -CZ_EINVAL);
    }
    CHECK(cz_ip_from_str(NULL, &ip) == -CZ_EINVAL);
    /* round trip */
    for (u32 i = 0; i < 100000; i++) {
        u32 v = i * 2654435761u, w;
        cz_ip_to_str(v, s);
        CHECK(cz_ip_from_str(s, &w) == 0 && w == v);
    }
}

static void test_url(void)
{
    net_url_t u;
    CHECK(net_parse_url("http://example.com/index.html", &u) == 0 && !strcmp(u.host, "example.com") &&
          u.port == 80 && !strcmp(u.path, "/index.html"));
    CHECK(net_parse_url("10.0.2.2:8080", &u) == 0 && !strcmp(u.host, "10.0.2.2") && u.port == 8080 &&
          !strcmp(u.path, "/"));
    CHECK(net_parse_url("HTTP://Host:1/a/b?c=d#frag", &u) == 0 && !strcmp(u.host, "Host") && u.port == 1 &&
          !strcmp(u.path, "/a/b?c=d"));
    CHECK(net_parse_url("host?q=1", &u) == 0 && !strcmp(u.path, "/?q=1"));
    CHECK(net_parse_url("host#x", &u) == 0 && !strcmp(u.path, "/"));
    CHECK(net_parse_url("https://example.com/", &u) == -CZ_ENOSYS);
    CHECK(net_parse_url("http://", &u) == -CZ_EINVAL);
    CHECK(net_parse_url("http://h:0/", &u) == -CZ_EINVAL);
    CHECK(net_parse_url("http://h:65536/", &u) == -CZ_EINVAL);
    CHECK(net_parse_url("http://h:/", &u) == -CZ_EINVAL);
    CHECK(net_parse_url("http://h:12x/", &u) == -CZ_EINVAL);
    char longp[400];
    memset(longp, 'a', sizeof(longp));
    memcpy(longp, "h/", 2);
    longp[sizeof(longp) - 1] = 0;
    CHECK(net_parse_url(longp, &u) == -CZ_EINVAL);
}

static void test_http(void)
{
    const char *r = "HTTP/1.0 200 OK\r\nServer: x\r\n\r\nbody";
    CHECK(net_http_status(r, strlen(r)) == 200);
    CHECK(net_http_header_end(r, strlen(r)) == (long)(strlen(r) - 4));
    CHECK(net_http_status("HTTP/1.1 404\r\n", 14) == 404);
    CHECK(net_http_status("HTTP/1.1 2x0 OK", 15) == -1);
    CHECK(net_http_status("SSH-2.0-x", 9) == -1);
    CHECK(net_http_header_end("abc\r\n\r", 6) == -1);
}

/* PV ring: guest produces (tx) / host consumes and host produces (rx) / guest
 * consumes, with u32 counter wrap-around. */
static void test_ring(void)
{
    struct czpv_net_ring r;
    size_t slots = 8, ssz = 256;
    uint8_t *mem = calloc(slots, ssz);
    for (int pass = 0; pass < 2; pass++) {
        memset(&r, 0, sizeof(r));
        r.slots = (uint32_t)slots;
        r.slot_size = (uint32_t)ssz;
        r.head = r.tail = pass ? 0xfffffffcu : 0;     /* wrap-around on pass 1 */
        uint8_t frame[300], out[300];
        uint32_t seq_put = 0, seq_get = 0;
        for (int round = 0; round < 1000; round++) {
            int nput = rand() % 10;
            for (int i = 0; i < nput; i++) {
                size_t len = 1 + (size_t)(seq_put * 37 % 252);
                memset(frame, (int)(seq_put & 0xff), len);
                int e = pvr_put((volatile struct czpv_net_ring *)&r, mem, frame, len);
                if ((uint32_t)(r.head - r.tail) > slots) CHECK(0);
                if (e == 0)
                    seq_put++;
                else
                    CHECK(e == -1 && r.head - r.tail == slots);
            }
            int nget = rand() % 10;
            for (int i = 0; i < nget; i++) {
                size_t len;
                const volatile uint8_t *f = pvr_peek((volatile struct czpv_net_ring *)&r, mem, &len);
                if (!f) {
                    CHECK(seq_get == seq_put);
                    break;
                }
                size_t want = 1 + (size_t)(seq_get * 37 % 252);
                CHECK(len == want);
                memcpy(out, (const void *)f, len);
                CHECK(out[0] == (seq_get & 0xff) && out[len - 1] == (seq_get & 0xff));
                pvr_pop((volatile struct czpv_net_ring *)&r);
                seq_get++;
            }
        }
        CHECK(seq_put > 1000);
    }
    /* too big for a slot, bogus length from a broken producer, ABI defaults */
    memset(&r, 0, sizeof(r));
    r.slots = 8;
    r.slot_size = 256;
    uint8_t big[300] = { 0 };
    CHECK(pvr_put((volatile struct czpv_net_ring *)&r, mem, big, 253) == -2);
    CHECK(pvr_put((volatile struct czpv_net_ring *)&r, mem, big, 252) == 0);
    mem[0] = 0xff; mem[1] = 0xff;                       /* corrupt the length */
    size_t len = 1;
    CHECK(pvr_peek((volatile struct czpv_net_ring *)&r, mem, &len) != NULL && len == 0);
    memset(&r, 0, sizeof(r));
    CHECK(pvr_slots((volatile struct czpv_net_ring *)&r) == CZPV_NET_SLOTS);
    CHECK(pvr_slot_size((volatile struct czpv_net_ring *)&r) == CZPV_NET_SLOT_SIZE);
    free(mem);
}

int main(void)
{
    test_ip();
    test_url();
    test_http();
    test_ring();
    printf("net host tests: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
