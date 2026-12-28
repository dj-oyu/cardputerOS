/* HTTP caching by RFC 9111.  Servers and files are hostile: every length has a limit, and what is in doubt is asked
 * for again.  Nothing here writes to a log. */
#ifdef CZ_WEB
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cache.h"
#include "cookies.h"

#define LONGEST   (365ll * 86400)
#define GUESS     300                    /* how long an answer that says nothing but its date is good, at most */
#define HEAD_MAX  (16u << 10)
#define KEY_MAX   (4u << 10)
#define KEPT_MAX  4000                   /* answers */
#define GONE_MAX  1000
#define INDEX_MAX (4u << 20)
#define FILE_MIN  1024                   /* worth a place on the card: this many bytes, */
#define FILE_LIFE 3600                   /* good for this long still */
#define RECORD    56
static const char magic[8] = "czwebca1";

typedef struct entry {
    web_kept_t k;                        /* first */
    struct entry *prev, *next;           /* the one used last comes first */
    char *key, *vary;                    /* vary: "name:value\n" of the request, for the names in Vary */
    u32  hash;
    i64  born, life, got;
    bool ask, listed, packing;
    int  users;
} entry_t;
typedef struct gone { struct gone *next; bool new, packing; char name[]; } gone_t;     /* key and vary of a dead one on the card */
struct web_cache {
    entry_t *first, *last;
    gone_t *gone;
    size_t bytes, max;
    int n, ngone;
};

/* ---- header lines ---- */
typedef struct { const char *name, *value; size_t n, nvalue; const char *line; size_t all; } field_t;
static bool next_field(const char **h, field_t *f)
{
    while (**h) {
        const char *l = *h;
        size_t n = strcspn(l, "\r\n");
        *h = l + n + strspn(l + n, "\r\n");
        f->line = l;
        f->all = n;
        f->name = l;
        f->n = strcspn(l, ":\r\n");
        if (!f->n || f->n >= n || *l == ' ' || *l == '\t')
            continue;
        const char *v = l + f->n + 1, *e = l + n;
        while (v < e && (*v == ' ' || *v == '\t'))
            v++;
        while (e > v && (e[-1] == ' ' || e[-1] == '\t'))
            e--;
        f->value = v;
        f->nvalue = (size_t)(e - v);
        return true;
    }
    return false;
}
static bool word(const char *a, size_t n, const char *b) { return strlen(b) == n && !strncasecmp(a, b, n); }
static bool named(const field_t *f, const char *name) { return word(f->name, f->n, name); }
static bool one_of(const field_t *f, const char *const *list)
{
    for (; *list; list++)
        if (named(f, *list))
            return true;
    return false;
}

/* The next part of a list; a comma in quotes does not end it. */
static bool next_part(const char **p, const char *end, const char **part, size_t *n)
{
    while (*p < end && strchr(" \t,", **p))
        (*p)++;
    if (*p >= end)
        return false;
    const char *s = *p;
    bool quoted = false;
    for (; *p < end && (quoted || **p != ','); (*p)++) {
        if (quoted && **p == '\\' && *p + 1 < end)
            (*p)++;
        else if (**p == '"')
            quoted = !quoted;
    }
    const char *e = *p;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t'))
        e--;
    *part = s;
    *n = (size_t)(e - s);
    return true;
}

/* A number of seconds; -1: none.  Too many are LONGEST. */
static i64 seconds(const char *s, size_t n)
{
    if (n >= 2 && *s == '"' && s[n - 1] == '"')
        s++, n -= 2;
    i64 v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return -1;
        v = CZ_MIN(v * 10 + (s[i] - '0'), LONGEST);
    }
    return n ? v : -1;
}

