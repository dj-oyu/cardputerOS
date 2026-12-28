/* See gitpack.h.  Formats: Documentation/gitformat-pack in Git's manual. */
#include "gitpack.h"
#include "inflate.h"
#include <cz/crypto.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define CACHE_BYTES (16u << 20)
#define OBJECT_MAX  (32u << 20)     /* larger ones are left unresolved */
#define DEPTH_MAX   4096            /* git's own limit for --depth is 4095 */

static const char *const names[] = { "", "commit", "tree", "blob", "tag" };

void gitpack_hex(const u8 id[20], char text[41])
{
    for (int i = 0; i < 20; i++) {
        text[2 * i] = "0123456789abcdef"[id[i] >> 4];
        text[2 * i + 1] = "0123456789abcdef"[id[i] & 15];
    }
    text[40] = 0;
}

bool gitpack_unhex(const char *text, u8 id[20])
{
    for (int i = 0; i < 40; i++) {
        char c = text[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0)
            return false;
        id[i / 2] = (u8)(i & 1 ? id[i / 2] | v : v << 4);
    }
    return true;
}

static void hash_header(cz_sha1_ctx *c, int type, size_t len)
{
    char h[32];
    int n = snprintf(h, sizeof h, "%s %lu", names[type], (unsigned long)len);
    cz_sha1_init(c);
    cz_sha1_update(c, h, (size_t)n + 1);
}

void gitpack_id(int type, const void *data, size_t len, u8 id[20])
{
    cz_sha1_ctx c;
    hash_header(&c, type, len);
    if (len)
        cz_sha1_update(&c, data, len);
    cz_sha1_final(&c, id);
}

/* ---- inflating one entry ---------------------------------------------------- */
typedef struct {
    const u8 *in;
    size_t left;
    u8 *out;                    /* NULL: only count (and hash) */
    size_t size, got;
    cz_sha1_ctx *sha;
} stream_t;

static ssize_t stream_rd(void *arg, u8 *buf, size_t n)
{
    stream_t *s = arg;
    n = CZ_MIN(n, s->left);
    memcpy(buf, s->in, n);
    s->in += n;
    s->left -= n;
    return (ssize_t)n;
}

static int stream_wr(void *arg, const u8 *p, size_t n)
{
    stream_t *s = arg;
    if (n > s->size - s->got)
        return -CZ_EPROTO;
    if (s->out)
        memcpy(s->out + s->got, p, n);
    if (s->sha)
        cz_sha1_update(s->sha, p, n);
    s->got += n;
    return 0;
}

/* end: offset behind the compressed data */
static int unpack(gitpack_t *p, const gitpack_obj_t *o, u8 *out, cz_sha1_ctx *sha, size_t *end)
{
    stream_t s = { .in = p->data + o->off, .left = p->len - 20 - o->off, .out = out, .size = o->size, .sha = sha };
    inflate_io_t io = { stream_rd, stream_wr, &s };
    size_t unused;
    const char *why;
    int r = inflate_zlib_prefix(&io, &unused, &why);
    if (r < 0 || s.got != o->size) {
        p->why = r == -CZ_ENOMEM ? "out of memory" : why ? why : "wrong object size in pack";
        return -1;
    }
    if (end)
        *end = p->len - 20 - s.left - unused;
    return 0;
}

/* ---- deltas -------------------------------------------------------------------- */
static bool varint(const u8 **d, const u8 *end, u32 *v)
{
    u64 x = 0;
    for (int shift = 0; *d < end && shift < 35; shift += 7) {
        u8 b = *(*d)++;
        x |= (u64)(b & 127) << shift;
        if (!(b & 128)) {
            *v = (u32)x;
            return x <= OBJECT_MAX;
        }
    }
    return false;
}

static u8 *patch(const u8 *base, u32 blen, const u8 *d, u32 dlen, u32 *out_len)
{
    const u8 *end = d + dlen;
    u32 from, to, at = 0;
    if (!varint(&d, end, &from) || !varint(&d, end, &to) || from != blen)
        return NULL;
    u8 *out = malloc((size_t)to + 1);
    if (!out)
        return NULL;
    while (d < end) {
        u8 op = *d++;
        if (op & 128) {
            u32 off = 0, n = 0;
            for (int i = 0; i < 7; i++) {
                if (!(op >> i & 1))
                    continue;
                if (d == end)
                    goto bad;
                if (i < 4) off |= (u32)*d++ << (8 * i);
                else n |= (u32)*d++ << (8 * (i - 4));
            }
            if (!n)
                n = 0x10000;
            if (off > blen || n > blen - off || n > to - at)
                goto bad;
            memcpy(out + at, base + off, n);
            at += n;
        } else {
            if (!op || op > end - d || op > to - at)
                goto bad;
            memcpy(out + at, d, op);
            d += op;
            at += op;
        }
    }
    if (at == to) {
        *out_len = to;
        return out;
    }
bad:
    free(out);
    return NULL;
}

