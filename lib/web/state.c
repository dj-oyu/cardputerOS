/* What the Web app keeps from one page to the next: cookies (cookies.c has their rules), the pages visited, and
 * localStorage and sessionStorage.  On the card it is /sd/system/web, which neither pages nor ELF apps can open.
 * Nothing runs while the app is idle: changes go to the card when the app closes, or with an event a minute later. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/crypto.h>
#include <cz/fs_sd.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cookies.h"
#include "load.h"

#define DIR_        "/sd/system/web"
#define COOKIES     DIR_ "/cookies"
#define STORAGE     DIR_ "/storage"
#define STORE_MAX   (256u << 10)         /* of an origin */
#define STORE_EACH  16                   /* what an entry counts besides its text */
#define STORES_MEM  (2u << 20)           /* of all that are only in memory */
#define STORES_CARD (4u << 20)           /* of all on the card */
#define STORE_FILES 200
#define STATE_MAX   (64u << 10)          /* history.state */
#define SAVE_MS     60000
#define COOKIE_LINE (16u << 10)          /* the most a request gets */

/* The text of an origin: for each entry two lengths (u32), key and value. */
typedef struct store {
    struct store *next;
    char *origin;
    u8  *data;
    size_t len, cap;
    bool session, card, dirty;           /* card: has a file */
    u64  used;
    u32 *place, places, taken, count;    /* index(): where the entry of a key is, 1 + its offset; taken: with those GONE */
} store_t;

static struct {
    bool open;
    int  mode;                           /* web.cookies */
    web_jar_t *jar;
    store_t *stores;
    u64  saved, uses;                    /* ms; a counter */
    web_visit_t past[WEB_VISITS];
    int  n, at;
    u32  doc, id;
    int  how, travel;                    /* web_want_* */
    bool place;
    char *old;                           /* where the page was before the last travel; NULL: heard */
    void *body;                          /* of the next request */
    size_t nbody;
    char *text;                          /* the last answer to a script */
} W;
static cz_mutex_t files = CZ_MUTEX_INIT(files);      /* one at a time writes, also the shell */

/* A reader gets none of those on the card, and leaves none there. */
static int mode(void) { return CZ_MAX(0, CZ_MIN(cz_setting_get_int("web.cookies", 2), web_reading() ? 1 : 2)); }

/* Complete or not at all: a .new file that is renamed. */
static int publish(const char *path, const void *data, size_t n)
{
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    if (!cz_sd_is_home())
        return -CZ_ENODEV;
    int rc = cz_mkdir_p(STORAGE);
    if (!rc)
        rc = cz_write_file(tmp, data, n);
    if (!rc)
        rc = cz_rename(tmp, path);
    if (rc)
        CZ_LOGW("web", "cookies and storage are not kept: %s", strerror(-rc));
    return rc;
}

/* ---- cookies ---- */
static web_jar_t *load_jar(void)
{
    web_jar_t *j = web_jar_new();
    cz_stat_t st;
    char *text = NULL;
    size_t n;
    if (j && cz_sd_is_home() && !cz_stat(COOKIES, &st) && st.size < 4u * WEB_COOKIES_KB * 1024 && !cz_read_file(COOKIES, &text, &n))
        web_jar_load(j, text, n, cz_wallclock());
    cz_free(text);
    return j;
}

static void save_jar(web_jar_t *j)
{
    size_t n;
    char *text = web_jar_save(j, cz_wallclock(), &n);
    if (text)
        publish(COOKIES, text, n);
    cz_free(text);
}

static char *cookie_line(const char *url, int flags)
{
    char *line = W.jar ? cz_malloc(COOKIE_LINE) : NULL;
    if (line && !web_jar_get(W.jar, url, flags, cz_wallclock(), line, COOKIE_LINE)) {
        cz_free(line);
        line = NULL;
    }
    return line;
}

char *web_cookies_for(const char *url, const char *from, const char *method) { return cookie_line(url, web_cookie_rights(url, from, method)); }

