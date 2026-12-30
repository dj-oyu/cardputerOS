/* Cookies by RFC 6265bis.  What a server or a page sends is hostile: every length has a limit, and what is in doubt
 * is refused.  Nothing here writes to a log. */
#ifdef CZ_WEB
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cookies.h"

#define LONGEST   (400ll * 86400)        /* no cookie lives longer */
#define ATTR_MAX  1024
#define HOST_MAX  256

enum { SECURE = 1, HTTP_ONLY = 2, HOST_ONLY = 4, LAX = 8, STRICT = 16 };
typedef struct {
    char *name, *value, *domain, *path;  /* one block, at name */
    const char *site;                    /* web_owned(domain), which takes a while to find */
    size_t nname, nvalue, size;
    i64  expires;                        /* 0: with the app */
    u64  born, used;                     /* counters, not times */
    int  flags;
} cookie_t;
struct web_jar {
    cookie_t v[WEB_COOKIES_ALL];
    int n;
    size_t bytes;
    u64 count;
    bool changed;
};

static int small(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static bool digit(int c) { return c >= '0' && c <= '9'; }

/* ---- addresses ---- */
size_t web_origin(const char *url)
{
    const char *h = strstr(url, "://");
    return h ? (size_t)(h - url) + 3 + strcspn(h + 3, "/?#") : 0;
}

bool web_same_origin(const char *a, const char *b)
{
    size_t n = web_origin(a);
    return n && n == web_origin(b) && !strncasecmp(a, b, n);
}

bool web_host(const char *url, char *host, size_t n)
{
    size_t end = web_origin(url);
    const char *h = strstr(url, "://");
    if (!end)
        return false;
    h += 3;
    size_t l = (size_t)(url + end - h);
    if (memchr(h, '@', l))
        return false;
    if (*h == '[') {
        const char *e = memchr(h, ']', l);
        l = e ? (size_t)(e - h) + 1 : 0;
    } else {
        const char *e = memchr(h, ':', l);
        l = e ? (size_t)(e - h) : l;
    }
    if (!l || l >= n)
        return false;
    for (size_t i = 0; i < l; i++)
        host[i] = (char)small(h[i]);
    host[l] = 0;
    return true;
}

static bool in_list(const char *list, const char *s, size_t n)
{
    for (const char *p = list; *p; p += strspn(p, " ")) {
        size_t w = strcspn(p, " ");
        if (w == n && !strncmp(p, s, n))
            return true;
        p += w;
    }
    return false;
}

/* Names below which everybody can have one.  Written for this app from general knowledge, not a copy of a list. */
static const char second_level[] =
    "ac ad art asn asso biz co com coop ed edu firm gen go gob gouv gov govt gr gub id idv ind inf info int k12 kr lg ltd "
    "me med mil mod muni name ne net nhs nic nom nsw of or org parliament plc police press pro pub qld re res sa sch school "
    "sci store tas tm tv vic wa web blogspot "
    /* Japanese prefectures and the cities that are like them */
    "aichi akita aomori chiba ehime fukui fukuoka fukushima gifu gunma hiroshima hokkaido hyogo ibaraki ishikawa iwate "
    "kagawa kagoshima kanagawa kochi kumamoto kyoto mie miyagi miyazaki nagano nagasaki nara niigata oita okayama okinawa "
    "osaka saga saitama shiga shimane shizuoka tochigi tokushima tokyo tottori toyama wakayama yamagata yamaguchi yamanashi "
    "kawasaki kitakyushu kobe nagoya sapporo sendai yokohama";
static const char places_jp[] =                          /* one more level: chiyoda.tokyo.jp */
    "aichi akita aomori chiba ehime fukui fukuoka fukushima gifu gunma hiroshima hokkaido hyogo ibaraki ishikawa iwate "
    "kagawa kagoshima kanagawa kochi kumamoto kyoto mie miyagi miyazaki nagano nagasaki nara niigata oita okayama okinawa "
    "osaka saga saitama shiga shimane shizuoka tochigi tokushima tokyo tottori toyama wakayama yamagata yamaguchi yamanashi "
    "kawasaki kitakyushu kobe nagoya sapporo sendai yokohama";
static const char hosting[] =
    "github.io gitlab.io pages.dev workers.dev r2.dev vercel.app now.sh netlify.app netlify.com herokuapp.com web.app firebaseapp.com "
    "firebaseio.com appspot.com run.app fly.dev onrender.com deno.dev deno.net surge.sh glitch.me repl.co replit.app replit.dev "
    "stackblitz.io webcontainer.io csb.app codesandbox.io gitpod.io ngrok.io ngrok.app ngrok.dev ngrok-free.app ngrok-free.dev "
    "trycloudflare.com loca.lt hf.space streamlit.app lovable.app bolt.host readthedocs.io neocities.org blogspot.com "
    "googleusercontent.com githubusercontent.com translate.goog myshopify.com wixsite.com weebly.com square.site webflow.io "
    "bubbleapps.io framer.app framer.website notion.site duckdns.org ddns.net dyndns.org no-ip.org hopto.org zapto.org sytes.net "
    "mydns.jp xsrv.jp sakuraweb.com hateblo.jp hatenablog.com hatenablog.jp hatenadiary.com hatenadiary.jp lolipop.io "
    "uk.com us.com eu.com co.com de.com jpn.com br.com cn.com ru.com za.com sa.com gb.net jp.net uk.net se.net in.net "
    "b-cdn.net fastly.net edgekey.net akamaized.net readme.io statuspage.io zendesk.com cloudns.net ondigitalocean.app "
    "digitaloceanspaces.com vultrobjects.com backblazeb2.com supabase.co supabase.in azurecontainerapps.io pythonanywhere.com";
/* Whatever is below these, at any depth, is a site of its own. */
static const char deep[] =
    "amazonaws.com cloudfront.net elasticbeanstalk.com awsapprunner.com amplifyapp.com on.aws azurewebsites.net azurestaticapps.net "
    "cloudapp.net cloudapp.azure.com windows.net azureedge.net azurefd.net run.app oraclecloudapps.com oraclecloud.com rackcdn.com "
    "linodeobjects.com scw.cloud nip.io sslip.io xip.io sakura.ne.jp arpa onion";

const char *web_owned(const char *host)
{
    const char *part[8];                 /* where the last labels begin, the last one first */
    size_t l = strlen(host);
    int n = 0;
    if (!l || host[0] == '[' || host[l - 1] == '.' || host[0] == '.' || strstr(host, ".."))
        return host;
    for (const char *p = host + l; n < 8; p--) {
        while (p > host && p[-1] != '.')
            p--;
        part[n++] = p;
        if (p == host)
            break;
    }
    const char *top = part[0];
    if (n < 2 || digit(*top))            /* a single name, or an address by number */
        return host;
    for (int i = 0; i < n; i++)
        if (in_list(deep, part[i], strlen(part[i])))
            return host;
    int suffix = 1;                      /* labels that are nobody's */
    for (int i = 1; i < n; i++)
        if (in_list(hosting, part[i], strlen(part[i])))
            suffix = i + 1;
    size_t second = (size_t)(top - 1 - part[1]);
    if (suffix == 1 && strlen(top) == 2) {
        /* "co.uk"; two letters under two are mostly a state or a registry ("ca.us", "on.ca") */
        if (second <= 2 || in_list(second_level, part[1], second))
            suffix = 2;
        if ((!strcmp(top, "jp") && in_list(places_jp, part[1], second)) || (!strcmp(top, "us") && second == 2))
            suffix = 3;
    }
    return suffix >= n ? host : part[suffix];
}

bool web_same_owner(const char *a, const char *b)
{
    char x[HOST_MAX], y[HOST_MAX];
    size_t n = strcspn(a, ":");
    return n == strcspn(b, ":") && !strncasecmp(a, b, n) && web_host(a, x, sizeof x) && web_host(b, y, sizeof y) &&
           !strcmp(web_owned(x), web_owned(y));
}

void web_url_tidy(char *url)
{
    url[strcspn(url, "#")] = 0;
    size_t end = web_origin(url);
    if (!end || strncasecmp(url, "http", 4))
        return;
    for (size_t i = 0; i < end; i++)
        url[i] = (char)small(url[i]);
    const char *port = !strncmp(url, "https:", 6) ? ":443" : ":80";
    size_t pl = strlen(port);
    while (end > pl && !strncmp(url + end - pl, port, pl)) {
        memmove(url + end - pl, url + end, strlen(url + end) + 1);
        end -= pl;
        break;
    }
    /* the dots: read at r, written at w, never ahead of it */
    char *root = url + end, *r = root, *w = root;
    while (*r == '/') {
        size_t seg = strcspn(r + 1, "/?");
        bool last = r[1 + seg] != '/';
        bool one = seg == 1 && r[1] == '.', two = seg == 2 && r[1] == '.' && r[2] == '.';
        if (one || two) {
            while (two && w > root && *--w != '/')
                ;
            r += 1 + seg;
            if (last)
                *w++ = '/';              /* "/a/.." is "/", with its slash */
            continue;
        }
        memmove(w, r, 1 + seg);
        w += 1 + seg;
        r += 1 + seg;
    }
    memmove(w, r, strlen(r) + 1);
}

void web_referrer(const char *from, const char *to, char policy, char *out, size_t n)
{
    out[0] = 0;
    if (!from || strncasecmp(from, "http", 4) || policy == 'n' || (!strncasecmp(from, "https:", 6) && strncasecmp(to, "https:", 6)))
        return;
    bool same = web_same_origin(from, to);
    size_t l = same && policy != 'o' ? strcspn(from, "#") : web_origin(from);
    if ((policy == 's' && !same) || !l || l + 2 > n)
        return;
    memcpy(out, from, l);
    out[l] = 0;
    if (l == web_origin(from))
        strcpy(out + l, "/");
}

/* ---- dates: RFC 6265bis 5.1.1 ---- */
static bool delimiter(int c)
{
    return c == 9 || (c >= 0x20 && c <= 0x2f) || (c >= 0x3b && c <= 0x40) || (c >= 0x5b && c <= 0x60) || (c >= 0x7b && c <= 0x7e);
}

/* min..max digits, then nothing or no digit.  -1: not so */
static int number(const char **p, const char *end, int min, int max)
{
    int v = 0, n = 0;
    for (; *p < end && n < max && digit(**p); (*p)++, n++)
        v = v * 10 + (**p - '0');
    return n < min || (*p < end && digit(**p)) ? -1 : v;
}

static bool clock_time(const char *p, const char *end, int *t)
{
    for (int i = 0; i < 3; i++) {
        if (i && (p >= end || *p++ != ':'))
            return false;
        if ((t[i] = number(&p, end, 1, 2)) < 0)
            return false;
    }
    return true;
}

i64 web_cookie_date(const char *s, size_t len)
{
    static const char months[] = "janfebmaraprmayjunjulaugsepoctnovdec";
    static const u8 days[] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int t[3] = { -1, 0, 0 }, day = -1, month = -1, year = -1;
    const char *end = s + len;
    while (s < end) {
        while (s < end && delimiter((u8)*s))
            s++;
        const char *w = s, *p = s;
        while (s < end && !delimiter((u8)*s))
            s++;
        int got[3], v;
        if (w == s)
            break;
        if (t[0] < 0 && clock_time(w, s, got)) {
            memcpy(t, got, sizeof t);
            continue;
        }
        if (day < 0 && (v = number(&p, s, 1, 2)) >= 0) {
            day = v;
            continue;
        }
        if (month < 0 && s - w >= 3) {
            for (int m = 0; m < 12 && month < 0; m++)
                if (!strncasecmp(w, months + m * 3, 3))
                    month = m;
            if (month >= 0)
                continue;
        }
        p = w;
        if (year < 0 && (v = number(&p, s, 2, 4)) >= 0)
            year = v;
    }
    if (year >= 70 && year <= 99)
        year += 1900;
    else if (year >= 0 && year <= 69)
        year += 2000;
    if (t[0] < 0 || day < 1 || month < 0 || year < 1601 || t[0] > 23 || t[1] > 59 || t[2] > 59 || day > days[month])
        return -1;
    bool leap = (year % 4 == 0 && year % 100) || year % 400 == 0;
    if (month == 1 && day == 29 && !leap)
        return -1;
    i64 y = year - (month < 2), era = y / 400, yoe = y - era * 400;
    i64 doy = (153 * ((month + 10) % 12) + 2) / 5 + day - 1;
    i64 at = (era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468) * 86400 + t[0] * 3600 + t[1] * 60 + t[2];
    return at < 0 ? 0 : at;
}

/* ---- the jar ---- */
web_jar_t *web_jar_new(void) { return calloc(1, sizeof(web_jar_t)); }

static void drop(web_jar_t *j, int i)
{
    j->changed |= j->v[i].expires != 0;
    j->bytes -= j->v[i].size;
    free(j->v[i].name);
    j->v[i] = j->v[--j->n];
    memset(&j->v[j->n], 0, sizeof j->v[0]);
}

void web_jar_free(web_jar_t *j)
{
    if (!j)
        return;
    while (j->n)
        drop(j, j->n - 1);
    free(j);
}

bool web_jar_changed(const web_jar_t *j) { return j->changed; }

static void expire(web_jar_t *j, i64 now)
{
    for (int i = j->n; i-- > 0;)
        if (j->v[i].expires && j->v[i].expires <= now)
            drop(j, i);
}

/* Is `host` the domain or below it?  "evilexample.com" is not below "example.com". */
static bool below(const char *host, const char *domain)
{
    size_t h = strlen(host), d = strlen(domain);
    return h >= d && !strcmp(host + h - d, domain) && (h == d || host[h - d - 1] == '.');
}

static bool domain_fits(const cookie_t *c, const char *host)
{
    return c->flags & HOST_ONLY ? !strcmp(host, c->domain) : below(host, c->domain);
}

static bool path_fits(const char *path, size_t n, const char *of)
{
    size_t l = strlen(of);
    return n >= l && !strncmp(path, of, l) && (n == l || of[l - 1] == '/' || path[l] == '/');
}

/* The path of an address, without its query. */
static size_t path_of(const char *url, const char **path)
{
    const char *p = url + web_origin(url);
    size_t n = strcspn(p, "?#");
    *path = n ? p : "/";
    return n ? n : 1;
}

/* Makes room: the one used longest ago goes; of those, one without Secure first if it is about one site. */
static void evict(web_jar_t *j, const char *site)
{
    int worst = -1;
    for (int i = 0; i < j->n; i++) {
        cookie_t *c = &j->v[i];
        if (site && strcmp(c->site, site))
            continue;
        if (worst >= 0) {
            bool a = site && (c->flags & SECURE), b = site && (j->v[worst].flags & SECURE);
            if (a != b ? a : c->used >= j->v[worst].used)
                continue;
        }
        worst = i;
    }
    if (worst >= 0)
        drop(j, worst);
}

/* Takes over c's strings (not its block).  Limits hold afterwards. */
static bool add(web_jar_t *j, const cookie_t *c)
{
    char site[HOST_MAX];
    size_t nd = strlen(c->domain), np = strlen(c->path), size = c->nname + c->nvalue + nd + np + 4;
    snprintf(site, sizeof site, "%s", web_owned(c->domain));
    int here = 0;
    for (int i = 0; i < j->n; i++)
        here += !strcmp(j->v[i].site, site);
    char *p = malloc(size);
    if (!p)
        return false;
    if (here >= WEB_COOKIES_SITE)
        evict(j, site);
    while (j->n && (j->n >= WEB_COOKIES_ALL || j->bytes + size > WEB_COOKIES_KB * 1024))
        evict(j, NULL);
    cookie_t *to = &j->v[j->n++];
    *to = *c;
    to->size = size;
    to->name = memcpy(p, c->name, c->nname);
    p[c->nname] = 0;
    p += c->nname + 1;
    to->value = memcpy(p, c->value, c->nvalue);
    p[c->nvalue] = 0;
    p += c->nvalue + 1;
    to->domain = memcpy(p, c->domain, nd + 1);
    to->site = to->domain + nd - strlen(site);
    to->path = memcpy(p + nd + 1, c->path, np + 1);
    j->bytes += size;
    j->changed |= c->expires != 0;
    return true;
}

static void trim(const char **s, size_t *n)
{
    while (*n && (**s == ' ' || **s == '\t'))
        (*s)++, (*n)--;
    while (*n && ((*s)[*n - 1] == ' ' || (*s)[*n - 1] == '\t'))
        (*n)--;
}

static bool is(const char *s, size_t n, const char *what) { return n == strlen(what) && !strncasecmp(s, what, n); }
static bool begins(const char *s, size_t n, const char *what) { return n >= strlen(what) && !strncasecmp(s, what, strlen(what)); }

static i64 max_age(const char *s, size_t n, i64 now)
{
    bool minus = n && *s == '-';
    i64 v = 0;
    for (size_t i = minus; i < n; i++) {
        if (!digit(s[i]))
            return -1;                   /* not a number: as if it was not there */
        v = CZ_MIN(v * 10 + (s[i] - '0'), LONGEST);
    }
    return n == (size_t)minus ? -1 : minus || !v ? 0 : now + v;
}

int web_cookie_rights(const char *url, const char *from, const char *method)
{
    return !from || web_same_owner(from, url) ? WEB_COOKIE_SAME_SITE : !strcmp(method, "GET") || !strcmp(method, "HEAD") ? 0 : WEB_COOKIE_POST;
}

bool web_jar_set(web_jar_t *j, const char *url, const char *line, size_t len, int flags, i64 now)
{
    char host[HOST_MAX], domain[HOST_MAX] = "", path[ATTR_MAX + 1] = "";
    bool https = !strncasecmp(url, "https:", 6), had_domain = false, had_path = false;
    if (strncasecmp(url, "http", 4) || !web_host(url, host, sizeof host))
        return false;
    for (size_t i = 0; i < len; i++)
        if (((u8)line[i] < 0x20 && line[i] != '\t') || line[i] == 0x7f)
            return false;                /* nothing that could end a header line */
    const char *semi = memchr(line, ';', len), *end = line + len;
    size_t pair = semi ? (size_t)(semi - line) : len;
    const char *eq = memchr(line, '=', pair);
    cookie_t c = { .name = (char *)line, .value = (char *)(eq ? eq + 1 : line), .nname = eq ? (size_t)(eq - line) : 0 };
    c.nvalue = pair - (eq ? c.nname + 1 : 0);
    trim((const char **)&c.name, &c.nname);
    trim((const char **)&c.value, &c.nvalue);
    if (!c.nname && (!c.nvalue || memchr(c.value, '=', c.nvalue) || begins(c.value, c.nvalue, "__secure-") || begins(c.value, c.nvalue, "__host-")))
        return false;                    /* without a name it would look like another one */
    if (c.nname + c.nvalue > WEB_COOKIE_MAX)
        return false;

    i64 expires = -1, age = -1;
    int same = LAX;
    for (const char *p = semi; p && p < end;) {
        const char *name = ++p, *next = memchr(p, ';', (size_t)(end - p));
        size_t all = (size_t)((next ? next : end) - p);
        const char *is_at = memchr(name, '=', all), *v = is_at ? is_at + 1 : name + all;
        size_t nn = is_at ? (size_t)(is_at - name) : all, nv = is_at ? all - nn - 1 : 0;
        trim(&name, &nn);
        trim(&v, &nv);
        p = next;
        if (nv > ATTR_MAX)
            continue;
        if (is(name, nn, "expires")) {
            i64 t = web_cookie_date(v, nv);
            if (t >= 0)
                expires = CZ_MIN(t, now + LONGEST);
        } else if (is(name, nn, "max-age")) {
            i64 t = max_age(v, nv, now);
            if (t >= 0)
                age = t;
        } else if (is(name, nn, "domain")) {
            if (nv && *v == '.')
                v++, nv--;
            if (nv >= sizeof domain)
                return false;
            for (size_t i = 0; i < nv; i++) {
                if ((u8)v[i] >= 0x80)
                    return false;
                domain[i] = (char)small(v[i]);
            }
            domain[nv] = 0;
            had_domain = nv > 0;
        } else if (is(name, nn, "path")) {
            had_path = nv && *v == '/';
            memcpy(path, v, nv);
            path[nv] = 0;
        } else if (is(name, nn, "secure")) {
            c.flags |= SECURE;
        } else if (is(name, nn, "httponly")) {
            c.flags |= HTTP_ONLY;
        } else if (is(name, nn, "samesite")) {
            same = is(v, nv, "none") ? 0 : is(v, nv, "strict") ? STRICT : LAX;
        }
    }
    c.flags |= same;
    if (age >= 0)
        expires = age;
    if (((c.flags & SECURE) && !https) || ((c.flags & HTTP_ONLY) && (flags & WEB_COOKIE_SCRIPT)) || (!same && !(c.flags & SECURE)))
        return false;
    if (had_domain && strcmp(domain, host)) {
        /* a name above this host that somebody owns: not "com", "co.jp" or "github.io", and nothing for a number */
        if (!below(host, domain) || web_owned(host) == host || !below(domain, web_owned(host)))
            return false;
    } else if (!had_domain || strlen(web_owned(host)) == strlen(host)) {
        /* The owned name itself may speak for what is below it, unless it is all there is ("localhost", "1.2.3.4", "co.jp"). */
        const char *dot = strchr(host, '.');
        bool doubt = !had_domain || !dot || host[0] == '[' || digit(host[strlen(host) - 1]);
        if (!doubt) {
            /* is it a suffix itself?  Then a name below it would belong to somebody else. */
            char probe[HOST_MAX + 2];
            snprintf(probe, sizeof probe, "x.%s", host);
            doubt = web_owned(probe) == probe;
        }
        if (doubt)
            c.flags |= HOST_ONLY;
    }
    if (c.flags & HOST_ONLY || !had_domain)
        snprintf(domain, sizeof domain, "%s", host);
    if (!had_path) {
        const char *p;
        size_t n = path_of(url, &p);
        while (n > 1 && p[n - 1] != '/')
            n--;
        n -= n > 1;                      /* "/a/b" has "/a" */
        if (n >= sizeof path)
            return false;
        memcpy(path, p, n);
        path[n] = 0;
    }
    if (begins(c.name, c.nname, "__secure-") && !(c.flags & SECURE))
        return false;
    if (begins(c.name, c.nname, "__host-") && (!(c.flags & SECURE) || had_domain || !had_path || strcmp(path, "/")))
        return false;
    c.domain = domain;
    c.path = path;
    c.expires = expires < 0 ? 0 : CZ_MAX(expires, 1);

    expire(j, now);
    c.born = c.used = ++j->count;
    for (int i = j->n; i-- > 0;) {
        cookie_t *o = &j->v[i];
        if (o->nname != c.nname || memcmp(o->name, c.name, c.nname))
            continue;
        /* http must not cover what https has set */
        if (!https && (o->flags & SECURE) && (below(o->domain, domain) || below(domain, o->domain)) && path_fits(path, strlen(path), o->path))
            return false;
        if (strcmp(o->domain, domain) || strcmp(o->path, path) || ((o->flags ^ c.flags) & HOST_ONLY))
            continue;
        if ((o->flags & HTTP_ONLY) && (flags & WEB_COOKIE_SCRIPT))
            return false;
        c.born = o->born;
        /* c may not fit into memory: then the old one is gone, which is what a full jar does too */
        drop(j, i);
    }
    return (c.expires && c.expires <= now) || add(j, &c);
}

size_t web_jar_get(web_jar_t *j, const char *url, int flags, i64 now, char *out, size_t cap)
{
    char host[HOST_MAX];
    const char *path;
    size_t np = path_of(url, &path), len = 0;
    bool https = !strncasecmp(url, "https:", 6);
    int order[WEB_COOKIES_SITE + 1], n = 0;
    if (cap)
        out[0] = 0;
    if (!cap || strncasecmp(url, "http", 4) || !web_host(url, host, sizeof host))
        return 0;
    expire(j, now);
    for (int i = 0; i < j->n && n < (int)CZ_ARRAY_SIZE(order); i++) {
        const cookie_t *c = &j->v[i];
        if (!domain_fits(c, host) || !path_fits(path, np, c->path) || ((c->flags & SECURE) && !https) ||
            ((c->flags & HTTP_ONLY) && (flags & WEB_COOKIE_SCRIPT)))
            continue;
        if (!(flags & WEB_COOKIE_SAME_SITE) && ((c->flags & STRICT) || ((c->flags & LAX) && (flags & WEB_COOKIE_POST))))
            continue;
        int at = n++;                    /* the longest paths first, then the oldest */
        for (; at; at--) {
            const cookie_t *o = &j->v[order[at - 1]];
            size_t a = strlen(o->path), b = strlen(c->path);
            if (a > b || (a == b && o->born < c->born))
                break;
            order[at] = order[at - 1];
        }
        order[at] = i;
    }
    u64 used = ++j->count;
    for (int i = 0; i < n; i++) {
        cookie_t *c = &j->v[order[i]];
        size_t need = (len ? 2 : 0) + c->nname + (c->nname ? 1 : 0) + c->nvalue;
        if (len + need + 1 > cap)
            continue;
        len += (size_t)snprintf(out + len, cap - len, "%s%s%s%s", len ? "; " : "", c->name, c->nname ? "=" : "", c->value);
        c->used = used;
    }
    return len;
}

int web_jar_forget(web_jar_t *j, const char *site)
{
    int gone = 0;
    for (int i = j->n; i-- > 0;)
        if (!site || below(j->v[i].domain, site)) {
            drop(j, i);
            gone++;
        }
    if (gone)
        j->changed = true;
    return gone;
}

bool web_jar_site(const web_jar_t *j, int nth, char *site, size_t n, int *count)
{
    for (int i = 0; i < j->n; i++) {
        const char *s = j->v[i].site;
        bool first = true;
        *count = 0;
        for (int k = 0; k < j->n; k++) {
            bool same = !strcmp(j->v[k].site, s);
            first &= !same || k >= i;
            *count += same;
        }
        if (first && !nth--) {
            snprintf(site, n, "%s", s);
            return true;
        }
    }
    return false;
}

/* ---- the file: a line for each cookie, its fields between tabs, tabs and "%" in them as "%09" and "%25" ---- */
static const char head[] = "czcookies 1\n";

static char *put(char *p, const char *s)
{
    for (; *s; s++) {
        if (*s == '%' || *s == '\t')
            p += sprintf(p, "%%%02d", *s == '%' ? 25 : 9);
        else
            *p++ = *s;
    }
    return p;
}

char *web_jar_save(web_jar_t *j, i64 now, size_t *len)
{
    int order[WEB_COOKIES_ALL], n = 0;
    expire(j, now);
    char *text = malloc(sizeof head + j->bytes * 3 + (size_t)j->n * 64), *p = text;
    if (!text)
        return NULL;
    p += sprintf(p, "%s", head);
    for (int i = 0; i < j->n; i++) {
        if (!j->v[i].expires)
            continue;
        int at = n++;
        for (; at && j->v[order[at - 1]].born > j->v[i].born; at--)
            order[at] = order[at - 1];
        order[at] = i;
    }
    for (int i = 0; i < n; i++) {
        const cookie_t *c = &j->v[order[i]];
        const char *const f[] = { c->domain, c->path, c->name, c->value };
        p += sprintf(p, "%lld\t%d", (long long)c->expires, c->flags);
        for (int k = 0; k < 4; k++) {
            *p++ = '\t';
            p = put(p, f[k]);
        }
        *p++ = '\n';
    }
    *p = 0;
    *len = (size_t)(p - text);
    j->changed = false;
    return text;
}

/* One field into s; false: it does not fit or holds what no cookie may. */
static bool field(const char **p, const char *end, char *s, size_t cap, size_t *n)
{
    *n = 0;
    for (; *p < end && **p != '\t'; (*p)++) {
        char c = **p;
        if (c == '%' && end - *p >= 3 && (!strncmp(*p, "%09", 3) || !strncmp(*p, "%25", 3))) {
            c = (*p)[1] == '0' ? '\t' : '%';
            *p += 2;
        } else if ((u8)c < 0x20 || c == 0x7f) {
            return false;
        }
        if (*n + 1 >= cap)
            return false;
        s[(*n)++] = c;
    }
    s[*n] = 0;
    *p += *p < end;
    return true;
}

void web_jar_load(web_jar_t *j, const char *text, size_t len, i64 now)
{
    const char *end = text + len;
    if (len < sizeof head - 1 || memcmp(text, head, sizeof head - 1))
        return;
    char *name = malloc(2 * (WEB_COOKIE_MAX + 1)), num[24], domain[HOST_MAX], path[ATTR_MAX + 1];
    if (!name)
        return;
    int left = WEB_COOKIES_ALL;
    for (const char *p = text + sizeof head - 1; p < end && left--;) {
        const char *nl = memchr(p, '\n', (size_t)(end - p)), *q = p;
        if (!nl)
            break;                       /* cut off */
        cookie_t c = { .name = name, .value = name + WEB_COOKIE_MAX + 1, .domain = domain, .path = path };
        size_t n, nd, np;
        bool ok = field(&q, nl, num, sizeof num, &n) && n;
        c.expires = CZ_MIN(strtoll(num, NULL, 10), now + LONGEST);
        ok = ok && field(&q, nl, num, sizeof num, &n) && n;
        c.flags = (int)strtol(num, NULL, 10) & 31;
        ok = ok && field(&q, nl, domain, sizeof domain, &nd) && nd && field(&q, nl, path, sizeof path, &np) && path[0] == '/' &&
             field(&q, nl, c.name, WEB_COOKIE_MAX + 1, &c.nname) && field(&q, nl, c.value, WEB_COOKIE_MAX + 1, &c.nvalue) && q == nl &&
             c.nname + c.nvalue <= WEB_COOKIE_MAX && !memchr(c.name, ';', c.nname) && !memchr(c.value, ';', c.nvalue);
        p = nl + 1;
        if (!ok || c.expires <= now)
            continue;
        c.born = c.used = ++j->count;
        add(j, &c);
    }
    free(name);
    j->changed = false;
}
#endif