/* ---- contents ------------------------------------------------------------------- */
static int cache_find(gitpack_t *p, int idx)
{
    for (int i = 0; i < GITPACK_CACHE; i++)
        if (p->cache[i].buf && p->cache[i].idx == idx) {
            p->cache[i].used = ++p->clock;
            return i;
        }
    return -1;
}

static void cache_drop(gitpack_t *p, int i)
{
    p->cached -= p->cache[i].len;
    free(p->cache[i].buf);
    p->cache[i].buf = NULL;
    p->cache[i].len = 0;
}

/* Takes buf; it is the newest entry, so it survives until the next call. */
static void cache_put(gitpack_t *p, int idx, u8 *buf, u32 len)
{
    for (;;) {
        int slot = -1, oldest = -1;
        for (int i = 0; i < GITPACK_CACHE; i++) {
            if (!p->cache[i].buf) slot = i;
            else if (oldest < 0 || p->cache[i].used < p->cache[oldest].used) oldest = i;
        }
        if (slot >= 0 && (oldest < 0 || p->cached + len <= CACHE_BYTES)) {
            p->cache[slot].idx = idx;
            p->cache[slot].buf = buf;
            p->cache[slot].len = len;
            p->cache[slot].used = ++p->clock;
            p->cached += len;
            return;
        }
        cache_drop(p, oldest);
    }
}

const u8 *gitpack_read(gitpack_t *p, int idx, u32 *len)
{
    int hit = cache_find(p, idx);
    if (hit >= 0) {
        *len = p->cache[hit].len;
        return p->cache[hit].buf;
    }
    /* down to something that is there, then the deltas in reverse */
    int depth = 0, cap = 16, at = idx, *chain = malloc((size_t)cap * sizeof *chain);
    const u8 *base = NULL;
    u32 blen = 0;
    p->why = "out of memory";
    while (chain) {
        hit = cache_find(p, at);
        if (hit >= 0) {
            base = p->cache[hit].buf;
            blen = p->cache[hit].len;
            break;
        }
        const gitpack_obj_t *o = &p->obj[at];
        if (o->size > OBJECT_MAX) {
            p->why = "object too large";
            break;
        }
        if (o->kind <= GIT_TAG) {
            u8 *buf = malloc((size_t)o->size + 1);
            if (!buf || unpack(p, o, buf, NULL, NULL)) {
                free(buf);
                break;
            }
            blen = o->size;
            cache_put(p, at, buf, blen);
            base = buf;
            break;
        }
        if (o->base < 0 || depth >= DEPTH_MAX) {
            p->why = "delta without its base";
            break;
        }
        if (depth == cap) {
            int *more = realloc(chain, (size_t)(cap *= 2) * sizeof *chain);
            if (!more)
                break;
            chain = more;
        }
        chain[depth++] = at;
        at = o->base;
    }
    while (base && depth--) {
        const gitpack_obj_t *o = &p->obj[chain[depth]];
        u8 *delta = malloc((size_t)o->size + 1), *out = NULL;
        u32 n = 0;
        if (delta && !unpack(p, o, delta, NULL, NULL)) {
            out = patch(base, blen, delta, o->size, &n);
            if (!out)
                p->why = "bad delta in pack";
        }
        free(delta);
        if (out)
            cache_put(p, chain[depth], out, n);
        base = out;
        blen = n;
    }
    free(chain);
    *len = blen;
    return base;
}

/* ---- index -------------------------------------------------------------------------- */
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

static int fail(gitpack_t *p, const char *why)
{
    if (why)
        p->why = why;
    why = p->why;
    gitpack_close(p);
    p->why = why;
    return -1;
}

/* Heap sort of indices: no recursion and no global for the comparison. */
static void sift(const gitpack_t *p, u32 i, u32 n)
{
    for (;;) {
        u32 c = 2 * i + 1;
        if (c >= n)
            return;
        if (c + 1 < n && memcmp(p->obj[p->sorted[c]].id, p->obj[p->sorted[c + 1]].id, 20) < 0)
            c++;
        if (memcmp(p->obj[p->sorted[i]].id, p->obj[p->sorted[c]].id, 20) >= 0)
            return;
        u32 t = p->sorted[i];
        p->sorted[i] = p->sorted[c];
        p->sorted[c] = t;
        i = c;
    }
}