void web_cookies_from(const char *url, const char *headers, const char *from, const char *method)
{
    int flags = web_cookie_rights(url, from, method);
    static const char name[] = "Set-Cookie:";
    for (const char *l = headers; W.jar && *l;) {
        size_t n = strcspn(l, "\r\n");
        /* net/tls cuts a line at 8 KiB: then its end, and what it says there, is missing */
        if (!strncasecmp(l, name, sizeof name - 1) && n < 8191)
            web_jar_set(W.jar, url, l + sizeof name - 1, n - (sizeof name - 1), flags, cz_wallclock());
        l += n;
        l += strspn(l, "\r\n");
    }
}

/* ---- storage ---- */
static u32 u32_at(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void put_u32(u8 *p, size_t v) { p[0] = (u8)v, p[1] = (u8)(v >> 8), p[2] = (u8)(v >> 16), p[3] = (u8)(v >> 24); }

/* The entry at `at`, its key and value; false at the end, or where it makes no sense. */
static bool entry(const store_t *s, size_t at, size_t *nk, size_t *nv)
{
    if (s->len - at < 8)
        return false;
    *nk = u32_at(s->data + at);
    *nv = u32_at(s->data + at + 4);
    return *nk <= s->len - at - 8 && *nv <= s->len - at - 8 - *nk;
}

/* An index of the keys, so that a page with thousands of them does not wait: made at the first change of a store and
 * forgotten when its text is changed in another way.  Without memory for it every search reads the whole text. */
#define GONE 0xffffffffu

static void forget_index(store_t *s)
{
    cz_free(s->place);
    s->place = NULL;
    s->places = s->taken = s->count = 0;
}

static u32 hash(const char *key, size_t n)
{
    u32 h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (u8)key[i]) * 16777619u;
    return h ^ h >> 15;
}

static void index_add(store_t *s, const char *key, size_t n, size_t at)
{
    u32 i = hash(key, n);
    while (s->place[i &= s->places - 1] && s->place[i] != GONE)
        i++;
    s->taken += !s->place[i];
    s->count++;
    s->place[i] = (u32)at + 1;
}

/* Room for one key more; `count` is right after it, also without an index. */
static void make_index(store_t *s)
{
    size_t nk, nv;
    if (s->place && (s->taken + 1) * 4 <= s->places * 3)
        return;
    forget_index(s);
    for (size_t at = 0; entry(s, at, &nk, &nv); at += 8 + nk + nv)
        s->count++;
    u32 n = 64;
    while (n < s->count * 2 + 2)
        n *= 2;
    if (!(s->place = cz_calloc(n, sizeof *s->place)))
        return;
    s->places = n;
    s->count = 0;
    for (size_t at = 0; entry(s, at, &nk, &nv); at += 8 + nk + nv)
        index_add(s, (const char *)s->data + at + 8, nk, at);
}

/* The entries behind `at` have moved. */
static void index_shift(store_t *s, size_t at, size_t from, size_t to)
{
    if (from != to)
        for (u32 i = 0; i < s->places; i++)
            if (s->place[i] != GONE && s->place[i] > at + 1)
                s->place[i] += (u32)to - (u32)from;
}

static void drop_store(store_t *s)
{
    for (store_t **p = &W.stores; *p; p = &(*p)->next)
        if (*p == s) {
            *p = s->next;
            break;
        }
    cz_free(s->origin);
    cz_free(s->data);
    forget_index(s);
    cz_free(s);
}

/* A name that says nothing and is safe whatever the origin is. */
static void store_path(const char *origin, char *path, size_t n)
{
    u8 h[32];
    cz_sha256(origin, strlen(origin), h);
    size_t o = (size_t)snprintf(path, n, STORAGE "/");
    for (int i = 0; i < 16; i++)
        o += (size_t)snprintf(path + o, n - o, "%02x", h[i]);
    snprintf(path + o, n - o, ".ls");
}

static const char store_head[] = "czstorage 1\n";

