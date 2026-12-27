/* Remotes in the text format of the Flipper Zero's .ir files (portable, host
 * tested):
 *
 *   Filetype: IR signals file
 *   Version: 1
 *   # ac: daikin on cool 26 auto   (ours: an air conditioner and its last state)
 *   # key: P                        (ours, a comment elsewhere: the key that sends it)
 *   name: Power
 *   type: parsed
 *   protocol: NEC
 *   address: 04 00 00 00            (little endian)
 *   command: 08 00 00 00
 *   #
 *   name: Cool
 *   type: raw
 *   frequency: 38000
 *   duty_cycle: 0.330000
 *   data: 9024 4512 579 ...         (microseconds, a mark first)
 *
 * A protocol we do not know is kept as it is, so that saving a file loses no
 * button; a broken entry makes the whole file fail for the same reason. */
#include <cz/ir.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void cz_ir_remote_free(cz_ir_remote_t *r)
{
    for (int i = 0; i < r->n; i++)
        cz_ir_signal_free(&r->b[i].sig);
    free(r->b);
    memset(r, 0, sizeof(*r));
}

int cz_ir_remote_add(cz_ir_remote_t *r, const char *name, const cz_ir_signal_t *sig)
{
    if (r->n >= CZ_IR_MAX_BUTTONS)
        return -CZ_ENOSPC;
    if (r->n == r->cap) {
        int cap = r->cap ? r->cap * 2 : 16;
        cz_ir_button_t *b = realloc(r->b, (size_t)cap * sizeof(*b));
        if (!b)
            return -CZ_ENOMEM;
        r->b = b;
        r->cap = cap;
    }
    cz_ir_button_t *b = &r->b[r->n++];
    snprintf(b->name, sizeof(b->name), "%s", name);
    b->sig = *sig;
    b->key = 0;
    return 0;
}

int cz_ir_key_find(const cz_ir_remote_t *r, char key)
{
    for (int i = 0; key && i < r->n; i++)
        if (r->b[i].key == key)
            return i;
    return -1;
}

char cz_ir_key_free(const cz_ir_remote_t *r)
{
    for (const char *k = CZ_IR_KEYS; *k; k++)
        if (cz_ir_key_find(r, *k) < 0)
            return *k;
    return 0;
}

void cz_ir_keys_assign(cz_ir_remote_t *r)
{
    for (int i = 0; i < r->n; i++)             /* the first one keeps a key named twice */
        if (cz_ir_key_find(r, r->b[i].key) != i)
            r->b[i].key = 0;
    for (int i = 0; i < r->n; i++)
        if (!r->b[i].key)
            r->b[i].key = cz_ir_key_free(r);
}

void cz_ir_remote_remove(cz_ir_remote_t *r, int i)
{
    if (i < 0 || i >= r->n)
        return;
    cz_ir_signal_free(&r->b[i].sig);
    memmove(&r->b[i], &r->b[i + 1], (size_t)(--r->n - i) * sizeof(r->b[0]));
}

/* ---- parsing ---------------------------------------------------------------- */
enum { K_TYPE = 1, K_PROTO = 2, K_ADDR = 4, K_CMD = 8, K_DATA = 16 };

static bool digit(char c) { return c >= '0' && c <= '9'; }