void web_cache_rules(int status, const char *headers, i64 sent, i64 now, web_rules_t *r)
{
    i64 max_age = -1, expires = -1, date = -1, modified = -1, age = 0;
    bool control = false, pragma = false, no_store = false;
    memset(r, 0, sizeof *r);
    field_t f;
    for (const char *h = headers; next_field(&h, &f);) {
        const char *p = f.value, *end = p + f.nvalue, *w;
        size_t n;
        if (named(&f, "Cache-Control")) {
            control = true;
            while (next_part(&p, end, &w, &n)) {
                const char *eq = memchr(w, '=', n);
                size_t nw = eq ? (size_t)(eq - w) : n;
                if (word(w, nw, "no-store")) {
                    no_store = true;
                } else if (word(w, nw, "no-cache")) {
                    r->ask = true;
                } else if (word(w, nw, "max-age")) {
                    i64 v = eq ? seconds(eq + 1, n - nw - 1) : -1;
                    v = v < 0 ? 0 : v;       /* nonsense: as if it were old */
                    max_age = max_age < 0 ? v : CZ_MIN(max_age, v);
                }
            }
        } else if (named(&f, "Pragma")) {
            pragma |= word(f.value, f.nvalue, "no-cache");
        } else if (named(&f, "Expires")) {
            i64 v = web_cookie_date(f.value, f.nvalue);
            expires = expires < 0 ? CZ_MAX(v, 0) : CZ_MIN(expires, CZ_MAX(v, 0));
        } else if (named(&f, "Date")) {
            date = web_cookie_date(f.value, f.nvalue);
        } else if (named(&f, "Last-Modified")) {
            modified = web_cookie_date(f.value, f.nvalue);
            r->checked |= modified >= 0;
        } else if (named(&f, "ETag")) {
            r->checked |= f.nvalue > 0;
        } else if (named(&f, "Age")) {
            age = CZ_MAX(age, seconds(f.value, f.nvalue));
        } else if (named(&f, "Vary")) {
            while (next_part(&p, end, &w, &n))
                no_store |= n == 1 && *w == '*';
        }
    }
    bool lasting = status == 200 || status == 203 || status == 301 || status == 308 || status == 404 || status == 410;
    bool explicit = max_age >= 0 || expires >= 0;
    r->store = !no_store && (lasting || (explicit && (status == 302 || status == 307)));
    r->ask |= pragma && !control;
    /* how old it was when it came (RFC 9111 4.2.3); a clock that was never set (before 2025) proves nothing */
    sent = CZ_MIN(sent, now);
    age = CZ_MIN(age + (now - sent), LONGEST);
    if (date >= 0 && now > 1735689600)
        age = CZ_MAX(age, CZ_MIN(now - date, LONGEST));
    r->born = now - age;
    if (max_age >= 0)
        r->life = max_age;
    else if (expires >= 0)
        r->life = CZ_MAX(0, CZ_MIN(expires - (date >= 0 ? date : now), LONGEST));
    else if (modified >= 0 && lasting)
        r->life = CZ_MAX(0, CZ_MIN(((date >= 0 ? date : now) - modified) / 10, GUESS));
}

/* ---- the list ---- */
static u32 hash_of(const char *s)
{
    u32 h = 2166136261u;
    for (; *s; s++)
        h = (h ^ (u8)*s) * 16777619u;
    return h;
}

static size_t size_of(const entry_t *e)
{
    return sizeof *e + strlen(e->key) + strlen(e->vary) + strlen(e->k.head) + 64 + (e->k.body ? e->k.len : 0);
}

static void destroy(entry_t *e)
{
    free(e->key);
    free(e->vary);
    free(e->k.head);
    free(e->k.body);
    free(e);
}

static void unlink_(web_cache_t *c, entry_t *e)
{
    *(e->prev ? &e->prev->next : &c->first) = e->next;
    *(e->next ? &e->next->prev : &c->last) = e->prev;
    e->prev = e->next = NULL;
}
static void to_front(web_cache_t *c, entry_t *e)
{
    e->prev = NULL;
    e->next = c->first;
    *(c->first ? &c->first->prev : &c->last) = e;
    c->first = e;
}

static void drop(web_cache_t *c, entry_t *e)
{
    c->bytes -= size_of(e);
    c->n--;
    unlink_(c, e);
    e->listed = false;
    if (!e->users)
        destroy(e);
}

static bool is_gone(const web_cache_t *c, const char *key, const char *vary)
{
    size_t n = strlen(key);
    for (const gone_t *g = c->gone; g; g = g->next)
        if (!strncmp(g->name, key, n) && g->name[n] == '\n' && !strcmp(g->name + n + 1, vary))
            return true;
    return false;
}