/* What a file says about itself: its origin, and where the entries begin.  0: not one of ours. */
static size_t store_origin(const char *data, size_t len, char *origin, size_t cap)
{
    size_t h = sizeof store_head - 1;
    if (len <= h || memcmp(data, store_head, h))
        return 0;
    const char *nl = memchr(data + h, '\n', CZ_MIN(len - h, cap));
    if (!nl)
        return 0;
    size_t n = (size_t)(nl - data) - h;
    memcpy(origin, data + h, n);
    origin[n] = 0;
    return h + n + 1;
}

static void load_store(store_t *s)
{
    char path[96], origin[300], *data = NULL;
    size_t n, at;
    cz_stat_t st;
    store_path(s->origin, path, sizeof path);
    if (!cz_sd_is_home() || cz_stat(path, &st) || st.size > STORE_MAX * 2 || cz_read_file(path, &data, &n))
        return;
    if ((at = store_origin(data, n, origin, sizeof origin)) != 0 && !strcmp(origin, s->origin) && (s->data = cz_malloc(n - at + 1)) != NULL) {
        memcpy(s->data, data + at, n - at);
        s->len = s->cap = n - at;
        size_t good = 0, nk, nv;
        while (entry(s, good, &nk, &nv))
            good += 8 + nk + nv;
        s->len = good;                   /* a damaged end goes */
    }
    cz_free(data);
}

/* The files with their sizes: goes on until `want` bytes and one more file fit, the oldest first. */
static void make_room(const char *keep, size_t want)
{
    for (int round = 0; round < STORE_FILES * 2; round++) {
        cz_dir_t *d;
        cz_dirent_t *e = cz_malloc(sizeof *e);
        char path[CZ_PATH_MAX], oldest[CZ_PATH_MAX] = "";
        i64 when = 0;
        u64 sum = 0;
        int count = 0;
        if (!e || cz_opendir(STORAGE, &d)) {
            cz_free(e);
            return;
        }
        while (cz_readdir(d, e) > 0) {
            cz_stat_t st;
            snprintf(path, sizeof path, STORAGE "/%.200s", e->name);
            if (e->is_dir || !strcmp(path, keep) || cz_stat(path, &st))
                continue;
            sum += st.size;
            count++;
            if (!oldest[0] || st.mtime < when) {
                when = st.mtime;
                memcpy(oldest, path, sizeof oldest);
            }
        }
        cz_closedir(d);
        cz_free(e);
        if (!oldest[0] || (sum + want <= STORES_CARD && count < STORE_FILES))
            return;
        cz_unlink(oldest);
    }
}

static void save_store(store_t *s)
{
    char path[96];
    size_t h = sizeof store_head - 1, no = strlen(s->origin), n = h + no + 1 + s->len;
    store_path(s->origin, path, sizeof path);
    s->dirty = false;
    if (!s->len) {
        cz_unlink(path);
        return;
    }
    u8 *copy = cz_malloc(n);             /* the scripts may go on while it is written */
    if (!copy)
        return;
    memcpy(copy, store_head, h);
    memcpy(copy + h, s->origin, no);
    copy[h + no] = '\n';
    memcpy(copy + h + no + 1, s->data, s->len);
    make_room(path, n);
    publish(path, copy, n);
    cz_free(copy);
}

/* Those that are only in memory have a limit together: the one used longest ago goes. */
static void limit_memory(const store_t *but, size_t more)
{
    for (;;) {
        size_t sum = more;
        store_t *oldest = NULL;
        for (store_t *s = W.stores; s; s = s->next) {
            if (s->card)
                continue;
            sum += s->cap + s->places * sizeof *s->place;
            if (s != but && s->len && (!oldest || s->used < oldest->used))
                oldest = s;
        }
        if (sum <= STORES_MEM || !oldest)
            return;
        drop_store(oldest);
    }
}