static void sort(gitpack_t *p)
{
    for (u32 i = 0; i < p->count; i++)
        p->sorted[i] = i;
    for (u32 i = p->count / 2; i--;)
        sift(p, i, p->count);
    for (u32 n = p->count; n > 1; n--) {
        u32 t = p->sorted[0];
        p->sorted[0] = p->sorted[n - 1];
        p->sorted[n - 1] = t;
        sift(p, 0, n - 1);
    }
}

int gitpack_find(const gitpack_t *p, const u8 id[20])
{
    u32 lo = 0, hi = p->count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        int c = memcmp(p->obj[p->sorted[mid]].id, id, 20);
        if (!c)
            return p->obj[p->sorted[mid]].type ? (int)p->sorted[mid] : -1;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

/* An entry that starts at offset at (entries are in the order of their offsets). */
static int by_offset(const gitpack_t *p, const u32 *starts, u32 n, size_t at)
{
    (void)p;
    u32 lo = 0, hi = n;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (starts[mid] == at)
            return (int)mid;
        if (starts[mid] < at) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

int gitpack_open(gitpack_t *p, const u8 *data, size_t len)
{
    memset(p, 0, sizeof *p);
    p->data = data;
    p->len = len;
    if (len < 32 || memcmp(data, "PACK", 4) || (be32(data + 4) != 2 && be32(data + 4) != 3))
        return fail(p, "not a Git pack");
    u8 sum[20];
    cz_sha1(data, len - 20, sum);
    if (memcmp(sum, data + len - 20, 20))
        return fail(p, "pack checksum mismatch (transfer cut off?)");
    u32 n = be32(data + 8);
    if (n > (len - 32) / 9)                 /* a header byte and the smallest zlib stream */
        return fail(p, "bad object count in pack");
    p->obj = calloc((size_t)n + 1, sizeof *p->obj);
    p->sorted = malloc(((size_t)n + 1) * sizeof *p->sorted);
    u32 *starts = malloc(((size_t)n + 1) * sizeof *starts);
    if (!p->obj || !p->sorted || !starts) {
        free(starts);
        return fail(p, "out of memory");
    }
    size_t at = 12, end = len - 20;
    for (u32 i = 0; i < n; i++) {
        gitpack_obj_t *o = &p->obj[i];
        const char *why = "damaged pack entry";
        starts[i] = (u32)at;
        o->base = -1;
        size_t q = at;
        if (q >= end)
            goto bad;
        u8 b = data[q++];
        o->kind = b >> 4 & 7;
        u64 size = b & 15;
        for (int shift = 4; b & 128; shift += 7) {
            if (q >= end || shift > 32)
                goto bad;
            b = data[q++];
            size |= (u64)(b & 127) << shift;
        }
        if (size > 0xffffffffu)
            goto bad;
        o->size = (u32)size;
        if (o->kind == 6) {
            u64 back = 0;
            for (int k = 0;; k++) {
                if (q >= end || k > 5)
                    goto bad;
                b = data[q++];
                back = k ? (back + 1) << 7 | (b & 127) : b & 127u;
                if (!(b & 128))
                    break;
            }
            if (!back || back > at || (o->base = by_offset(p, starts, i, at - (size_t)back)) < 0)
                goto bad;
        } else if (o->kind == 7) {
            if (end - q < 20)
                goto bad;
            memcpy(o->ref, data + q, 20);
            q += 20;
        } else if (o->kind < GIT_COMMIT || o->kind > GIT_TAG)
            goto bad;
        o->off = (u32)q;
        cz_sha1_ctx sha;
        bool whole = o->kind <= GIT_TAG;
        if (whole)
            hash_header(&sha, o->kind, o->size);
        why = NULL;
        if (unpack(p, o, NULL, whole ? &sha : NULL, &at))
            goto bad;
        if (whole) {
            cz_sha1_final(&sha, o->id);
            o->type = o->kind;
        }
        p->count++;
        continue;
bad:
        free(starts);
        return fail(p, why);
    }
    free(starts);
    if (at != end)
        return fail(p, "data behind the last pack entry");
    /* Bases by offset come first in the file; bases by name need the names
     * of the others, so go round until nothing new turns up. */
    for (bool again = true; again;) {
        again = false;
        bool wait = false;
        sort(p);
        for (u32 i = 0; i < n; i++) {
            gitpack_obj_t *o = &p->obj[i];
            if (o->type)
                continue;
            if (o->kind == 7 && o->base < 0)
                o->base = gitpack_find(p, o->ref);
            if (o->base < 0 || !p->obj[o->base].type) {
                wait = true;
                continue;
            }
            u32 size;
            const u8 *buf = gitpack_read(p, (int)i, &size);
            if (!buf) {
                if (!strcmp(p->why, "object too large"))
                    continue;           /* the caller treats it as missing */
                return fail(p, NULL);
            }
            o->type = p->obj[o->base].type;
            gitpack_id(o->type, buf, size, o->id);
            again = true;
        }
        if (!wait)
            break;
    }
    sort(p);
    p->why = NULL;
    return 0;
}

void gitpack_close(gitpack_t *p)
{
    for (int i = 0; i < GITPACK_CACHE; i++)
        free(p->cache[i].buf);
    free(p->obj);
    free(p->sorted);
    memset(p, 0, sizeof *p);
}

/* ---- trees ------------------------------------------------------------------------------ */
int gitpack_tree_next(const u8 *data, size_t len, size_t *pos, gitpack_entry_t *e)
{
    size_t i = *pos;
    if (i == len)
        return 0;
    u32 mode = 0;
    int digits = 0;
    while (i < len && data[i] >= '0' && data[i] <= '7' && digits++ < 6)
        mode = mode << 3 | (u32)(data[i++] - '0');
    if (!digits || i >= len || data[i++] != ' ')
        return -1;
    const u8 *nul = memchr(data + i, 0, len - i);
    if (!nul || nul == data + i || memchr(data + i, '/', (size_t)(nul - data) - i))
        return -1;
    size_t after = (size_t)(nul - data) + 1;
    if (len - after < 20)
        return -1;
    e->mode = mode;
    e->name = (const char *)data + i;
    e->id = data + after;
    *pos = after + 20;
    return 1;
}

int gitpack_entry_cmp(const char *a, u32 amode, const char *b, u32 bmode)
{
    while (*a && *a == *b)
        a++, b++;
    int x = *a ? (u8)*a : amode == GIT_M_DIR ? '/' : 0;
    int y = *b ? (u8)*b : bmode == GIT_M_DIR ? '/' : 0;
    return x - y;
}

/* ---- writing ------------------------------------------------------------------------------ */
static void put(gitpack_out_t *o, const void *p, size_t n)
{
    if (o->failed || !n)
        return;
    if (n > o->max - o->len) {
        o->failed = true;
        return;
    }
    if (o->len + n > o->cap) {
        size_t cap = CZ_MAX(o->cap * 2, (size_t)65536);
        cap = CZ_MIN(CZ_MAX(cap, o->len + n), o->max);
        u8 *buf = realloc(o->buf, cap);
        if (!buf) {
            o->failed = true;
            return;
        }
        o->buf = buf;
        o->cap = cap;
    }
    memcpy(o->buf + o->len, p, n);
    o->len += n;
}

void gitpack_begin(gitpack_out_t *o, size_t max)
{
    memset(o, 0, sizeof *o);
    o->max = max;
    put(o, "PACK\0\0\0\2\0\0\0\0", 12);
}

/* Stored deflate blocks, like the bundle export: the uploads are small. */
int gitpack_add(gitpack_out_t *o, int type, const void *data, size_t len)
{
    const u8 *p = data;
    u8 h[16];
    int k = 0;
    size_t n = len;
    h[k++] = (u8)(type << 4 | (n & 15));
    for (n >>= 4; n; n >>= 7) {
        h[k - 1] |= 128;
        h[k++] = n & 127;
    }
    h[k++] = 0x78;
    h[k++] = 1;
    put(o, h, (size_t)k);
    u32 a = 1, b = 0;
    do {
        u32 size = (u32)CZ_MIN(len, (size_t)65535);
        u8 s[5] = { size == len, (u8)size, (u8)(size >> 8), (u8)~size, (u8)(~size >> 8) };
        put(o, s, 5);
        put(o, p, size);
        for (u32 i = 0; i < size;) {
            u32 stop = CZ_MIN(size, i + 5552);
            for (; i < stop; i++) {
                a += p[i];
                b += a;
            }
            a %= 65521;
            b %= 65521;
        }
        if (size)
            p += size;
        len -= size;
    } while (len);
    u8 sum[4] = { (u8)(b >> 8), (u8)b, (u8)(a >> 8), (u8)a };
    put(o, sum, 4);
    o->count++;
    return o->failed ? -1 : 0;
}

int gitpack_end(gitpack_out_t *o)
{
    if (!o->failed)
        for (int i = 0; i < 4; i++)
            o->buf[8 + i] = (u8)(o->count >> (24 - 8 * i));
    u8 sum[20];
    if (!o->failed)
        cz_sha1(o->buf, o->len, sum);
    put(o, sum, 20);
    return o->failed ? -1 : 0;
}