/* The one on the card must not come back when the app starts again. */
static bool add_gone(web_cache_t *c, const char *key, const char *vary, bool new)
{
    size_t n = strlen(key) + strlen(vary) + 2;
    gone_t *g = c->ngone < GONE_MAX ? malloc(sizeof *g + n) : NULL;
    if (!g) {
        c->ngone = GONE_MAX;             /* web_cache_wipe() */
        return false;
    }
    snprintf(g->name, n, "%s\n%s", key, vary);
    g->new = new;
    g->packing = false;
    g->next = c->gone;
    c->gone = g;
    c->ngone++;
    return true;
}
static void kill_(web_cache_t *c, entry_t *e)
{
    if (e->k.file)
        add_gone(c, e->key, e->vary, true);
    drop(c, e);
}

/* Bodies that the card has go first, then whatever was used longest ago. */
static void trim(web_cache_t *c, const entry_t *but)
{
    for (int round = 0; round < 2; round++)
        for (entry_t *e = c->last, *prev; e && (c->bytes > c->max || c->n > KEPT_MAX); e = prev) {
            prev = e->prev;
            if (e == but || e->users)
                continue;
            if (round) {
                drop(c, e);
            } else if (e->k.file && e->k.body) {
                c->bytes -= e->k.len;
                free(e->k.body);
                e->k.body = NULL;
            }
        }
}

web_cache_t *web_cache_new(size_t max)
{
    web_cache_t *c = calloc(1, sizeof *c);
    if (c)
        c->max = max;
    return c;
}

void web_cache_free(web_cache_t *c)
{
    if (!c)
        return;
    while (c->first)
        drop(c, c->first);
    while (c->gone) {
        gone_t *g = c->gone;
        c->gone = g->next;
        free(g);
    }
    free(c);
}

size_t web_cache_bytes(const web_cache_t *c) { return c->bytes; }

char *web_cache_key(const char *site, const char *how, const char *url)
{
    size_t n = strlen(site) + strlen(how) + strlen(url) + 3;
    if (n > KEY_MAX || strpbrk(site, "\r\n") || strpbrk(how, "\r\n") || strpbrk(url, "\r\n"))
        return NULL;
    char *key = malloc(n);
    if (key)
        snprintf(key, n, "%s\n%s\n%s", site, how, url);
    return key;
}

/* What the request says under the names in Vary; NULL: no memory, or too much */
static char *vary_of(const char *headers, const char *request)
{
    char *out = calloc(1, HEAD_MAX), *fit;
    size_t o = 0;
    field_t f, q;
    for (const char *h = headers; out && next_field(&h, &f);) {
        const char *p = f.value, *w;
        size_t n;
        while (out && named(&f, "Vary") && next_part(&p, f.value + f.nvalue, &w, &n)) {
            if (memchr(w, ':', n) || o + n + 3 > HEAD_MAX)
                goto bad;
            for (size_t i = 0; i < n; i++)
                out[o++] = w[i] >= 'A' && w[i] <= 'Z' ? (char)(w[i] | 32) : w[i];
            out[o++] = ':';
            for (const char *r = request; next_field(&r, &q);)
                if (q.n == n && !strncasecmp(q.name, w, n)) {
                    if (o + q.nvalue + 3 > HEAD_MAX)
                        goto bad;
                    memcpy(out + o, q.value, q.nvalue);
                    o += q.nvalue;
                    out[o++] = ',';
                }
            out[o++] = '\n';
        }
    }
    if (out && (fit = realloc(out, o + 1)) != NULL)
        out = fit;
    return out;
bad:
    free(out);
    return NULL;
}

static bool fits(const entry_t *e, const char *request)
{
    for (const char *v = e->vary; *v;) {
        size_t n = strcspn(v, ":"), all = strcspn(v, "\n");
        const char *want = v + n + 1, *end = v + all;
        field_t q;
        if (n >= all)
            return false;
        for (const char *r = request; next_field(&r, &q);)
            if (q.n == n && !strncasecmp(q.name, v, n)) {
                if ((size_t)(end - want) < q.nvalue + 1 || memcmp(want, q.value, q.nvalue) || want[q.nvalue] != ',')
                    return false;
                want += q.nvalue + 1;
            }
        if (want != end)
            return false;
        v += all + (v[all] == '\n');
    }
    return true;
}

