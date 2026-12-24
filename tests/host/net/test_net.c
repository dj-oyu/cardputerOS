/* Host unit tests for the portable parts of net/core:
 * IP/URL/HTTP helpers (net_util.c), addresses of both families (net_addr.c) and the PV NIC frame rings (pv_netring.h). */
#define PVR_BARRIER() __sync_synchronize()
#include "net_util.h"
#include "net_addr.h"
#include <cz/crypto.h>
#include <arpa/inet.h>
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

/* ---- IPv6 ------------------------------------------------------------------ */
int net_zone_index(const char *n) { return !strcmp(n, "wlan0") ? 2 : !strcmp(n, "3") ? 3 : 0; }
const char *net_zone_name(int z) { return z == 2 ? "wlan0" : NULL; }

static cz_ipaddr_t A(const char *s)
{
    cz_ipaddr_t a;
    int r = cz_ipaddr_from_str(s, &a);
    if (r)
        printf("cannot parse %s\n", s);
    CHECK(r == 0);
    return a;
}

static bool long_group(const char *s)
{
    for (int n = 0; *s; s++) {
        n = *s == ':' ? 0 : n + 1;
        if (n > 4)
            return true;
    }
    return false;
}

static void test_ip6_text(void)
{
    static const struct { const char *in, *out; } v[] = {
        { "::", "::" }, { "::1", "::1" }, { "1::", "1::" }, { "2001:DB8::1", "2001:db8::1" },
        { "2001:db8:0:0:1:0:0:1", "2001:db8::1:0:0:1" },             /* the first of equal runs */
        { "2001:0:0:1:0:0:0:1", "2001:0:0:1::1" },                   /* the longest run */
        { "2001:db8:0:1:1:1:1:1", "2001:db8:0:1:1:1:1:1" },          /* one group is not shortened */
        { "0001:0002:0003:0004:0005:0006:0007:0008", "1:2:3:4:5:6:7:8" },
        { "1:2:3:4:5:6:7::", "1:2:3:4:5:6:7:0" }, { "::2:3:4:5:6:7:8", "0:2:3:4:5:6:7:8" },
        { "::ffff:192.0.2.1", "::ffff:192.0.2.1" }, { "64:ff9b::192.0.2.33", "64:ff9b::c000:221" },
        { "[2001:db8::5]", "2001:db8::5" }, { "fe80::1%wlan0", "fe80::1%wlan0" },
        { "[fe80::1%wlan0]", "fe80::1%wlan0" }, { "fe80::1%3", "fe80::1" }, { "10.0.2.15", "10.0.2.15" },
        { "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff" },
    };
    char s[CZ_IPADDR_STRLEN];
    for (size_t i = 0; i < sizeof(v) / sizeof(*v); i++) {
        cz_ipaddr_t a = A(v[i].in);
        cz_ipaddr_to_str(&a, s);
        if (strcmp(s, v[i].out))
            printf("%s -> %s, want %s\n", v[i].in, s, v[i].out);
        CHECK(!strcmp(s, v[i].out));
    }
    static const char *const bad[] = {
        "", ":", ":::", "1", "1:2", "1:2:3:4:5:6:7", "1:2:3:4:5:6:7:8:9", "1::2::3", "12345::", "g::1", "1:", ":1",
        "1:2:3:4:5:6:7:8::", "::1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7:", "::1 ", "[::1", "::1]", "[]", "[", "fe80::1%",
        "fe80::1%eth9", "fe80::1%averyveryverylongname", "::1.2.3", "::1.2.3.4.5", "::256.1.1.1", "1:2:3:4:5:6:7:1.2.3.4",
        "1.2.3.4::", "::1.2.3.4:5", "example.com", "%wlan0",
    };
    cz_ipaddr_t a;
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        if (cz_ipaddr_from_str(bad[i], &a) != -CZ_EINVAL)
            printf("accepted '%s'\n", bad[i]);
        CHECK(cz_ipaddr_from_str(bad[i], &a) == -CZ_EINVAL);
    }
    /* against the host's inet_ntop / inet_pton: random addresses with many zeros, mutated text */
    unsigned rnd = 1;
    for (int i = 0; i < 200000; i++) {
        u8 b[16], c[16];
        char h[INET6_ADDRSTRLEN], o[46];
        rnd = rnd * 1103515245u + 12345u;
        unsigned mask = rnd >> 8;
        for (int k = 0; k < 16; k++) {
            rnd = rnd * 1103515245u + 12345u;
            b[k] = mask >> (k / 2) & 1 ? (u8)(rnd >> 16) : 0;
        }
        net_ip6_format(b, o);
        inet_ntop(AF_INET6, b, h, sizeof(h));
        bool v4ish = !memcmp(b, "\0\0\0\0\0\0\0\0\0\0", 10);         /* printed with dots by inet_ntop */
        if (!v4ish && strcmp(o, h))
            printf("%s vs %s\n", o, h);
        CHECK(v4ish || !strcmp(o, h));
        CHECK(net_ip6_parse(o, strlen(o), c) == 0 && !memcmp(b, c, 16));
        size_t l = strlen(o);
        o[(rnd >> 5) % l] = "0123456789abcdef:::."[(rnd >> 12) % 20];
        int want = inet_pton(AF_INET6, o, b);
        char *exact = malloc(l);                /* no terminator: the length counts */
        memcpy(exact, o, l);
        int got = net_ip6_parse(exact, l, c);
        free(exact);
        if (strchr(o, '.') || long_group(o))
            continue;                           /* the host takes more leading zeros than RFC 4291 */
        if ((want == 1) != (got == 0))
            printf("'%s': inet_pton %d, ours %d\n", o, want, got);
        CHECK((want == 1) == (got == 0) && (got || !memcmp(b, c, 16)));
    }
    cz_ipaddr_t x = A("fe80::1%wlan0"), y = A("fe80::1"), z = A("fe80::1%3");
    CHECK(cz_ipaddr_eq(&x, &y) && !cz_ipaddr_eq(&x, &z));
    x = A("1.2.3.4");
    CHECK(!cz_ipaddr_eq(&x, &y) && x.family == 4);
}

