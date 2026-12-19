/* SSH wire encoding helpers (RFC 4251 section 5). */
#include "ssh_int.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>

void ssh_buf_init(ssh_buf_t *b)
{
    b->p = NULL;
    b->len = b->cap = 0;
    b->err = false;
}

void ssh_buf_free(ssh_buf_t *b)
{
    if (b->p) {
        cz_secure_zero(b->p, b->cap);
        free(b->p);
    }
    ssh_buf_init(b);
}

bool ssh_buf_reserve(ssh_buf_t *b, size_t extra)
{
    if (b->err)
        return false;
    if (b->len + extra <= b->cap)
        return true;
    size_t ncap = b->cap ? b->cap : 256;
    while (ncap < b->len + extra)
        ncap *= 2;
    if (ncap > 4 * SSH_MAX_PACKET) {
        b->err = true;
        return false;
    }
    u8 *np = malloc(ncap);
    if (!np) {
        b->err = true;
        return false;
    }
    if (b->p) {
        memcpy(np, b->p, b->len);
        cz_secure_zero(b->p, b->cap);
        free(b->p);
    }
    b->p = np;
    b->cap = ncap;
    return true;
}

void ssh_put(ssh_buf_t *b, const void *d, size_t n)
{
    if (!ssh_buf_reserve(b, n))
        return;
    if (n)
        memcpy(b->p + b->len, d, n);
    b->len += n;
}

void ssh_put_u8(ssh_buf_t *b, u8 v) { ssh_put(b, &v, 1); }
void ssh_put_bool(ssh_buf_t *b, bool v) { ssh_put_u8(b, v ? 1 : 0); }

void ssh_put_u32(ssh_buf_t *b, u32 v)
{
    u8 t[4];
    ssh_wbe32(t, v);
    ssh_put(b, t, 4);
}

void ssh_put_str(ssh_buf_t *b, const void *d, size_t n)
{
    ssh_put_u32(b, (u32)n);
    ssh_put(b, d, n);
}

void ssh_put_cstr(ssh_buf_t *b, const char *s) { ssh_put_str(b, s, strlen(s)); }

void ssh_put_mpint(ssh_buf_t *b, const u8 *be, size_t n)
{
    while (n && *be == 0) {
        be++;
        n--;
    }
    if (n && (be[0] & 0x80)) {
        ssh_put_u32(b, (u32)n + 1);
        ssh_put_u8(b, 0);
    } else {
        ssh_put_u32(b, (u32)n);
    }
    ssh_put(b, be, n);
}

/* ---- reader ------------------------------------------------------------------ */
u8 ssh_get_u8(ssh_rd_t *r)
{
    if (r->err || r->n < 1) {
        r->err = true;
        return 0;
    }
    u8 v = r->p[0];
    r->p++;
    r->n--;
    return v;
}

bool ssh_get_bool(ssh_rd_t *r) { return ssh_get_u8(r) != 0; }

u32 ssh_get_u32(ssh_rd_t *r)
{
    if (r->err || r->n < 4) {
        r->err = true;
        return 0;
    }
    u32 v = ssh_be32(r->p);
    r->p += 4;
    r->n -= 4;
    return v;
}

const u8 *ssh_get_str(ssh_rd_t *r, size_t *len)
{
    u32 n = ssh_get_u32(r);
    if (r->err || n > r->n) {
        r->err = true;
        *len = 0;
        return (const u8 *)"";
    }
    const u8 *p = r->p;
    r->p += n;
    r->n -= n;
    *len = n;
    return p;
}

bool ssh_get_cstr(ssh_rd_t *r, char *out, size_t outlen)
{
    size_t n;
    const u8 *p = ssh_get_str(r, &n);
    if (r->err || n >= outlen || memchr(p, 0, n)) {
        r->err = true;
        if (outlen)
            out[0] = 0;
        return false;
    }
    memcpy(out, p, n);
    out[n] = 0;
    return true;
}

bool ssh_str_is(const u8 *s, size_t n, const char *lit)
{
    size_t l = strlen(lit);
    return n == l && memcmp(s, lit, l) == 0;
}

bool ssh_namelist_has(const u8 *list, size_t n, const char *name)
{
    size_t i = 0;
    while (i < n) {
        size_t j = i;
        while (j < n && list[j] != ',')
            j++;
        if (ssh_str_is(list + i, j - i, name))
            return true;
        i = j + 1;
    }
    return false;
}

bool ssh_namelist_pick(const u8 *cl, size_t cn, const u8 *sl, size_t sn, char *out, size_t outlen)
{
    size_t i = 0;
    while (i < cn) {
        size_t j = i;
        while (j < cn && cl[j] != ',')
            j++;
        if (j > i && j - i < outlen) {
            memcpy(out, cl + i, j - i);
            out[j - i] = 0;
            if (ssh_namelist_has(sl, sn, out))
                return true;
        }
        i = j + 1;
    }
    if (outlen)
        out[0] = 0;
    return false;
}

/* ---- misc --------------------------------------------------------------------- */
static char g_last_error[160];

void ssh_set_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_last_error, sizeof(g_last_error), fmt, ap);
    va_end(ap);
}

const char *cz_ssh_last_error(void)
{
    return g_last_error;
}

char *ssh_path(char *out, size_t len, const char *name)
{
    snprintf(out, len, "%s/%s", ssh_os_dir(), name);
    return out;
}