static entry_t *look(web_cache_t *c, const char *key, const char *request)
{
    u32 h = hash_of(key);
    for (entry_t *e = c->first; e; e = e->next)
        if (e->hash == h && !strcmp(e->key, key) && fits(e, request))
            return e;
    return NULL;
}

/* Of the page itself: a request with one of these is not for the cache (RFC 9111 3.5, 14.2; Fetch 4.6). */
static bool special(const char *request)
{
    static const char *const names[] = { "Authorization", "Range", "If-None-Match", "If-Modified-Since", "If-Match", "If-Unmodified-Since", "If-Range", NULL };
    field_t f;
    while (next_field(&request, &f))
        if (one_of(&f, names))
            return true;
    return false;
}

web_kept_t *web_cache_find(web_cache_t *c, const char *key, const char *request, int mode, i64 now, int *found)
{
    *found = WEB_KEPT_NONE;
    if (mode == WEB_CACHE_NO_STORE || mode == WEB_CACHE_RELOAD || special(request))
        return NULL;
    entry_t *e = look(c, key, request);
    if (!e)
        return NULL;
    web_rules_t r;
    web_cache_rules(e->k.status, e->k.head, now, now, &r);
    /* a clock that went back proves nothing */
    bool fresh = !e->ask && now >= e->got && now - e->born < e->life;
    if (mode == WEB_CACHE_FORCE || mode == WEB_CACHE_ONLY || (fresh && mode == WEB_CACHE_DEFAULT))
        *found = WEB_KEPT_FRESH;
    else if (r.checked)
        *found = WEB_KEPT_ASK;
    else
        return NULL;
    unlink_(c, e);
    to_front(c, e);
    e->users++;
    return &e->k;
}

void web_kept_put(web_kept_t *k)
{
    entry_t *e = (entry_t *)k;
    if (e && --e->users == 0 && !e->listed)
        destroy(e);
}

size_t web_cache_question(const web_kept_t *k, char *out, size_t cap)
{
    size_t o = 0;
    bool tag = false, date = false;
    field_t f;
    for (const char *h = k->head; next_field(&h, &f);) {
        bool t = named(&f, "ETag"), d = named(&f, "Last-Modified");
        if ((!t || tag) && (!d || date))
            continue;
        if (!f.nvalue || o + f.nvalue + 32 > cap)
            continue;
        *(t ? &tag : &date) = true;
        o += (size_t)snprintf(out + o, cap - o, "%s: %.*s\r\n", t ? "If-None-Match" : "If-Modified-Since", (int)f.nvalue, f.value);
    }
    return o;
}

static const char *const private_[] = { "Set-Cookie", "Set-Cookie2", "Connection", "Keep-Alive", "Proxy-Authenticate", "Proxy-Authentication-Info",
                                        "Proxy-Authorization", "TE", "Trailer", "Transfer-Encoding", "Upgrade", NULL };
/* The lines of `old` that `new` has nothing under the same name for, then those of new. */
static char *merge(const char *old, const char *new)
{
    static const char *const of_body[] = { "Content-Length", "Content-Encoding", "Content-Type", "Content-Range", NULL };
    char *out = malloc(strlen(old) + strlen(new) + 1);
    size_t o = 0;
    field_t f, g;
    for (const char *h = old; out && next_field(&h, &f);) {
        bool again = false;
        for (const char *n = new; !again && !one_of(&f, of_body) && next_field(&n, &g);)
            again = g.n == f.n && !strncasecmp(g.name, f.name, f.n);
        if (!again) {
            memcpy(out + o, f.line, f.all);
            memcpy(out + o + f.all, "\r\n", 2);
            o += f.all + 2;
        }
    }
    for (const char *n = new; out && next_field(&n, &g);)
        if (!one_of(&g, private_) && (!*old || !one_of(&g, of_body))) {
            memcpy(out + o, g.line, g.all);
            bool ended = g.line[g.all] == '\r' && g.line[g.all + 1] == '\n';
            if (!ended) {                /* a last line without its end: there is no room for one */
                o = 0;
                break;
            }
            memcpy(out + o + g.all, "\r\n", 2);
            o += g.all + 2;
        }
    if (out)
        out[o] = 0;
    return out;
}

