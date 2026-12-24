/* IP addresses of both families (see net_addr.h and include/cz/net.h). */
#include "net_addr.h"
#include "net_util.h"
#include <cz/crypto.h>
#include <string.h>

/* ---- text ----------------------------------------------------------------- */
static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

int net_ip6_parse(const char *s, size_t len, u8 out[16])
{
    u8 b[16];
    int n = 0, gap = -1;                /* bytes written, position of "::" */
    size_t i = 0;
    if (len < 2)
        return -CZ_EINVAL;
    if (s[0] == ':') {
        if (s[1] != ':')
            return -CZ_EINVAL;
        gap = 0;
        i = 2;
    }
    while (i < len) {
        size_t start = i;
        unsigned v = 0;
        int digits = 0;
        while (i < len && hexval(s[i]) >= 0) {
            v = v << 4 | (unsigned)hexval(s[i++]);
            if (++digits > 4)
                return -CZ_EINVAL;
        }
        if (i < len && s[i] == '.') {               /* IPv4 in the last 32 bits */
            char q[16];
            u32 v4;
            if (len - start >= sizeof(q) || n > 12)
                return -CZ_EINVAL;
            memcpy(q, s + start, len - start);
            q[len - start] = 0;
            if (cz_ip_from_str(q, &v4) < 0)
                return -CZ_EINVAL;
            memcpy(b + n, &v4, 4);
            n += 4;
            break;
        }
        if (!digits || n > 14)
            return -CZ_EINVAL;
        b[n++] = (u8)(v >> 8);
        b[n++] = (u8)v;
        if (i == len)
            break;
        if (s[i++] != ':' || i == len)              /* a single ':' at the end */
            return -CZ_EINVAL;
        if (s[i] == ':') {
            if (gap >= 0)
                return -CZ_EINVAL;
            gap = n;
            i++;
        }
    }
    if (gap < 0 ? n != 16 : n > 14)
        return -CZ_EINVAL;
    memset(out, 0, 16);
    if (gap < 0) {
        memcpy(out, b, 16);
    } else {
        memcpy(out, b, (size_t)gap);
        memcpy(out + 16 - (n - gap), b + gap, (size_t)(n - gap));
    }
    return 0;
}

static const u8 mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };

void net_ip6_format(const u8 a[16], char out[46])
{
    if (!memcmp(a, mapped, 12)) {
        u32 v4;
        memcpy(&v4, a + 12, 4);
        memcpy(out, "::ffff:", 7);
        cz_ip_to_str(v4, out + 7);
        return;
    }
    u16 g[8];
    for (int i = 0; i < 8; i++)
        g[i] = (u16)(a[2 * i] << 8 | a[2 * i + 1]);
    int best = -1, blen = 1;                        /* one zero group is not shortened */
    for (int i = 0; i < 8; i++) {
        int j = i;
        while (j < 8 && !g[j])
            j++;
        if (j - i > blen) {
            best = i;
            blen = j - i;
        }
        if (j > i)
            i = j - 1;
    }
    char *o = out;
    for (int i = 0; i < 8; i++) {
        if (i == best) {
            *o++ = ':';
            *o++ = ':';
            i += blen - 1;
            continue;
        }
        if (i && o[-1] != ':')
            *o++ = ':';
        bool lead = true;
        for (int sh = 12; sh >= 0; sh -= 4) {
            unsigned d = g[i] >> sh & 15;
            if (d || !lead || !sh) {
                *o++ = "0123456789abcdef"[d];
                lead = false;
            }
        }
    }
    *o = 0;
}

