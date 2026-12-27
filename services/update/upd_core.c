/* services/update portable core (see upd_core.h).  Host-tested by
 * tests/host/update/run.sh: keep it free of kernel dependencies.          */
#include "upd_core.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* ---------------------------------------------------------------- helpers */
static void scopy(char *d, size_t n, const char *s)
{
    if (!n)
        return;
    size_t i = 0;
    for (; s && s[i] && i + 1 < n; i++)
        d[i] = s[i];
    d[i] = 0;
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static bool ieq(const char *a, const char *b)
{
    while (*a && *b && lower((u8)*a) == lower((u8)*b))
        a++, b++;
    return *a == 0 && *b == 0;
}

static bool is_hex(int c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

static u32 rd32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u64 rd64(const u8 *p) { return (u64)rd32(p) | (u64)rd32(p + 4) << 32; }
static void wr32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void wr64(u8 *p, u64 v) { wr32(p, (u32)v); wr32(p + 4, (u32)(v >> 32)); }

/* fixed-size NUL padded field -> C string; false if not NUL terminated */
static bool field(const u8 *p, size_t len, char *out, size_t outlen)
{
    size_t n = 0;
    while (n < len && p[n])
        n++;
    if (n == len || n + 1 > outlen)
        return false;
    memcpy(out, p, n);
    out[n] = 0;
    return true;
}

static bool printable(const char *s)
{
    for (; *s; s++)
        if ((u8)*s < 0x20 || (u8)*s == 0x7F)
            return false;
    return true;
}

/* ---------------------------------------------------------------- errors */
const char *czu_strerror(int err)
{
    static const char *const msg[CZU_ERR_MAX] = {
        [0] = "ok",
        [CZU_ERR_SHORT] = "file too short",
        [CZU_ERR_MAGIC] = "not a CardputerOS update package",
        [CZU_ERR_FORMAT] = "unsupported package format",
        [CZU_ERR_HDRSUM] = "package header is corrupt",
        [CZU_ERR_BOARD] = "package is for another device",
        [CZU_ERR_TYPE] = "unknown image type",
        [CZU_ERR_SIZE] = "bad image size",
        [CZU_ERR_TRUNCATED] = "package is incomplete (copy it again)",
        [CZU_ERR_BUILD] = "bad build id",
        [CZU_ERR_HASH] = "checksum mismatch (copy it again)",
        [CZU_ERR_IMAGE] = "image is not a CardputerOS kernel",
        [CZU_ERR_MARKER] = "build id marker missing or different",
    };
    if (err < 0)
        err = -err;
    return (err < CZU_ERR_MAX && msg[err]) ? msg[err] : "unknown error";
}

/* ---------------------------------------------------------------- header */
int czu_parse_header(const u8 *buf, size_t len, czu_header_t *h)
{
    memset(h, 0, sizeof(*h));
    if (len < CZU_HDR_SIZE)
        return CZU_ERR_SHORT;
    if (memcmp(buf + CZU_OFF_MAGIC, CZU_MAGIC, 8))
        return CZU_ERR_MAGIC;
    h->format = rd32(buf + CZU_OFF_FORMAT);
    h->header_size = rd32(buf + CZU_OFF_HDRSIZE);
    if ((h->format != CZU_FORMAT && h->format != CZU_WITH_PROBE) || h->header_size < CZU_HDR_SIZE || h->header_size > CZU_HDR_MAX ||
        (h->header_size & 15))
        return CZU_ERR_FORMAT;
    u8 sum[32];
    cz_sha256(buf, CZU_HDR_SUM_OFF, sum);
    if (memcmp(sum, buf + CZU_HDR_SUM_OFF, 32))
        return CZU_ERR_HDRSUM;
    h->flags = rd32(buf + CZU_OFF_FLAGS);
    h->image_type = rd32(buf + CZU_OFF_TYPE);
    h->probe_size = rd64(buf + CZU_OFF_PROBE);
    if ((h->format == CZU_WITH_PROBE) != (h->probe_size != 0) || h->probe_size > CZU_PROBE_MAX)
        return CZU_ERR_SIZE;
    h->image_size = rd64(buf + CZU_OFF_IMGSIZE);
    memcpy(h->image_sha256, buf + CZU_OFF_IMGSHA, 32);
    h->created = (i64)rd64(buf + CZU_OFF_CREATED);
    if (!field(buf + CZU_OFF_BOARD, 32, h->board, sizeof(h->board)) ||
        !field(buf + CZU_OFF_VERSION, 32, h->version, sizeof(h->version)) ||
        !field(buf + CZU_OFF_BUILD, 24, h->build, sizeof(h->build)) ||
        !field(buf + CZU_OFF_VERFULL, 56, h->version_full, sizeof(h->version_full)) ||
        !printable(h->version) || !printable(h->version_full))
        return CZU_ERR_FORMAT;
    if (strcmp(h->board, CZU_BOARD))
        return CZU_ERR_BOARD;
    if (h->image_type != CZU_IMAGE_KERNEL)
        return CZU_ERR_TYPE;
    if (h->image_size < CZU_IMAGE_MIN || h->image_size > CZU_IMAGE_MAX)
        return CZU_ERR_SIZE;
    if (!upd_build_valid(h->build))
        return CZU_ERR_BUILD;
    return 0;
}

int czu_check_size(const czu_header_t *h, u64 file_size)
{
    return file_size == (u64)h->header_size + h->image_size + h->probe_size ? 0 : CZU_ERR_TRUNCATED;
}

void czu_make_header(u8 out[CZU_HDR_SIZE], u64 image_size, const u8 sha[32], const char *version,
                     const char *build, const char *version_full, i64 created)
{
    memset(out, 0, CZU_HDR_SIZE);
    memcpy(out + CZU_OFF_MAGIC, CZU_MAGIC, 8);
    wr32(out + CZU_OFF_FORMAT, CZU_FORMAT);
    wr32(out + CZU_OFF_HDRSIZE, CZU_HDR_SIZE);
    wr32(out + CZU_OFF_TYPE, CZU_IMAGE_KERNEL);
    wr64(out + CZU_OFF_IMGSIZE, image_size);
    memcpy(out + CZU_OFF_IMGSHA, sha, 32);
    scopy((char *)out + CZU_OFF_BOARD, 32, CZU_BOARD);
    scopy((char *)out + CZU_OFF_VERSION, 32, version);
    scopy((char *)out + CZU_OFF_BUILD, 24, build);
    scopy((char *)out + CZU_OFF_VERFULL, 56, version_full);
    wr64(out + CZU_OFF_CREATED, (u64)created);
    cz_sha256(out, CZU_HDR_SUM_OFF, out + CZU_HDR_SUM_OFF);
}

/* ---------------------------------------------------------------- versions / ids */
bool upd_build_valid(const char *s)
{
    if (!s)
        return false;
    bool nonzero = false;
    for (int i = 0; i < 16; i++) {
        if (!is_hex((u8)s[i]))
            return false;
        nonzero |= s[i] != '0';
    }
    return s[16] == 0 && nonzero;
}

bool upd_short_version(const char *full, char *out, size_t n)
{
    static const char pfx[] = "CardputerOS ";
    if (!full || strncmp(full, pfx, sizeof(pfx) - 1))
        return false;
    const char *v = full + sizeof(pfx) - 1;
    if (*v < '0' || *v > '9')
        return false;
    size_t k = 0;
    while (v[k] && v[k] != ' ' && v[k] != '(' && k + 1 < n)
        k++;
    memcpy(out, v, k);
    out[k] = 0;
    return k > 0;
}

/* ---------------------------------------------------------------- image scan */
void upd_img_init(upd_img_t *c)
{
    memset(c, 0, sizeof(*c));
    cz_sha256_init(&c->sha);
}

/* "CZBUILDID=" + 16 hex + NUL at b[i..]; buffer end at n */
static bool marker_at(const u8 *b, size_t i, size_t n)
{
    if (i + UPD_MARK_LEN + 17 > n || memcmp(b + i, UPD_MARK, UPD_MARK_LEN))
        return false;
    for (int k = 0; k < 16; k++)
        if (!is_hex(b[i + UPD_MARK_LEN + k]))
            return false;
    return b[i + UPD_MARK_LEN + 16] == 0;
}

/* "CardputerOS <digit>... (...)" NUL terminated at b[i..]; returns its length or 0 */
static size_t version_at(const u8 *b, size_t i, size_t n)
{
    static const char pfx[] = "CardputerOS ";
    size_t pl = sizeof(pfx) - 1;
    if (i + pl + 4 > n || memcmp(b + i, pfx, pl) || b[i + pl] < '0' || b[i + pl] > '9')
        return 0;
    size_t k = i + pl;
    while (k < n && b[k] && b[k] != ' ')
        k++;
    if (k + 2 >= n || b[k] != ' ' || b[k + 1] != '(')
        return 0;
    while (k < n && b[k] && b[k] != ')')
        k++;
    if (k + 1 >= n || b[k] != ')' || b[k + 1] != 0)
        return 0;
    size_t len = k + 1 - i;
    return len < 57 ? len : 0;
}

static void scan(upd_img_t *c, const u8 *b, size_t n, size_t fresh_from)
{
    /* only matches that END in the fresh part: the others were seen before */
    for (size_t i = 0; i < n; i++) {
        const u8 *p = memchr(b + i, 'C', n - i);
        if (!p)
            break;
        i = (size_t)(p - b);
        /* Do not embed a second full compiler marker in the updater. */
        if (i + 40 <= n && i + 40 > fresh_from && !memcmp(p, "CZTOOL", 6) &&
            (p[6] == '1' || p[6] == '2') && p[7] == 0) {
            c->tool_version = c->tool_version ? -1 : p[6] - '0';
            memcpy(c->tool_sha, p + 8, 32);
        }
        if (marker_at(b, i, n)) {
            if (i + UPD_MARK_LEN + 17 > fresh_from) {
                if (c->nmarkers++ == 0) {
                    memcpy(c->build, b + i + UPD_MARK_LEN, 16);
                    c->build[16] = 0;
                }
            }
            continue;
        }
        size_t vl = version_at(b, i, n);
        if (vl && i + vl + 1 > fresh_from && !c->version_full[0]) {
            memcpy(c->version_full, b + i, vl);
            c->version_full[vl] = 0;
            upd_short_version(c->version_full, c->version, sizeof(c->version));
        }
    }
}

void upd_img_update(upd_img_t *c, const void *data, size_t n)
{
    const u8 *d = data;
    cz_sha256_update(&c->sha, d, n);
    if (c->pos < sizeof(c->head)) {
        size_t k = sizeof(c->head) - (size_t)c->pos;
        memcpy(c->head + c->pos, d, k < n ? k : n);
    }
    c->pos += n;
    while (n) {
        /* window = tail + up to 4 KiB of fresh data */
        u8 win[UPD_SCAN_TAIL + 4096];
        size_t take = n < 4096 ? n : 4096;
        memcpy(win, c->tail, c->ntail);
        memcpy(win + c->ntail, d, take);
        size_t wn = c->ntail + take;
        scan(c, win, wn, c->ntail);
        size_t keep = wn < UPD_SCAN_TAIL ? wn : UPD_SCAN_TAIL;
        memcpy(c->tail, win + wn - keep, keep);
        c->ntail = keep;
        d += take;
        n -= take;
    }
}

int upd_img_finish(upd_img_t *c, const czu_header_t *h, u8 digest[32])
{
    u8 dg[32];
    cz_sha256_final(&c->sha, dg);
    if (digest)
        memcpy(digest, dg, 32);
    if (h) {
        if (c->pos != h->image_size)
            return CZU_ERR_TRUNCATED;
        if (memcmp(dg, h->image_sha256, 32))
            return CZU_ERR_HASH;
    }
    if (c->pos < CZU_IMAGE_MIN || c->pos > CZU_IMAGE_MAX)
        return CZU_ERR_SIZE;
    /* An aarch64 Linux "Image" header (magic "ARM\x64" at offset 56) is
     * checked when present: image_size (offset 16) must not be smaller than
     * the file.  CardputerOS images are raw (boot code at offset 0) and are
     * identified by their markers instead. */
    if (!memcmp(c->head + 56, "ARM\x64", 4)) {
        u64 isz = rd64(c->head + 16);
        if (isz && isz < c->pos)
            return CZU_ERR_IMAGE;
    }
    if (!c->version_full[0])
        return CZU_ERR_IMAGE;
    if (c->nmarkers != 1 || !upd_build_valid(c->build))
        return CZU_ERR_MARKER;
    if (c->tool_version < 0 || (h && ((c->tool_version == 2) != (h->probe_size != 0))))
        return CZU_ERR_MARKER;
    if (h && strcmp(c->build, h->build))
        return CZU_ERR_MARKER;
    return 0;
}

/* ---------------------------------------------------------------- slots */
const char *upd_slot_file(char slot) { return slot == 'B' ? "kernel8b.img" : "kernel8.img"; }
char upd_other_slot(char slot) { return slot == 'B' ? 'A' : 'B'; }

void upd_ostxt_format(char slot, char out[UPD_OSTXT_SIZE])
{
    char line1[32], line2[64];
    snprintf(line1, sizeof(line1), "kernel=%s\n", upd_slot_file(slot));
    snprintf(line2, sizeof(line2), "# CardputerOS boot slot %c", slot == 'B' ? 'B' : 'A');
    size_t l1 = strlen(line1), l2 = strlen(line2);
    memset(out, ' ', UPD_OSTXT_SIZE);
    memcpy(out, line1, l1);
    memcpy(out + l1, line2, l2);
    out[UPD_OSTXT_SIZE - 1] = '\n';
}

/* next line [s, e) of text, trimmed; returns pointer after the line */
static const char *next_line(const char *p, const char *end, const char **s, const char **e)
{
    const char *q = p;
    while (q < end && *q != '\n')
        q++;
    const char *a = p, *b = q;
    while (a < b && (*a == ' ' || *a == '\t' || *a == '\r'))
        a++;
    while (b > a && (b[-1] == ' ' || b[-1] == '\t' || b[-1] == '\r'))
        b--;
    *s = a;
    *e = b;
    return q < end ? q + 1 : q;
}

static bool line_is(const char *s, const char *e, const char *lit)
{
    size_t n = strlen(lit);
    return (size_t)(e - s) == n && !strncmp(s, lit, n);
}

char upd_ostxt_parse(const char *text, size_t n)
{
    const char *p = text, *end = text + n, *s, *e;
    char slot = 0;
    while (p < end) {
        p = next_line(p, end, &s, &e);
        if (e - s < 7 || strncmp(s, "kernel=", 7))
            continue;
        if (line_is(s, e, "kernel=kernel8.img"))
            slot = 'A';
        else if (line_is(s, e, "kernel=kernel8b.img"))
            slot = 'B';
        else
            slot = 0;      /* some other kernel: last kernel= line wins */
    }
    return slot;
}

int upd_tryboot_format(const char *config, size_t n, char slot, char *out, size_t outlen)
{
    size_t o = 0;
    const char *p = config, *end = config + n, *s, *e;
#define PUT(str, len)                                   \
    do {                                                \
        if (o + (len) + 1 > outlen)                     \
            return -1;                                  \
        memcpy(out + o, (str), (len));                  \
        o += (len);                                     \
    } while (0)
    static const char head[] = "# CardputerOS trial boot (written by the updater, read once by the\n"
                               "# firmware after a tryboot reboot).  Copy of config.txt + new kernel.\n";
    PUT(head, sizeof(head) - 1);
    while (p < end) {
        p = next_line(p, end, &s, &e);
        if (s == e || *s == '#')
            continue;
        if (e - s >= 7 && !strncmp(s, "kernel=", 7))
            continue;
        if (e - s >= 7 && !strncmp(s, "include", 7)) {
            const char *a = s + 7;
            while (a < e && (*a == ' ' || *a == '\t'))
                a++;
            if (line_is(a, e, "os.txt"))
                continue;
        }
        PUT(s, (size_t)(e - s));
        PUT("\n", 1);
    }
    char tail[64];
    int tl = snprintf(tail, sizeof(tail), "[all]\nkernel=%s\n", upd_slot_file(slot));
    PUT(tail, (size_t)tl);
#undef PUT
    out[o] = 0;
    return (int)o;
}

/* ---------------------------------------------------------------- state file */
static const char *const st_names[] = { "none", "trial", "committed", "failed", "rolledback" };

const char *upd_state_name(int st)
{
    return (st >= 0 && st < (int)(sizeof(st_names) / sizeof(st_names[0]))) ? st_names[st] : "?";
}

void upd_state_clear(upd_state_t *s)
{
    memset(s, 0, sizeof(*s));
}

static char parse_slot(const char *v) { return (v[0] == 'A' || v[0] == 'B') && !v[1] ? v[0] : 0; }

int upd_state_parse(const char *text, size_t n, upd_state_t *s)
{
    upd_state_clear(s);
    bool have = false;
    const char *p = text, *end = text + n, *ls, *le;
    while (p < end) {
        p = next_line(p, end, &ls, &le);
        if (ls == le || *ls == '#' || *ls == ';')
            continue;
        const char *eq = memchr(ls, '=', (size_t)(le - ls));
        if (!eq)
            continue;
        char key[24], val[160];
        size_t kl = (size_t)(eq - ls), vl = (size_t)(le - eq - 1);
        while (kl && (ls[kl - 1] == ' ' || ls[kl - 1] == '\t'))
            kl--;
        const char *v = eq + 1;
        while (vl && (*v == ' ' || *v == '\t'))
            v++, vl--;
        if (kl >= sizeof(key) || vl >= sizeof(val))
            continue;
        memcpy(key, ls, kl);
        key[kl] = 0;
        memcpy(val, v, vl);
        val[vl] = 0;
        if (!strcmp(key, "state")) {
            for (int i = 0; i < (int)(sizeof(st_names) / sizeof(st_names[0])); i++)
                if (!strcmp(val, st_names[i])) {
                    s->state = i;
                    have = true;
                }
        } else if (!strcmp(key, "slot")) {
            s->slot = parse_slot(val);
        } else if (!strcmp(key, "build")) {
            scopy(s->build, sizeof(s->build), val);
        } else if (!strcmp(key, "version")) {
            scopy(s->version, sizeof(s->version), val);
        } else if (!strcmp(key, "prev_slot")) {
            s->prev_slot = parse_slot(val);
        } else if (!strcmp(key, "prev_build")) {
            scopy(s->prev_build, sizeof(s->prev_build), val);
        } else if (!strcmp(key, "prev_version")) {
            scopy(s->prev_version, sizeof(s->prev_version), val);
        } else if (!strcmp(key, "tryboot")) {
            s->tryboot = atoi(val) != 0;
        } else if (!strcmp(key, "tries")) {
            s->tries = atoi(val);
        } else if (!strcmp(key, "time")) {
            s->time = strtoll(val, NULL, 10);
        } else if (!strcmp(key, "package")) {
            scopy(s->package, sizeof(s->package), val);
        } else if (!strcmp(key, "reason")) {
            scopy(s->reason, sizeof(s->reason), val);
        }
    }
    return have ? 0 : -1;
}

int upd_state_format(const upd_state_t *s, char *out, size_t n)
{
    char sl[2] = { s->slot ? s->slot : '?', 0 }, ps[2] = { s->prev_slot ? s->prev_slot : '?', 0 };
    int r = snprintf(out, n,
                     "# CardputerOS updater state (services/update) - do not edit\n"
                     "state=%s\nslot=%s\nbuild=%s\nversion=%s\n"
                     "prev_slot=%s\nprev_build=%s\nprev_version=%s\n"
                     "tryboot=%d\ntries=%d\ntime=%lld\npackage=%s\nreason=%s\n",
                     upd_state_name(s->state), sl, s->build, s->version, ps, s->prev_build,
                     s->prev_version, s->tryboot, s->tries, (long long)s->time, s->package, s->reason);
    return (r < 0 || (size_t)r >= n) ? -1 : r;
}

int upd_boot_decide(const upd_state_t *s, const char *my_build)
{
    if (s->state != UPD_ST_TRIAL)
        return UPD_BOOT_NOTHING;
    if (upd_build_valid(my_build) && !strcmp(s->build, my_build))
        return UPD_BOOT_TRIAL;
    return UPD_BOOT_FAILED;
}

bool upd_rollback_ok(const char *other_build, const char *my_build, const char **why)
{
    const char *w = NULL;
    if (!other_build || !other_build[0])
        w = "the other slot holds no CardputerOS kernel";
    else if (!upd_build_valid(other_build))
        w = "the other slot's kernel has no valid build id";
    else if (my_build && !strcmp(other_build, my_build))
        w = "the other slot holds the running build";
    if (why)
        *why = w;
    return w == NULL;
}

/* ---------------------------------------------------------------- package choice */
int upd_pick(const upd_cand_t *c, int n, const char *running_build, const char *skip_build)
{
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (c[i].err || !upd_build_valid(c[i].build))
            continue;
        if (running_build && !strcmp(c[i].build, running_build))
            continue;
        if (skip_build && skip_build[0] && !strcmp(c[i].build, skip_build))
            continue;
        if (best < 0 || c[i].created > c[best].created ||
            (c[i].created == c[best].created && c[i].name && c[best].name && strcmp(c[i].name, c[best].name) > 0))
            best = i;
    }
    return best;
}

bool upd_is_pkg_name(const char *name)
{
    size_t n = strlen(name);
    if (n < 5 || name[0] == '.')
        return false;
    return ieq(name + n - 4, ".czu");
}