static void test_hostport(void)
{
    static const struct { const char *in, *host; int port; } v[] = {
        { "example.com", "example.com", 0 }, { "example.com:8080", "example.com", 8080 },
        { "10.0.0.1:22", "10.0.0.1", 22 }, { "::1", "::1", 0 }, { "[::1]", "::1", 0 },
        { "[2001:db8::1]:2222", "2001:db8::1", 2222 }, { "[fe80::1%wlan0]:22", "fe80::1%wlan0", 22 },
        { "2001:db8::1", "2001:db8::1", 0 },
        { "", NULL, 0 }, { ":80", NULL, 0 }, { "h:", NULL, 0 }, { "h:0", NULL, 0 }, { "h:65536", NULL, 0 },
        { "h:8x", NULL, 0 }, { "h:000080", NULL, 0 }, { "[::1", NULL, 0 }, { "[::1]x", NULL, 0 }, { "[]:1", NULL, 0 },
        { "a-name-that-is-longer-than-the-buffer-of-the-test", NULL, 0 },
    };
    for (size_t i = 0; i < sizeof(v) / sizeof(*v); i++) {
        char h[32];
        u16 p = 0;
        int r = cz_split_hostport(v[i].in, h, sizeof(h), &p);
        CHECK(v[i].host ? r == 0 && !strcmp(h, v[i].host) && p == v[i].port : r == -CZ_EINVAL);
    }
    net_url_t u;
    CHECK(net_parse_url("http://[2001:db8::1]:8080/x", &u) == 0 && !strcmp(u.host, "2001:db8::1") && u.port == 8080 &&
          !strcmp(u.path, "/x"));
    CHECK(net_parse_url("http://[::1]", &u) == 0 && !strcmp(u.host, "::1") && u.port == 80);
    CHECK(net_parse_url("http://[::1/x", &u) == -CZ_EINVAL);
    CHECK(net_parse_url("http://[::1]x", &u) == -CZ_EINVAL);
}

static void order(const net_srcs_t *s, const char *a, const char *b, const char *first)
{
    cz_ipaddr_t l[2] = { A(a), A(b) }, w = A(first);
    net_addr_order(l, 2, s);
    if (!cz_ipaddr_eq(&l[0], &w))
        printf("%s / %s: %s is not first\n", a, b, first);
    CHECK(cz_ipaddr_eq(&l[0], &w));
    cz_ipaddr_t m[2] = { A(b), A(a) };
    net_addr_order(m, 2, s);
    CHECK(cz_ipaddr_eq(&m[0], &w));
}