bool web_cache_store(web_cache_t *c, const char *key, const char *request, int status, const char *headers, const void *body, size_t len,
                     i64 sent, i64 now)
{
    web_rules_t r;
    if (special(request))
        return false;
    entry_t *old;
    while ((old = look(c, key, request)) != NULL)
        kill_(c, old);
    web_cache_rules(status, headers, sent, now, &r);
    if (!r.store || strlen(headers) > HEAD_MAX || strlen(key) >= KEY_MAX || len > c->max / 4)
        return false;
    entry_t *e = calloc(1, sizeof *e);
    if (!e)
        return false;
    e->key = strdup(key);
    e->vary = vary_of(headers, request);
    e->k.head = merge("", headers);
    e->k.body = len ? malloc(len) : NULL;
    if (!e->key || !e->vary || !e->k.head || (len && !e->k.body)) {
        destroy(e);
        return false;
    }
    if (len)
        memcpy(e->k.body, body, len);
    e->k.len = len;
    e->k.status = status;
    e->hash = hash_of(key);
    e->born = r.born;
    e->life = r.life;
    e->ask = r.ask;
    e->got = now;
    e->listed = true;
    to_front(c, e);
    c->n++;
    c->bytes += size_of(e);
    trim(c, e);
    return true;
}

void web_cache_renew(web_cache_t *c, web_kept_t *k, const char *headers, i64 sent, i64 now)
{
    entry_t *e = (entry_t *)k;
    char *head = merge(k->head, headers);
    if (!head || strlen(head) > HEAD_MAX) {
        free(head);                      /* as it was: it will be asked for again */
        return;
    }
    if (e->listed)
        c->bytes = c->bytes - strlen(k->head) + strlen(head);
    free(k->head);
    k->head = head;
    web_rules_t r;
    web_cache_rules(k->status, head, sent, now, &r);
    e->born = r.born;
    e->life = r.life;
    e->ask = r.ask;
    e->got = now;
    if (!r.store && e->listed)
        kill_(c, e);
}

void web_cache_body(web_cache_t *c, web_kept_t *k, u8 *body)
{
    entry_t *e = (entry_t *)k;
    if (!body) {
        if (e->listed)
            kill_(c, e);
        return;
    }
    free(k->body);
    k->body = body;
    if (e->listed) {
        c->bytes += k->len;
        trim(c, e);
    }
}

/* the address in a key; its site ends at the first line end */
static const char *url_of(const char *key)
{
    const char *p = strchr(key, '\n');
    p = p ? strchr(p + 1, '\n') : NULL;
    return p ? p + 1 : "";
}

void web_cache_changed(web_cache_t *c, const char *url)
{
    for (entry_t *e = c->first, *next; e; e = next) {
        next = e->next;
        if (!strcmp(url_of(e->key), url))
            kill_(c, e);
    }
}

static bool below(const char *host, const char *site)
{
    size_t h = strlen(host), s = strlen(site);
    return h >= s && !strcmp(host + h - s, site) && (h == s || host[h - s - 1] == '.');
}
static bool of_site(const char *key, const char *site)
{
    char host[256], page[300];
    snprintf(page, sizeof page, "%.*s", (int)strcspn(key, "\n"), key);
    /* the page's side is the name that somebody owns: a part of "a.example.com" may be in what example.com kept */
    if (web_host(page, host, sizeof host) && (below(host, site) || below(site, host)))
        return true;
    return web_host(url_of(key), host, sizeof host) && below(host, site);
}

int web_cache_forget(web_cache_t *c, const char *site)
{
    int n = 0;
    for (entry_t *e = c->first, *next; e; e = next) {
        next = e->next;
        if (!site || of_site(e->key, site)) {
            drop(c, e);                  /* the caller deletes the files */
            n++;
        }
    }
    return n;
}

/* ---- files ---- */
u32 web_cache_sum(const void *data, size_t n)            /* CRC-32 */
{
    static const u32 t[16] = { 0, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
                               0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c };
    const u8 *p = data;
    u32 v = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        v = t[(v ^ p[i]) & 15] ^ v >> 4;
        v = t[(v ^ p[i] >> 4) & 15] ^ v >> 4;
    }
    return ~v;
}