static int hexval(char c)
{
    return digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* "04 00 00 00" */
static int parse_bytes(const char *p, const char *e, u32 *out)
{
    u32 v = 0;
    for (int i = 0; i < 4; i++) {
        while (p < e && *p == ' ')
            p++;
        if (e - p < 2 || hexval(p[0]) < 0 || hexval(p[1]) < 0)
            return -CZ_EINVAL;
        v |= (u32)(hexval(p[0]) << 4 | hexval(p[1])) << (8 * i);
        p += 2;
    }
    *out = v;
    return p == e ? 0 : -CZ_EINVAL;
}

/* A decimal number; false at the end of the line or for anything else. */
static bool parse_num(const char **pp, const char *e, u32 *out)
{
    const char *p = *pp;
    u32 v = 0;
    while (p < e && *p == ' ')
        p++;
    const char *s = p;
    while (p < e && digit(*p) && p - s < 9)
        v = v * 10 + (u32)(*p++ - '0');
    *pp = p;
    *out = v;
    return p > s && (p == e || !digit(*p));
}

static int parse_data(const char *p, const char *e, cz_ir_signal_t *s)
{
    int n = 0;
    for (const char *q = p; q < e; q++)
        n += *q != ' ' && (q == p || q[-1] == ' ');
    if (n < 1)
        return -CZ_EINVAL;
    if (n > CZ_IR_MAX_RAW)
        return -CZ_ENOSPC;
    free(s->raw);
    s->raw = malloc((size_t)n * sizeof(u32));
    s->n = 0;
    if (!s->raw)
        return -CZ_ENOMEM;
    while (s->n < n) {
        if (!parse_num(&p, e, &s->raw[s->n]) || !s->raw[s->n])
            return -CZ_EINVAL;
        s->n++;
    }
    return p == e ? 0 : -CZ_EINVAL;
}

/* "# key: P", the comment before a button's name; 0: another comment */
static char parse_key(const char *p, const char *e)
{
    for (p++; p < e && *p == ' '; p++)
        ;
    if (e - p < 5 || memcmp(p, "key:", 4))
        return 0;
    for (p += 4; p < e && *p == ' '; p++)
        ;
    return e - p == 1 && *p && strchr(CZ_IR_KEYS, *p) ? *p : 0;
}

/* The entry read so far (name set) becomes a button. */
static int finish(cz_ir_remote_t *r, const char *name, char key, cz_ir_signal_t *s, unsigned have)
{
    if (s->proto == CZ_IR_RAW) {
        if (!(have & K_DATA) || s->hz < 10000 || s->hz > 500000 || s->duty < 1 || s->duty > 99)
            return -CZ_EINVAL;
    } else if ((have & (K_TYPE | K_PROTO | K_ADDR | K_CMD)) != (K_TYPE | K_PROTO | K_ADDR | K_CMD)) {
        return -CZ_EINVAL;
    }
    int e = cz_ir_remote_add(r, name, s);
    if (e == 0) {
        r->b[r->n - 1].key = key;
        memset(s, 0, sizeof(*s));              /* the remote owns s->raw now */
    }
    return e;
}

int cz_ir_parse(const char *text, size_t len, cz_ir_remote_t *out)
{
    const char *p = text, *end = text + len;
    char name[CZ_IR_NAME_MAX] = "";
    cz_ir_signal_t s;
    unsigned have = 0;
    bool header = false, open = false;
    char key = 0, next_key = 0;
    int e = 0;
    memset(out, 0, sizeof(*out));
    memset(&s, 0, sizeof(s));
    while (p < end && e == 0) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end, *next = nl ? nl + 1 : end;
        while (le > p && (le[-1] == '\r' || le[-1] == ' '))
            le--;
        const char *c = memchr(p, ':', (size_t)(le - p));
        if (*p == '#' || le == p) {
            char k = le > p ? parse_key(p, le) : 0;
            if (k)
                next_key = k;
            if (le - p > 6 && !memcmp(p, "# ac: ", 6))
                cz_ir_ac_parse(p + 6, (size_t)(le - p - 6), &out->ac);   /* else a comment like any other */
            p = next;
            continue;
        }
        if (!c) {
            e = -CZ_EINVAL;
            break;
        }
        size_t kl = (size_t)(c - p);
        const char *v = c + 1;
        while (v < le && *v == ' ')
            v++;
        char word[24];
        snprintf(word, sizeof(word), "%.*s", (int)CZ_MIN(le - v, 100), v);
#define KEY(k) (kl == sizeof(k) - 1 && !memcmp(p, k, kl))
        if (!header) {
            if (!KEY("Filetype") || (strcmp(word, "IR signals file") && strcmp(word, "IR library file")))
                e = -CZ_EINVAL;
            header = true;
        } else if (KEY("name")) {
            if (open)
                e = finish(out, name, key, &s, have);
            open = true;
            key = next_key;
            next_key = 0;
            have = 0;
            size_t nl2 = CZ_MIN((size_t)(le - v), sizeof(name) - 1);
            while (nl2 < (size_t)(le - v) && nl2 > 0 && ((u8)v[nl2] & 0xC0) == 0x80)
                nl2--;                         /* no half UTF-8 character */
            memcpy(name, v, nl2);
            name[nl2] = 0;
        } else if (!open) {
            /* Version */
        } else if (KEY("type")) {
            have |= K_TYPE;
            if (!strcmp(word, "raw")) {
                s.proto = CZ_IR_RAW;
                s.hz = CZ_IR_DEFAULT_HZ;
                s.duty = CZ_IR_DEFAULT_DUTY;
            } else if (strcmp(word, "parsed")) {
                e = -CZ_EINVAL;
            }
        } else if (KEY("protocol")) {
            have |= K_PROTO;
            if (s.proto == CZ_IR_RAW || !word[0] || strlen(word) >= sizeof(s.proto_name))
                e = -CZ_EINVAL;
            else if ((s.proto = (u8)cz_ir_proto_find(word)) == CZ_IR_UNSUPPORTED)
                snprintf(s.proto_name, sizeof(s.proto_name), "%.13s", word);
        } else if (KEY("address")) {
            have |= K_ADDR;
            e = parse_bytes(v, le, &s.address);
        } else if (KEY("command")) {
            have |= K_CMD;
            e = parse_bytes(v, le, &s.command);
        } else if (KEY("frequency")) {
            if (!parse_num(&v, le, &s.hz) || v != le)
                e = -CZ_EINVAL;
        } else if (KEY("duty_cycle")) {        /* 0.330000 */
            if (le - v >= 3 && v[0] == '0' && v[1] == '.' && digit(v[2]))
                s.duty = (u8)((v[2] - '0') * 10 + (le - v > 3 && digit(v[3]) ? v[3] - '0' : 0));
            else
                e = -CZ_EINVAL;
        } else if (KEY("data")) {
            have |= K_DATA;
            e = parse_data(v, le, &s);
        }
#undef KEY
        p = next;
    }
    if (e == 0 && !header)
        e = -CZ_EINVAL;
    if (e == 0 && open)
        e = finish(out, name, key, &s, have);
    cz_ir_signal_free(&s);
    if (e < 0)
        cz_ir_remote_free(out);
    return e;
}