/* That of the page shown. */
static store_t *page_store(bool session)
{
    const char *url = web_engine_url();
    bool http = !strncmp(url, "http", 4);
    char origin[300];
    size_t n = http ? web_origin(url) : 0;
    if (n >= sizeof origin)
        return NULL;
    snprintf(origin, sizeof origin, "%.*s", http ? (int)n : 7, http ? url : "file://");
    for (store_t *s = W.stores; s; s = s->next)
        if (s->session == session && !strcmp(s->origin, origin)) {
            s->used = ++W.uses;
            return s;
        }
    cz_mutex_lock(&files);
    /* those of other origins are on the card, so they need no memory */
    for (store_t *s = W.stores, *next; s; s = next) {
        next = s->next;
        if (s->card && !session) {
            if (s->dirty)
                save_store(s);
            drop_store(s);
        }
    }
    store_t *s = cz_calloc(1, sizeof *s);
    if (s && !(s->origin = strdup(origin))) {
        cz_free(s);
        s = NULL;
    }
    if (s) {
        s->session = session;
        s->card = !session && http && W.mode == 2;
        s->used = ++W.uses;
        if (s->card)
            load_store(s);
        s->next = W.stores;
        W.stores = s;
    }
    cz_mutex_unlock(&files);
    return s;
}

/* slot: that of the index, if there is one. */
static bool find(const store_t *s, const char *key, size_t n, size_t *at, size_t *nv, u32 *slot)
{
    size_t nk;
    if (s->place) {
        u32 i = hash(key, n);
        for (; s->place[i &= s->places - 1]; i++) {
            *at = s->place[i] - 1;
            if (s->place[i] != GONE && entry(s, *at, &nk, nv) && nk == n && !memcmp(s->data + *at + 8, key, n)) {
                *slot = i;
                return true;
            }
        }
        return false;
    }
    for (*at = 0; entry(s, *at, &nk, nv); *at += 8 + nk + *nv)
        if (nk == n && !memcmp(s->data + *at + 8, key, n))
            return true;
    return false;
}

static void store_changed(store_t *s) { s->dirty = s->card; }

/* false: it does not fit */
static bool store_put(store_t *s, const char *key, size_t nk, const char *value, size_t nv)
{
    size_t at, old = 0;
    u32 slot = 0;
    if (nk + nv > STORE_MAX)
        return false;
    make_index(s);
    bool have = find(s, key, nk, &at, &old, &slot);
    size_t was = have ? 8 + nk + old : 0, need = 8 + nk + nv, len = s->len - was + need;
    if (len + (s->count + !have) * (STORE_EACH - 8) > STORE_MAX && need > was)
        return false;
    if (len > s->cap) {
        size_t cap = CZ_MIN(CZ_MAX(len, s->cap * 2 + 256), (size_t)STORE_MAX * 2);
        if (!s->card)
            limit_memory(s, cap - s->cap);
        u8 *p = cz_realloc(s->data, cap);
        if (!p)
            return false;
        s->data = p;
        s->cap = cap;
    }
    if (!have)
        at = s->len;
    u8 *p = s->data + at;
    memmove(p + need, p + was, s->len - at - was);
    put_u32(p, nk);
    put_u32(p + 4, nv);
    memcpy(p + 8, key, nk);
    memcpy(p + 8 + nk, value, nv);
    s->len = len;
    if (s->place && have)
        index_shift(s, at, was, need);
    else if (s->place)
        index_add(s, key, nk, at);
    store_changed(s);
    return true;
}

static void store_drop(store_t *s, const char *key, size_t nk)
{
    size_t at, nv;
    u32 slot = 0;
    make_index(s);
    if (!find(s, key, nk, &at, &nv, &slot))
        return;
    size_t was = 8 + nk + nv;
    memmove(s->data + at, s->data + at + was, s->len - at - was);
    s->len -= was;
    if (s->place) {
        s->place[slot] = GONE;
        s->count--;
        index_shift(s, at, was, 0);
    }
    store_changed(s);
}

