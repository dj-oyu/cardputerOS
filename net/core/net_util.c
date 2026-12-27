/* Portable helpers (see net_util.h). */
#include "net_util.h"
#include <string.h>

void cz_ip_to_str(u32 ip_be, char out[16])
{
    const u8 *b = (const u8 *)&ip_be;
    char *o = out;
    for (int i = 0; i < 4; i++) {
        unsigned v = b[i];
        if (v >= 100) *o++ = (char)('0' + v / 100);
        if (v >= 10) *o++ = (char)('0' + (v / 10) % 10);
        *o++ = (char)('0' + v % 10);
        if (i < 3) *o++ = '.';
    }
    *o = 0;
}

int cz_ip_from_str(const char *s, u32 *ip_be)
{
    if (!s || !ip_be)
        return -CZ_EINVAL;
    u8 b[4];
    for (int i = 0; i < 4; i++) {
        if (*s < '0' || *s > '9')
            return -CZ_EINVAL;
        unsigned v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (unsigned)(*s++ - '0');
            if (++digits > 3 || v > 255)
                return -CZ_EINVAL;
        }
        b[i] = (u8)v;
        if (i < 3 && *s++ != '.')
            return -CZ_EINVAL;
    }
    if (*s)
        return -CZ_EINVAL;
    memcpy(ip_be, b, 4);
    return 0;
}

static bool prefix_ci(const char *s, const char *p)
{
    for (; *p; s++, p++) {
        char c = *s;
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (c != *p)
            return false;
    }
    return true;
}

int net_parse_url(const char *url, net_url_t *out)
{
    if (!url || !out)
        return -CZ_EINVAL;
    memset(out, 0, sizeof(*out));
    out->port = 80;
    if (prefix_ci(url, "https://"))
        return -CZ_ENOSYS;
    if (prefix_ci(url, "http://"))
        url += 7;
    const char *h = url;
    bool v6 = *h == '[';                /* [2001:db8::1] */
    if (v6)
        h++;
    size_t hl = strcspn(h, v6 ? "]/?#" : ":/?#");
    if (hl == 0 || hl >= sizeof(out->host) || (v6 && h[hl] != ']'))
        return -CZ_EINVAL;
    memcpy(out->host, h, hl);
    out->host[hl] = 0;
    const char *p = h + hl + v6;
    if (*p == ':') {
        p++;
        unsigned v = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (unsigned)(*p++ - '0');
            if (++digits > 5 || v > 65535)
                return -CZ_EINVAL;
        }
        if (!digits || v == 0)
            return -CZ_EINVAL;
        out->port = (u16)v;
    }
    if (*p == 0) {
        strcpy(out->path, "/");
    } else if (*p == '/' || *p == '?') {
        size_t pl = strcspn(p, "#");
        if (pl + 2 > sizeof(out->path))
            return -CZ_EINVAL;
        if (*p == '?')
            out->path[0] = '/';
        memcpy(out->path + (*p == '?'), p, pl);
    } else if (*p == '#') {
        strcpy(out->path, "/");
    } else {
        return -CZ_EINVAL;
    }
    return 0;
}

int net_http_status(const char *buf, size_t len)
{
    if (len < 12 || memcmp(buf, "HTTP/1.", 7) != 0 || buf[8] != ' ')
        return -1;
    int code = 0;
    for (int i = 9; i < 12; i++) {
        if (buf[i] < '0' || buf[i] > '9')
            return -1;
        code = code * 10 + (buf[i] - '0');
    }
    if (len > 12 && buf[12] != ' ' && buf[12] != '\r' && buf[12] != '\n')
        return -1;
    return code;
}

long net_http_header_end(const char *buf, size_t len)
{
    for (size_t i = 0; i + 3 < len; i++)
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n')
            return (long)(i + 4);
    return -1;
}