char *cz_ipaddr_to_str(const cz_ipaddr_t *a, char out[CZ_IPADDR_STRLEN])
{
    if (a->family == 4) {
        cz_ip_to_str(a->v4, out);
    } else if (a->family == 6) {
        net_ip6_format(a->v6, out);
        const char *z = a->zone ? net_zone_name(a->zone) : NULL;
        if (z) {
            size_t n = strlen(out), zn = strlen(z);
            if (n + 1 + zn < CZ_IPADDR_STRLEN) {
                out[n] = '%';
                memcpy(out + n + 1, z, zn + 1);
            }
        }
    } else {
        strcpy(out, "none");
    }
    return out;
}

int cz_ipaddr_from_str(const char *s, cz_ipaddr_t *out)
{
    if (!s || !out)
        return -CZ_EINVAL;
    memset(out, 0, sizeof(*out));
    u32 v4;
    if (cz_ip_from_str(s, &v4) == 0) {
        *out = cz_ipaddr_v4(v4);
        return 0;
    }
    size_t len = strlen(s);
    if (*s == '[') {
        if (len < 2 || s[len - 1] != ']')
            return -CZ_EINVAL;
        s++;
        len -= 2;
    }
    const char *pct = memchr(s, '%', len);
    size_t alen = pct ? (size_t)(pct - s) : len;
    u8 a[16];
    if (net_ip6_parse(s, alen, a) < 0)
        return -CZ_EINVAL;
    if (pct) {
        char z[16];
        size_t zl = len - alen - 1;
        if (!zl || zl >= sizeof(z))
            return -CZ_EINVAL;
        memcpy(z, pct + 1, zl);
        z[zl] = 0;
        int idx = net_zone_index(z);
        if (idx <= 0 || idx > 255)
            return -CZ_EINVAL;
        out->zone = (u8)idx;
    }
    out->family = 6;
    memcpy(out->v6, a, 16);
    return 0;
}

bool cz_ipaddr_eq(const cz_ipaddr_t *a, const cz_ipaddr_t *b)
{
    if (a->family != b->family)
        return false;
    if (a->family == 4)
        return a->v4 == b->v4;
    return a->family != 6 || (!memcmp(a->v6, b->v6, 16) && (a->zone == b->zone || !a->zone || !b->zone));
}

cz_ipaddr_t cz_ipaddr_v4(u32 ip_be)
{
    cz_ipaddr_t a;
    memset(&a, 0, sizeof(a));
    a.family = 4;
    a.v4 = ip_be;
    return a;
}

int cz_split_hostport(const char *s, char *host, size_t hostlen, u16 *port)
{
    if (!s || !host || !hostlen)
        return -CZ_EINVAL;
    const char *h = s, *end, *p = NULL;
    if (*s == '[') {
        h = s + 1;
        end = strchr(h, ']');
        if (!end || (end[1] && end[1] != ':'))
            return -CZ_EINVAL;
        if (end[1])
            p = end + 2;
    } else {
        const char *c = strchr(s, ':');
        end = s + strlen(s);
        if (c && !strchr(c + 1, ':')) {             /* two colons: an IPv6 literal */
            end = c;
            p = c + 1;
        }
    }
    size_t n = (size_t)(end - h);
    if (!n || n >= hostlen)
        return -CZ_EINVAL;
    if (p) {
        unsigned v = 0;
        int digits = 0;
        for (; *p >= '0' && *p <= '9'; p++) {
            v = v * 10 + (unsigned)(*p - '0');
            if (++digits > 5)
                return -CZ_EINVAL;
        }
        if (*p || !v || v > 65535)
            return -CZ_EINVAL;
        if (port)
            *port = (u16)v;
    }
    memmove(host, h, n);
    host[n] = 0;
    return 0;
}