static char *json_text(char *p, const u8 *s, size_t n)
{
    *p++ = '"';
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '"' || s[i] == '\\')
            *p++ = '\\', *p++ = (char)s[i];
        else if (s[i] < 0x20)
            p += sprintf(p, "\\u%04x", s[i]);
        else
            *p++ = (char)s[i];
    }
    *p++ = '"';
    return p;
}

/* All of it as ["key","value",...]; W.text */
static size_t store_all(const store_t *s)
{
    size_t nk, nv, n = 16, at;
    for (at = 0; entry(s, at, &nk, &nv); at += 8 + nk + nv)
        n += 6;
    for (size_t i = 0; i < s->len; i++)
        n += s->data[i] < 0x20 ? 6 : s->data[i] == '"' || s->data[i] == '\\' ? 2 : 1;
    char *p = W.text = cz_malloc(n);
    if (!p)
        return 0;
    *p++ = '[';
    for (at = 0; entry(s, at, &nk, &nv); at += 8 + nk + nv) {
        if (at)
            *p++ = ',';
        p = json_text(p, s->data + at + 8, nk);
        *p++ = ',';
        p = json_text(p, s->data + at + 8 + nk, nv);
    }
    *p++ = ']';
    *p = 0;
    return (size_t)(p - W.text);
}

/* ---- to the card ---- */
static void save(void)
{
    cz_mutex_lock(&files);
    if (W.mode == 2 && W.jar && web_jar_changed(W.jar))
        save_jar(W.jar);
    for (store_t *s = W.stores; s; s = s->next)      /* the list changes only under `files` */
        if (s->card && s->dirty)
            save_store(s);
    W.saved = cz_time_ms();
    cz_mutex_unlock(&files);
}

void web_state_open(void)
{
    cz_mutex_lock(&files);
    memset(&W, 0, sizeof W);
    W.mode = mode();
    W.jar = W.mode == 2 ? load_jar() : W.mode ? web_jar_new() : NULL;
    W.saved = cz_time_ms();
    W.open = true;
    cz_mutex_unlock(&files);
}

void web_state_tick(void)
{
    if (W.mode != 2 || cz_time_ms() - W.saved < SAVE_MS)
        return;
    bool dirty = W.jar && web_jar_changed(W.jar);
    for (store_t *s = W.stores; s; s = s->next)
        dirty |= s->dirty;
    if (dirty)
        save();
}

#define KEPT_FORM (64u << 10)            /* a form up to this size can be sent again */

static void clear_visit(web_visit_t *v)
{
    cz_free(v->url);
    cz_free(v->state);
    cz_free(v->from);
    cz_free(v->request);
    memset(v, 0, sizeof *v);
}

void web_state_close(void)
{
    save();
    cz_mutex_lock(&files);
    W.open = false;
    web_jar_free(W.jar);
    while (W.stores)
        drop_store(W.stores);
    while (W.n)
        clear_visit(&W.past[--W.n]);
    cz_free(W.old);
    cz_free(W.body);
    cz_free(W.text);
    memset(&W, 0, sizeof W);
    cz_mutex_unlock(&files);
}

/* ---- the pages visited ---- */
web_visit_t *web_visit(int delta)
{
    int i = delta > -WEB_VISITS && delta < WEB_VISITS ? W.at + delta : -1;
    return i >= 0 && i < W.n ? &W.past[i] : NULL;
}

bool web_visit_add(const char *url, const char *from, char *state, bool same_doc, bool replace)
{
    web_visit_t v = { .url = strdup(url), .from = from ? strdup(from) : NULL, .state = state, .id = ++W.id };
    if (!v.url || (from && !v.from)) {
        clear_visit(&v);
        return false;
    }
    if (W.n && same_doc)
        v.manual = W.past[W.at].manual;
    v.doc = W.n && same_doc ? W.past[W.at].doc : ++W.doc;
    if (W.n && replace) {
        v.top = W.past[W.at].top;
        if (same_doc) {                  /* replaceState() on the answer to a form */
            v.posted = W.past[W.at].posted;
            v.request = W.past[W.at].request;
            v.n = W.past[W.at].n;
            W.past[W.at].request = NULL;
        }
        clear_visit(&W.past[W.at]);
        W.past[W.at] = v;
        return true;
    }
    while (W.n > W.at + 1)
        clear_visit(&W.past[--W.n]);
    if (W.n == WEB_VISITS) {
        clear_visit(&W.past[0]);
        memmove(W.past, W.past + 1, sizeof W.past[0] * (WEB_VISITS - 1));
        W.n--;
    }
    W.at = W.n;
    W.past[W.n++] = v;
    return true;
}