static void test_order(void)
{
    static const struct { const char *a; net_class_t c; } v[] = {
        { "1.2.3.4", NET_C_V4 }, { "::1", NET_C_LOOP6 }, { "fe80::1", NET_C_LINK6 }, { "febf::1", NET_C_LINK6 },
        { "fec0::1", NET_C_LEGACY6 }, { "fc00::1", NET_C_ULA6 }, { "fdff::1", NET_C_ULA6 }, { "ff02::1", NET_C_MCAST6 },
        { "2001:db8::1", NET_C_GLOBAL6 }, { "2001::1", NET_C_LEGACY6 }, { "2002::1", NET_C_LEGACY6 },
        { "::ffff:1.2.3.4", NET_C_LEGACY6 }, { "::", NET_C_LEGACY6 }, { "2606:4700::1", NET_C_GLOBAL6 },
    };
    for (size_t i = 0; i < sizeof(v) / sizeof(*v); i++) {
        cz_ipaddr_t a = A(v[i].a);
        CHECK(net_addr_class(&a) == v[i].c);
    }
    const char *g = "2001:db8::1", *u = "fd00::1", *l = "fe80::1", *f = "192.0.2.1", *t = "2002::1";
    net_srcs_t dual = { .v4 = true, .link6 = true, .global6 = true };
    order(&dual, g, f, g);
    order(&dual, l, f, l);
    order(&dual, u, f, f);              /* another site's */
    order(&dual, t, f, f);
    net_srcs_t bad = dual;
    bad.v6_bad = true;
    order(&bad, g, f, f);
    order(&bad, l, f, l);               /* the local link has nothing to do with it */
    net_srcs_t ula = { .v4 = true, .link6 = true, .ula6 = true };
    order(&ula, g, f, f);               /* a ULA does not reach the internet */
    order(&ula, u, f, u);
    net_srcs_t v4 = { .v4 = true, .link6 = true };
    order(&v4, g, f, f);
    net_srcs_t v6 = { .link6 = true, .global6 = true };
    order(&v6, g, f, g);
    order(&v6, t, f, t);
    net_srcs_t v6b = v6;
    v6b.v6_bad = true;
    order(&v6b, g, f, g);               /* the only way out all the same */
}

static void test_he(void)
{
    net_he_t he;
    int w;
    net_he_init(&he, 2);                                /* the first is silent */
    CHECK(net_he_step(&he, 1000, &w) == NET_HE_START && he.started == 1);
    CHECK(net_he_step(&he, 1000, &w) == NET_HE_WAIT && w == NET_HE_DELAY_MS);
    CHECK(net_he_step(&he, 1100, &w) == NET_HE_WAIT && w == NET_HE_DELAY_MS - 100);
    CHECK(net_he_step(&he, 1250, &w) == NET_HE_START && he.started == 2);
    CHECK(net_he_step(&he, 1250, &w) == NET_HE_WAIT && w == -1);
    he.failed = 1;
    CHECK(net_he_step(&he, 1300, &w) == NET_HE_WAIT && w == -1);
    he.failed = 2;
    CHECK(net_he_step(&he, 1300, &w) == NET_HE_FAILED);
    net_he_init(&he, 2);                                /* the first is refused: no delay */
    CHECK(net_he_step(&he, 5, &w) == NET_HE_START);
    he.failed = 1;
    CHECK(net_he_step(&he, 6, &w) == NET_HE_START && he.started == 2);
    CHECK(net_he_step(&he, 7, &w) == NET_HE_WAIT && w == -1);
    net_he_init(&he, 1);
    CHECK(net_he_step(&he, 5, &w) == NET_HE_START);
    CHECK(net_he_step(&he, 900, &w) == NET_HE_WAIT && w == -1);
    he.failed = 1;
    CHECK(net_he_step(&he, 901, &w) == NET_HE_FAILED);
}

static void test_iid(void)
{
    u8 p[8] = { 0x20, 1, 0xd, 0xb8 }, mac[6] = { 2, 0x43, 0x5a, 0, 0, 1 }, sec[16] = { 7 }, a[8], b[8];
    net_iid_stable(p, mac, 0, sec, a);
    net_iid_stable(p, mac, 0, sec, b);
    CHECK(!memcmp(a, b, 8));                            /* the same network again */
    net_iid_stable(p, mac, 1, sec, b);
    CHECK(memcmp(a, b, 8));                             /* after a duplicate */
    p[7] = 1;
    net_iid_stable(p, mac, 0, sec, b);
    CHECK(memcmp(a, b, 8));                             /* another network */
    p[7] = 0;
    sec[0] = 8;
    net_iid_stable(p, mac, 0, sec, b);
    CHECK(memcmp(a, b, 8));                             /* another device */
    static const u8 e[8] = { 0, 0x43, 0x5a, 0xff, 0xfe, 0, 0, 1 };
    net_iid_eui64(mac, b);
    CHECK(!memcmp(b, e, 8) && memcmp(a, b, 8));
}

int main(void)
{
    test_ip6_text();
    test_hostport();
    test_order();
    test_he();
    test_iid();
    test_ip();
    test_url();
    test_http();
    test_ring();
    printf("net host tests: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