static void put32(u8 *p, u32 v) { p[0] = (u8)v, p[1] = (u8)(v >> 8), p[2] = (u8)(v >> 16), p[3] = (u8)(v >> 24); }
static u32  get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void put64(u8 *p, i64 v) { put32(p, (u32)v), put32(p + 4, (u32)((u64)v >> 32)); }
static i64  get64(const u8 *p) { return (i64)(get32(p) | (u64)get32(p + 4) << 32); }

static bool worth(const entry_t *e, i64 now)
{
    /* Vary: Cookie would write cookies there */
    return !e->k.file && e->k.body && e->k.status == 200 && e->k.len >= FILE_MIN && !e->ask && now >= e->got && e->life - (now - e->born) >= FILE_LIFE &&
           strncmp(e->vary, "cookie:", 7) && !strstr(e->vary, "\ncookie:");
}

static u8 *record(u8 *p, const char *key, const char *vary, const entry_t *e)
{
    const char *head = e ? e->k.head : "";
    size_t nk = strlen(key), nh = strlen(head), nv = strlen(vary);
    u32 v[8] = { (u32)nk, (u32)nh, (u32)nv, e ? (u32)e->k.status : 0, e ? (u32)e->k.len : 0, e ? e->k.at : 0, e ? e->k.sum : 0, !e };
    for (int i = 0; i < 8; i++)
        put32(p + i * 4, v[i]);
    put64(p + 32, e ? e->born : 0);
    put64(p + 40, e ? e->life : 0);
    put64(p + 48, e ? e->got : 0);
    p += RECORD;
    memcpy(p, key, nk);
    memcpy(p + nk, head, nh);
    memcpy(p + nk + nh, vary, nv);
    return p + nk + nh + nv;
}

u8 *web_cache_pack(web_cache_t *c, size_t max, i64 now, size_t *n)
{
    size_t index = 0, bodies = 0;
    u32 count = 0;
    for (gone_t *g = c->gone; g; g = g->next)
        if (g->new) {
            g->packing = true;
            index += RECORD + strlen(g->name) - 1;
            count++;
        }
    for (entry_t *e = c->first; e; e = e->next) {
        size_t more = RECORD + strlen(e->key) + strlen(e->k.head) + strlen(e->vary);
        e->packing = worth(e, now) && index + more <= INDEX_MAX && WEB_CACHE_HEAD + index + bodies + more + e->k.len <= max;
        if (e->packing) {
            index += more;
            bodies += e->k.len;
            count++;
        }
    }
    *n = WEB_CACHE_HEAD + index + bodies;
    u8 *file = count && index <= INDEX_MAX ? malloc(*n) : NULL;
    if (!file)
        return NULL;
    u8 *p = file + WEB_CACHE_HEAD;
    size_t at = WEB_CACHE_HEAD + index;
    for (entry_t *e = c->first; e; e = e->next)
        if (e->packing) {
            e->k.at = (u32)at;
            e->k.sum = web_cache_sum(e->k.body, e->k.len);
            memcpy(file + at, e->k.body, e->k.len);
            at += e->k.len;
            p = record(p, e->key, e->vary, e);
        }
    for (gone_t *g = c->gone; g; g = g->next)       /* after the new ones that take their places */
        if (g->packing) {
            char *vary = g->name + (url_of(g->name) - g->name);
            vary = strchr(vary, '\n');
            *vary = 0;
            p = record(p, g->name, vary + 1, NULL);
            *vary = '\n';
        }
    memcpy(file, magic, 8);
    put32(file + 8, count);
    put32(file + 12, (u32)index);
    put32(file + 16, web_cache_sum(file + WEB_CACHE_HEAD, index));
    put32(file + 20, (u32)*n);
    return file;
}

void web_cache_packed(web_cache_t *c, u32 file)
{
    for (entry_t *e = c->first; e; e = e->next) {
        if (e->packing)
            e->k.file = file;
        e->packing = false;
    }
    for (gone_t *g = c->gone; g; g = g->next) {
        g->new &= !(g->packing && file);
        g->packing = false;
    }
}

size_t web_cache_index(const u8 *data, size_t n, u64 size)
{
    if (n < WEB_CACHE_HEAD || memcmp(data, magic, 8) || get32(data + 20) != size)
        return 0;
    u32 index = get32(data + 12);
    return index && index <= INDEX_MAX && index <= size - WEB_CACHE_HEAD ? WEB_CACHE_HEAD + index : 0;
}