void web_visit_posted(const char *request, size_t n)
{
    web_visit_t *v = web_visit(0);
    if (!v)
        return;
    cz_free(v->request);
    v->request = NULL;
    v->n = 0;
    v->posted = request;
    if (request && n <= KEPT_FORM && (v->request = cz_malloc(n + 1))) {
        memcpy(v->request, request, n);
        v->request[v->n = n] = 0;
    }
}

bool web_visit_go(u32 id)
{
    for (int i = 0; i < W.n; i++)
        if (W.past[i].id == id) {
            W.at = i;
            return true;
        }
    return false;
}

bool web_visit_move(const char *url)
{
    char *u = strdup(url);
    if (u && W.n) {
        cz_free(W.past[W.at].url);
        W.past[W.at].url = u;
        return true;
    }
    cz_free(u);
    return false;
}

int web_want_how(void)
{
    int how = W.how;
    W.how = WEB_ADD;
    return how;
}

int web_want_travel(void)
{
    int n = W.travel;
    W.travel = 0;
    return n;
}

bool web_want_place(void)
{
    bool p = W.place;
    W.place = false;
    return p;
}

void web_travelled(const char *old)
{
    if (!W.old)
        W.old = strdup(old);
    web_js_travelled();
}

/* May scripts of the page shown call it `url`?  Then all that goes by the page's address goes by this one. */
static bool may_be(const char *url)
{
    const char *now = web_engine_url();
    for (const char *p = url; *p; p++)
        if (*p <= ' ' || (u8)*p >= 0x7f)
            return false;
    if (strlen(url) >= WEB_URL_MAX)
        return false;
    if (!strncmp(now, "http", 4))
        return web_same_origin(now, url);
    size_t n = strcspn(now, "?#");       /* a file: only what is behind its name */
    return n == strcspn(url, "?#") && !strncmp(now, url, n);
}

/* ---- called by state.js, on the scripts' thread ---- */
enum { COOKIES_GET = 142, COOKIES_SET, PUSH, STATE, TRAVEL, COUNT, HOW, RESTORE, ADDRESS, REFERRER, FRAGMENT, CAME_FROM, STORE_ALL, STORE_PUT,
       STORE_DROP, STORE_CLEAR, KEPT };

void *web_state_body(size_t *n)
{
    void *b = W.body;
    *n = W.nbody;
    W.body = NULL;
    W.nbody = 0;
    return b;
}

static void answer(web_reply_t *out, const char *text, size_t n)
{
    out->kind = WEB_TEXT;
    out->text = text ? text : "";
    out->len = text ? n : 0;
}

