/* The file and the address of the inference server: infer_cfg.h. */
#if defined(CZ_ZCLAW) || defined(AK_HOST_TEST)
#include "infer_cfg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *space(const char *s) { return s + strspn(s, " \t\r\n"); }

/* The string at s into out (NULL: skip it).  The end, or NULL. */
static const char *text(const char *s, char *out, size_t n)
{
    size_t at = 0;
    if (*s++ != '"') return NULL;
    while (*s != '"') {
        char u[4];
        int len = 1;
        if ((u8)*s < 32) return NULL;
        if (*s != '\\') u[0] = *s++;
        else {
            static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
            const char *e = s[1] ? strchr(from, s[1]) : NULL;
            if (e) { u[0] = to[e - from]; s += 2; }
            else if (s[1] == 'u') {
                char hex[5] = { 0 };
                for (int i = 0; i < 4; i++) {
                    if (!s[2 + i] || !strchr("0123456789abcdefABCDEF", s[2 + i])) return NULL;
                    hex[i] = s[2 + i];
                }
                const u32 c = (u32)strtoul(hex, NULL, 16);
                if (!c || (c >= 0xd800 && c < 0xe000)) return NULL;
                if (c < 0x80) u[0] = (char)c;
                else if (c < 0x800) { u[0] = (char)(0xc0 | c >> 6); u[1] = (char)(0x80 | (c & 63)); len = 2; }
                else { u[0] = (char)(0xe0 | c >> 12); u[1] = (char)(0x80 | (c >> 6 & 63)); u[2] = (char)(0x80 | (c & 63)); len = 3; }
                s += 6;
            } else return NULL;
        }
        if (out) {
            if (at + (size_t)len >= n) return NULL;
            memcpy(out + at, u, (size_t)len);
            at += (size_t)len;
        }
    }
    if (out) out[at] = 0;
    return s + 1;
}

/* Skips any value. */
static const char *skip(const char *s)
{
    int depth = 0;
    do {
        s = space(s);
        if (*s == '"') { if (!(s = text(s, NULL, 0))) return NULL; }
        else if (*s == '{' || *s == '[') { depth++; s++; continue; }
        else if (*s == '}' || *s == ']') { if (!depth--) return NULL; s++; }
        else if (depth && (*s == ',' || *s == ':')) { s++; continue; }
        else {
            const size_t n = strcspn(s, ",:]}[{\" \t\r\n");
            if (!n) return NULL;
            s += n;
        }
    } while (depth);
    return s;
}

int infer_parse(const char *json, infer_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    const char *s = space(json);
    if (*s++ != '{') return -1;
    s = space(s);
    if (*s == '}') return *space(s + 1) ? -1 : 0;
    for (;;) {
        char name[32];
        const char *start = s = space(s), *v = text(s, NULL, 0);
        if (!v) return -1;
        if (!text(s, name, sizeof(name))) name[0] = 0;
        v = space(v);
        if (*v++ != ':') return -1;
        v = space(v);
        char *to = !strcmp(name, "name") ? c->name : !strcmp(name, "server") ? c->server : !strcmp(name, "url") ? c->url : !strcmp(name, "model") ? c->model : !strcmp(name, "key") ? c->key :
                   !strcmp(name, "effort") ? c->effort : NULL;
        bool *flag = !strcmp(name, "images") ? &c->images : !strcmp(name, "privateTest") ? &c->plain :
                     !strcmp(name, "stateless") ? &c->stateless : NULL;
        if (to) s = text(v, to, to == c->name ? sizeof(c->name) : to == c->server ? sizeof(c->server) : to == c->model ? sizeof(c->model) : to == c->effort ? sizeof(c->effort) : sizeof(c->url));
        else if (!(s = skip(v))) return -1;
        else if (flag) *flag = !strncmp(v, "true", 4);
        else {
            const size_t at = strlen(c->other), n = (size_t)(s - start);
            if (at + n + 2 > sizeof(c->other)) return -1;
            c->other[at] = ',';
            memcpy(c->other + at + 1, start, n);
            c->other[at + 1 + n] = 0;
        }
        if (!s) return -1;
        s = space(s);
        if (*s == '}') return *space(s + 1) ? -1 : 0;
        if (*s++ != ',') return -1;
    }
}

typedef struct { char *p, *end; bool full; } out_t;
static void put(out_t *o, const char *s)
{
    const size_t n = strlen(s);
    if (n >= (size_t)(o->end - o->p)) { o->full = true; return; }
    memcpy(o->p, s, n + 1);
    o->p += n;
}
static void put_text(out_t *o, const char *name, const char *s)
{
    put(o, name);
    for (; *s; s++) {
        char b[8] = { *s, 0 };
        if (*s == '"' || *s == '\\') snprintf(b, sizeof(b), "\\%c", *s);
        else if ((u8)*s < 32) snprintf(b, sizeof(b), "\\u%04x", *s);
        put(o, b);
    }
    put(o, "\"");
}