/* One record of an index: false at its end, or where it makes no sense (*bad). */
typedef struct { const u8 *p; const char *key, *head, *vary; u32 v[8]; } record_t;
static bool next_record(const u8 **p, const u8 *end, record_t *r, bool *bad)
{
    if (*p == end)
        return false;
    *bad = true;
    if (end - *p < RECORD)
        return false;
    for (int i = 0; i < 8; i++)
        r->v[i] = get32(*p + i * 4);
    size_t left = (size_t)(end - *p) - RECORD;
    if (!r->v[0] || r->v[0] >= KEY_MAX || r->v[1] > HEAD_MAX || r->v[2] > HEAD_MAX || (u64)r->v[0] + r->v[1] + r->v[2] > left)
        return false;
    r->p = *p;
    r->key = (const char *)*p + RECORD;
    r->head = r->key + r->v[0];
    r->vary = r->head + r->v[1];
    *p += RECORD + r->v[0] + r->v[1] + r->v[2];
    *bad = memchr(r->key, 0, (size_t)r->v[0] + r->v[1] + r->v[2]) != NULL;
    return !*bad;
}

int web_cache_unpack(web_cache_t *c, u32 file, const u8 *data, size_t n, u64 size, i64 now)
{
    if (!file || web_cache_index(data, n, size) != n || web_cache_sum(data + WEB_CACHE_HEAD, n - WEB_CACHE_HEAD) != get32(data + 16))
        return -1;
    const u8 *p = data + WEB_CACHE_HEAD, *end = data + n;
    record_t r;
    bool bad = false;
    int known = 0;
    u32 records = 0;
    while (next_record(&p, end, &r, &bad)) {
        records++;
        char *key = strndup(r.key, r.v[0]), *vary = strndup(r.vary, r.v[2]);
        entry_t *e = NULL;
        bool here = !key || !vary || !*url_of(key);
        u32 h = here ? 0 : hash_of(key);
        for (e = c->first; e && !here; e = e->next)
            here = e->hash == h && !strcmp(e->key, key) && !strcmp(e->vary, vary);
        if (!here && r.v[7]) {
            add_gone(c, key, vary, false);
        } else if (!here && !is_gone(c, key, vary) && c->n < KEPT_MAX && r.v[3] == 200 && r.v[4] && r.v[5] >= n && (u64)r.v[5] + r.v[4] <= size &&
                   r.v[4] <= c->max / 4 && (e = calloc(1, sizeof *e)) != NULL) {
            e->k = (web_kept_t){ .head = strndup(r.head, r.v[1]), .len = r.v[4], .status = 200, .file = file, .at = r.v[5], .sum = r.v[6] };
            e->born = get64(r.p + 32);
            e->life = get64(r.p + 40);
            e->got = get64(r.p + 48);
            e->hash = h;
            e->key = key;
            e->vary = vary;
            if (!e->k.head || e->life < 0 || e->life > LONGEST || e->born > e->got || e->got - e->born > LONGEST || e->born < 0) {
                destroy(e);
            } else {
                e->ask = e->got > now;   /* the clock went back */
                e->listed = true;
                to_front(c, e);
                c->n++;
                c->bytes += size_of(e);
                known++;
            }
            continue;
        } else if (here && key && vary && r.v[7]) {
            add_gone(c, key, vary, false);           /* those in still older files too */
        }
        free(key);
        free(vary);
    }
    trim(c, NULL);
    return bad || records != get32(data + 8) ? -1 : known;
}

void web_cache_file_gone(web_cache_t *c, u32 file)
{
    for (entry_t *e = c->first, *next; e; e = next) {
        next = e->next;
        if (e->k.file != file)
            continue;
        if (e->k.body)
            e->k.file = 0;
        else
            drop(c, e);
    }
}

bool web_cache_wipe(const web_cache_t *c) { return c->ngone >= GONE_MAX; }

bool web_cache_names(const u8 *data, size_t n, const char *site)
{
    const u8 *p = data + WEB_CACHE_HEAD;
    record_t r;
    bool bad = false, hit = false;
    while (!hit && next_record(&p, data + n, &r, &bad)) {
        char *key = strndup(r.key, r.v[0]);
        hit = !key || of_site(key, site);
        free(key);
    }
    return hit || bad;
}
#endif