void web_state_call(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, web_reply_t *out)
{
    const char *page = web_engine_url();
    web_visit_t *here = web_visit(0);
    char url[WEB_URL_MAX];
    if (sn < sizeof url && (op == PUSH || op == FRAGMENT)) {
        memcpy(url, s, sn);
        url[sn] = 0;
    }
    switch (op) {
    case WEB_STATE_BODY:
        cz_free(W.body);
        W.body = sn <= WEB_BODY_MAX ? cz_malloc(sn + 1) : NULL;
        W.nbody = W.body ? sn : 0;
        if (W.body)
            memcpy(W.body, s, sn);
        out->number = W.body ? 0 : -1;
        return;
    case COOKIES_GET:
        cz_free(W.text);
        W.text = cookie_line(page, WEB_COOKIE_SCRIPT | WEB_COOKIE_SAME_SITE);
        answer(out, W.text, W.text ? strlen(W.text) : 0);
        return;
    case COOKIES_SET:
        if (W.jar)
            web_jar_set(W.jar, page, s, sn, WEB_COOKIE_SCRIPT | WEB_COOKIE_SAME_SITE, cz_wallclock());
        return;
    case PUSH: {                         /* a[0]: replace, a[1]: scrolled to; s: address, t: state */
        out->number = -1;
        if (sn >= sizeof url || tn > STATE_MAX || !here || !may_be(url))
            return;
        char *state = cz_malloc(tn + 1);
        if (!state)
            return;
        memcpy(state, t, tn);
        state[tn] = 0;
        here->top = CZ_MAX(0, a[1]);
        if (web_visit_add(url, here->from, state, true, a[0])) {
            web_engine_rename(url);
            out->number = 0;
        }
        return;
    }
    case FRAGMENT:                       /* the same for an address that differs in its fragment; the app scrolls there */
        out->number = -1;
        if (sn >= sizeof url || !here || !may_be(url) || strcspn(url, "#") != strlen(page) || strncmp(url, page, strlen(page)))
            return;
        here->top = CZ_MAX(0, a[1]);
        if (web_visit_add(url, here->from, NULL, true, a[0])) {
            W.place = true;
            web_tell();
            out->number = 0;
        }
        return;
    case STATE:
        if (here && here->state)
            answer(out, here->state, strlen(here->state));
        else
            out->kind = WEB_NOTHING;
        return;
    case TRAVEL:
        W.travel = CZ_MAX(-WEB_VISITS, CZ_MIN(W.travel + CZ_MAX(-WEB_VISITS, CZ_MIN(a[0], WEB_VISITS)), WEB_VISITS));
        web_tell();
        return;
    case COUNT: out->number = CZ_MAX(W.n, 1); return;
    case HOW: W.how = a[0] == WEB_REPLACE || a[0] == WEB_RELOAD ? a[0] : WEB_ADD; return;
    case RESTORE:
        if (here && a[0] >= 0)
            here->manual = a[0];
        out->number = here && here->manual;
        return;
    case ADDRESS:
        answer(out, here ? here->url : page, strlen(here ? here->url : page));
        return;
    case REFERRER:
    case CAME_FROM:
        cz_free(W.text);
        if (op == CAME_FROM) {
            W.text = W.old;
            W.old = NULL;
        } else if ((W.text = cz_malloc(WEB_URL_MAX)) != NULL) {
            web_referrer(here ? here->from : NULL, page, 0, W.text, WEB_URL_MAX);
        }
        answer(out, W.text, W.text ? strlen(W.text) : 0);
        return;
    case KEPT: out->number = W.mode; return;
    case STORE_ALL: case STORE_PUT: case STORE_DROP: case STORE_CLEAR: break;
    default: out->number = -1; return;
    }
    store_t *store = page_store(a[0]);
    out->number = store ? 0 : -1;
    if (op == STORE_ALL) {               /* the first thing a page asks for */
        if (store && !W.mode)
            store->len = 0, forget_index(store);     /* web.cookies=0: nothing is left of the page before */
        cz_free(W.text);
        W.text = NULL;
        size_t n = store ? store_all(store) : 0;
        answer(out, W.text, n);
    } else if (store && op == STORE_PUT) {
        out->number = store_put(store, s, sn, t, tn) ? 0 : -1;
    } else if (store && op == STORE_DROP) {
        store_drop(store, s, sn);
    } else if (store && store->len) {
        store->len = 0;
        forget_index(store);
        store_changed(store);
    }
}

/* ---- the shell: web cookies, web forget [SITE] ---- */
static bool host_below(const char *origin, const char *site)
{
    char host[256];
    if (!web_host(origin, host, sizeof host))
        return false;
    size_t h = strlen(host), s = strlen(site);
    return h >= s && !strcmp(host + h - s, site) && (h == s || host[h - s - 1] == '.');
}