/* ---- order --------------------------------------------------------------- */
net_class_t net_addr_class(const cz_ipaddr_t *a)
{
    if (a->family == 4)
        return NET_C_V4;
    if (a->family != 6)
        return NET_C_NONE;
    const u8 *b = a->v6;
    static const u8 loop[16] = { [15] = 1 };
    if (!memcmp(b, loop, 16))
        return NET_C_LOOP6;
    if (b[0] == 0xff)
        return NET_C_MCAST6;
    if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80)
        return NET_C_LINK6;
    if ((b[0] & 0xfe) == 0xfc)
        return NET_C_ULA6;
    if ((b[0] == 0xfe && (b[1] & 0xc0) == 0xc0) || (b[0] == 0x20 && b[1] == 0x02) ||
        (b[0] == 0x20 && b[1] == 0x01 && !b[2] && !b[3]) || !(b[0] | b[1] | b[2] | b[3]))
        return NET_C_LEGACY6;
    return NET_C_GLOBAL6;
}

static int rank(const cz_ipaddr_t *a, const net_srcs_t *s)
{
    switch (net_addr_class(a)) {
    case NET_C_V4:
        return s->v4 ? 30 : 50;
    case NET_C_LOOP6:
        return 10;
    case NET_C_LINK6:
        return s->link6 ? 10 : 60;
    case NET_C_ULA6:                    /* reachable inside the site only */
        return s->ula6 ? 20 : s->global6 ? 40 : 60;
    case NET_C_GLOBAL6:
        return s->global6 ? (s->v6_bad ? 35 : 20) : s->ula6 ? 40 : 60;
    case NET_C_LEGACY6:
        return s->global6 || s->ula6 ? 45 : 60;
    default:
        return 70;
    }
}

void net_addr_order(cz_ipaddr_t *a, int n, const net_srcs_t *src)
{
    for (int i = 1; i < n; i++) {
        cz_ipaddr_t t = a[i];
        int r = rank(&t, src), j = i;
        while (j > 0 && rank(&a[j - 1], src) > r) {
            a[j] = a[j - 1];
            j--;
        }
        a[j] = t;
    }
}

/* ---- connection attempts ------------------------------------------------- */
void net_he_init(net_he_t *he, int n)
{
    memset(he, 0, sizeof(*he));
    he->n = n;
}

int net_he_step(net_he_t *he, u64 now_ms, int *wait_ms)
{
    *wait_ms = -1;
    if (he->started == he->n)
        return he->failed == he->n ? NET_HE_FAILED : NET_HE_WAIT;
    if (he->failed < he->started && now_ms < he->next_ms) {
        *wait_ms = (int)(he->next_ms - now_ms);
        return NET_HE_WAIT;
    }
    he->started++;
    he->next_ms = now_ms + NET_HE_DELAY_MS;
    return NET_HE_START;
}

/* ---- interface identifiers -------------------------------------------------- */
void net_iid_stable(const u8 prefix[8], const u8 mac[6], u32 dad, const u8 secret[16], u8 iid[8])
{
    for (;;) {
        u8 m[8 + 6 + 4], h[32];
        memcpy(m, prefix, 8);
        memcpy(m + 8, mac, 6);
        for (int i = 0; i < 4; i++)
            m[14 + i] = (u8)(dad >> (8 * i));
        cz_hmac_sha256(secret, 16, m, sizeof(m), h);
        memcpy(iid, h, 8);
        /* reserved identifiers (RFC 5453): zero (the routers' anycast address),
         * 0200:5eff:fe00:0-ffff:ffff and fdff:ffff:ffff:ff80-ffff */
        static const u8 zero[8], ether[5] = { 0x02, 0x00, 0x5e, 0xff, 0xfe },
                        any[7] = { 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
        if (memcmp(iid, zero, 8) && memcmp(iid, ether, 5) && !(!memcmp(iid, any, 7) && iid[7] >= 0x80))
            return;
        dad += 0x10000;
    }
}

void net_iid_eui64(const u8 mac[6], u8 iid[8])
{
    iid[0] = mac[0] ^ 2;
    iid[1] = mac[1];
    iid[2] = mac[2];
    iid[3] = 0xff;
    iid[4] = 0xfe;
    iid[5] = mac[3];
    iid[6] = mac[4];
    iid[7] = mac[5];
}