int infer_format(const infer_cfg_t *c, char *out, size_t n)
{
    out_t o = { out, out + n, false };
    if (c->server[0]) {
        put_text(&o, "{\"server\":\"", c->server);
        put(&o, "}\n");
        return o.full ? -1 : 0;
    }
    put_text(&o, "{\"name\":\"", c->name);
    put_text(&o, ",\"url\":\"", c->url);
    put_text(&o, ",\"model\":\"", c->model);
    if (c->key[0]) put_text(&o, ",\"key\":\"", c->key);
    if (c->effort[0]) put_text(&o, ",\"effort\":\"", c->effort);
    if (c->images) put(&o, ",\"images\":true");
    if (c->stateless) put(&o, ",\"stateless\":true");
    if (c->plain) put(&o, ",\"privateTest\":true");
    put(&o, c->other);
    put(&o, "}\n");
    return o.full ? -1 : 0;
}

const infer_service_t infer_services[INFER_SERVICES] = {
    { "openai", "OpenAI", "api.openai.com", "/v1", "約30日", INFER_RESPONSES, true, false },
    { "anthropic", "Anthropic", "api.anthropic.com", "/v1", "最長1時間", INFER_MESSAGES, true, true },
    { "gemini", "Google Gemini", "generativelanguage.googleapis.com", "/v1beta", "無料枠で1日、有料枠で55日", INFER_INTERACTIONS, true, true },
    { "openrouter", "OpenRouter", "openrouter.ai", "/api/v1", NULL, INFER_CHAT, false, false },
};
static const char *const tails[INFER_APIS] = { "/chat/completions", "/responses", "/messages", "/interactions" };

static bool ends(const char *s, const char *tail)
{
    const size_t n = strlen(s), t = strlen(tail);
    return n >= t && !strcmp(s + n - t, tail);
}
static int api_of(const char *path)
{
    for (int i = 0; i < INFER_APIS; i++) if (ends(path, tails[i])) return i;
    return -1;
}
int infer_api(const char *url) { return CZ_MAX(api_of(url), 0); }
void infer_set_api(infer_cfg_t *c, int api)
{
    const int from = api_of(c->url);
    if (from < 0) return;
    const size_t at = strlen(c->url) - strlen(tails[from]);
    if (at + strlen(tails[api]) < sizeof(c->url)) strcpy(c->url + at, tails[api]);
}

const infer_service_t *infer_service(const char *url)
{
    char host[200];
    infer_host(url, host, sizeof(host));
    for (int i = 0; i < INFER_SERVICES; i++) if (!strcmp(host, infer_services[i].host)) return &infer_services[i];
    return NULL;
}

void infer_id(const char *name, char *out, size_t n)
{
    size_t at = 0;
    for (; *name && at + 1 < n; name++) {
        const char c = *name;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out[at++] = c;
        else if (c >= 'A' && c <= 'Z') out[at++] = (char)(c + 32);
        else if (at && out[at - 1] != '-') out[at++] = '-';
    }
    while (at && out[at - 1] == '-') at--;
    out[at] = 0;
    if (!at) snprintf(out, n, "server");
}

bool infer_id_ok(const char *id)
{
    static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-";
    const size_t n = strlen(id);
    return n && n < 48 && strspn(id, letters) == n && !strchr("._-", *id);
}

int infer_url(const char *typed, int api, char *out, size_t n)
{
    char s[200];
    typed = space(typed);
    size_t len = strcspn(typed, " \t\r\n");
    if (*space(typed + len) || !len || len >= sizeof(s)) return -1;
    memcpy(s, typed, len);
    s[len] = 0;
    for (const char *p = s; *p; p++) if ((u8)*p <= 32 || (u8)*p > 126 || strchr("?#@\"\\<>", *p)) return -1;
    while (len && s[len - 1] == '/') s[--len] = 0;
    const char *host = s, *scheme = "";
    if (!strncmp(s, "http://", 7)) host += 7;
    else if (!strncmp(s, "https://", 8)) host += 8;
    else if (strstr(s, "://")) return -1;
    const size_t name = strcspn(host, "/"), bare = strcspn(host, ":/");
    if (!bare || strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != bare) return -1;
    if (host[bare] == ':') {
        const size_t digits = strspn(host + bare + 1, "0123456789");
        const int port = atoi(host + bare + 1);
        if (!digits || digits > 5 || bare + 1 + digits != name || port < 1 || port > 65535) return -1;
    }
    /* Without a scheme: a server at home has a number, a port, a one-word name or .local. */
    if (host == s)
        scheme = strspn(host, "0123456789.") == bare || host[bare] == ':' || !memchr(host, '.', bare) ||
                 (bare > 6 && !memcmp(host + bare - 6, ".local", 6)) ? "http://" : "https://";
    const char *path = host + name, *base = *path ? "" : "/v1";
    for (int i = 0; i < INFER_SERVICES; i++) {
        const infer_service_t *v = &infer_services[i];
        if (strlen(v->host) != name || memcmp(host, v->host, name)) continue;
        if (!*path || api_of(path) < 0) api = v->api;
        if (!*path) base = v->path;
    }
    return (size_t)snprintf(out, n, "%s%s%s%s", scheme, s, base, api_of(path) < 0 ? tails[api] : "") < n ? 0 : -1;
}

static size_t server(const char *url)
{
    const char *s = strstr(url, "://");
    return s ? (size_t)(s + 3 - url) + strcspn(s + 3, "/") : 0;
}

void infer_host(const char *url, char *out, size_t n)
{
    const char *s = strstr(url, "://");
    s = s ? s + 3 : url;
    snprintf(out, n, "%.*s", (int)strcspn(s, "/"), s);
}

bool infer_same_server(const char *a, const char *b)
{
    return server(a) == server(b) && !strncmp(a, b, server(a));
}
#endif