/* Goes through the files; forget: deletes those of a site (NULL: all).  How many, and their bytes. */
static int store_files(bool forget, const char *site, u64 *bytes)
{
    int n = 0;
    *bytes = 0;
    if (!cz_sd_is_home())
        return 0;
    for (bool again = true; again;) {
        cz_dir_t *d;
        cz_dirent_t *e = cz_malloc(sizeof *e);
        char path[CZ_PATH_MAX] = "";
        again = false;
        if (!e || cz_opendir(STORAGE, &d)) {
            cz_free(e);
            break;
        }
        while (!again && cz_readdir(d, e) > 0) {
            snprintf(path, sizeof path, STORAGE "/%.200s", e->name);
            if (e->is_dir)
                continue;
            if (site) {
                char head[400], origin[300];
                cz_file_t *f;
                ssize_t got = -1;
                if (!cz_open(path, CZ_O_RDONLY, &f)) {
                    got = cz_read(f, head, sizeof head);
                    cz_close(f);
                }
                if (got <= 0 || !store_origin(head, (size_t)got, origin, sizeof origin) || !host_below(origin, site))
                    continue;
            }
            n++;
            *bytes += e->size;
            again = forget;              /* a directory is not changed while it is read */
        }
        cz_closedir(d);
        cz_free(e);
        if (again && cz_unlink(path))
            break;
    }
    return n;
}

/* 0, or 2 for a wrong use */
int web_state_shell(cz_tty_t *tty, int argc, char **argv)
{
    bool forget = !strcmp(argv[1], "forget");
    char site[256] = "", host[256];
    if (argc > (forget ? 3 : 2))
        return 2;
    if (argc == 3) {
        if (strstr(argv[2], "://")) {
            if (!web_host(argv[2], host, sizeof host))
                return 2;
            snprintf(site, sizeof site, "%s", host);
        } else {
            snprintf(site, sizeof site, "%s", argv[2]);
        }
        for (char *p = site; *p; p++)
            *p |= *p >= 'A' && *p <= 'Z' ? 32 : 0;
        if (!site[0])
            return 2;
    }
    const char *of = site[0] ? site : NULL;
    typedef struct { char name[60]; int n; } line_t;
    line_t *list = cz_calloc(WEB_COOKIES_ALL, sizeof *list);
    int sites = 0, gone = 0;
    u64 bytes;
    cz_mutex_lock(&files);
    bool live = W.open && W.mode == 2;       /* else the card may have some that the app does not know */
    web_jar_t *j = W.open && !(forget && !live) ? W.jar : load_jar();
    if (forget && !live && W.jar)
        gone = web_jar_forget(W.jar, of);
    if (j && forget) {
        int n = web_jar_forget(j, of);
        if (n)
            save_jar(j);
        gone += n;
    } else if (j && list) {              /* a copy: writing to the console lets others run */
        char name[256];
        while (sites < WEB_COOKIES_ALL && web_jar_site(j, sites, name, sizeof name, &list[sites].n)) {
            snprintf(list[sites].name, sizeof list[0].name, "%s", name);
            sites++;
        }
    }
    if (j != W.jar)
        web_jar_free(j);
    for (store_t *s = W.stores; forget && s; s = s->next)
        if (!of || host_below(s->origin, of)) {
            s->len = 0;
            s->dirty = false;
        }
    int stored = store_files(forget, of, &bytes);
    cz_mutex_unlock(&files);
    for (int i = 0; i < sites; i++)
        cz_tty_printf(tty, "%4d  %s\n", list[i].n, list[i].name);
    if (forget)
        cz_tty_printf(tty, "%d cookies and the storage of %d sites forgotten\n", gone, stored);
    if (forget && web_cached_forget(of))
        cz_tty_printf(tty, "the pages and files kept of %s too\n", of ? "it" : "all");
    else
        cz_tty_printf(tty, "%d sites with cookies, %d with storage (%u KB on the card)\n", sites, stored, (unsigned)((bytes + 1023) / 1024));
    cz_free(list);
    return 0;
}
#endif