/* ---- writing ------------------------------------------------------------------- */
typedef struct {
    char *p;
    size_t len, cap;
    bool fail;
} buf_t;

static void CZ_PRINTF(2, 3) add(buf_t *b, const char *fmt, ...)
{
    if (b->cap - b->len < 160) {
        size_t cap = b->cap ? b->cap * 2 : 2048;
        char *p = b->fail ? NULL : realloc(b->p, cap);
        if (!p) {
            b->fail = true;
            return;
        }
        b->p = p;
        b->cap = cap;
    }
    va_list ap;
    va_start(ap, fmt);
    b->len += (size_t)vsnprintf(b->p + b->len, b->cap - b->len, fmt, ap);   /* < 160 */
    va_end(ap);
}

static void add_bytes(buf_t *b, const char *key, u32 v)
{
    add(b, "%s: %02X %02X %02X %02X\n", key, (unsigned)(v & 255), (unsigned)(v >> 8 & 255), (unsigned)(v >> 16 & 255),
        (unsigned)(v >> 24));
}

int cz_ir_format(const cz_ir_remote_t *r, char **text, size_t *len)
{
    buf_t b = { 0 };
    add(&b, "Filetype: IR signals file\nVersion: 1\n");
    if (r->ac.brand) {
        char ac[48];
        cz_ir_ac_format(&r->ac, ac, sizeof(ac));
        add(&b, "# ac: %s\n", ac);
    }
    for (int i = 0; i < r->n; i++) {
        const cz_ir_signal_t *s = &r->b[i].sig;
        if (r->b[i].key)
            add(&b, "# key: %c\n", r->b[i].key);
        else
            add(&b, "# \n");
        add(&b, "name: %s\n", r->b[i].name);
        if (s->proto == CZ_IR_RAW) {
            add(&b, "type: raw\nfrequency: %u\nduty_cycle: 0.%02u0000\ndata:", (unsigned)s->hz, (unsigned)s->duty);
            for (int k = 0; k < s->n; k++)
                add(&b, " %u", (unsigned)s->raw[k]);
            add(&b, "\n");
        } else {
            add(&b, "type: parsed\nprotocol: %s\n",
                s->proto == CZ_IR_UNSUPPORTED ? s->proto_name : cz_ir_proto_name(s->proto));
            add_bytes(&b, "address", s->address);
            add_bytes(&b, "command", s->command);
        }
    }
    if (b.fail) {
        free(b.p);
        return -CZ_ENOMEM;
    }
    *text = b.p;
    *len = b.len;
    return 0;
}
