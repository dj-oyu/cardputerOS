/* The release index of online updates: parsing and file names (portable:
 * compiled into the kernel and into tests/host/update).
 *
 *   # CardputerOS release index
 *   format = 1
 *   os.version = 0.2
 *   os.build = 0123456789abcdef
 *   os.file = cardputeros-0.2-update.czu
 *   os.size = 2887696
 *   os.sha256 = <64 hex digits>
 *   os.time = 1766400000
 *   app.hello.title = Hello
 *   app.hello.abi = 1
 *   app.hello.file = hello.elf
 *   app.hello.size = 9876
 *   app.hello.sha256 = <64 hex digits>
 *
 * Unknown keys are ignored (later formats may add some); an entry without its
 * file, size or SHA-256 is dropped.  Files are names next to the index, or
 * http(s) URLs. */
#include <cz/update.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static void err(char *buf, size_t n, const char *msg, int line)
{
    if (buf && n && line)
        snprintf(buf, n, "index line %d: %s", line, msg);
    else if (buf && n)
        snprintf(buf, n, "index: %s", msg);
}

static int hexval(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static bool parse_sha(const char *v, u8 out[32])
{
    if (strlen(v) != 64)
        return false;
    for (int i = 0; i < 32; i++) {
        int h = hexval(v[2 * i]), l = hexval(v[2 * i + 1]);
        if (h < 0 || l < 0)
            return false;
        out[i] = (u8)(h << 4 | l);
    }
    return true;
}

static bool parse_u64(const char *v, u64 *out)
{
    if (!*v)
        return false;
    u64 x = 0;
    for (; *v; v++) {
        if (*v < '0' || *v > '9' || x > (~0ull - 9) / 10)
            return false;
        x = x * 10 + (u64)(*v - '0');
    }
    *out = x;
    return true;
}

static bool valid_id(const char *s, size_t n)
{
    if (!n || n >= sizeof(((cz_ota_app_t *)0)->id))
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return true;
}

static bool is_url(const char *s)
{
    return !strncmp(s, "https://", 8) || !strncmp(s, "http://", 7);
}

bool cz_ota_local_name(const char *file, char *out, size_t n)
{
    const char *b = file;
    if (is_url(file)) {
        const char *q = strpbrk(file, "?#");
        size_t len = q ? (size_t)(q - file) : strlen(file);
        b = file;
        for (size_t i = 0; i < len; i++)
            if (file[i] == '/')
                b = file + i + 1;
        len -= (size_t)(b - file);
        if (!len || len >= n)
            return false;
        memcpy(out, b, len);
        out[len] = 0;
    } else {
        if (strchr(file, '/') || strchr(file, '\\') || strlen(file) >= n)
            return false;
        strcpy(out, file);
    }
    if (!out[0] || !strcmp(out, ".") || !strcmp(out, "..") || out[0] == '.')
        return false;
    for (const char *p = out; *p; p++)
        if ((unsigned char)*p < 0x20 || strchr(":*?\"<>|", *p))
            return false;
    return true;
}

int cz_ota_file_url(const char *index_url, const char *file, char *out, size_t n)
{
    int w;
    if (is_url(file)) {
        w = snprintf(out, n, "%s", file);
    } else {
        const char *slash = strrchr(index_url, '/');
        const char *host = strstr(index_url, "://");
        if (!slash || !host || slash < host + 3)
            return -CZ_EINVAL;
        w = snprintf(out, n, "%.*s%s", (int)(slash - index_url + 1), index_url, file);
    }
    return w < 0 || (size_t)w >= n ? -CZ_ENOSPC : 0;
}

static cz_ota_app_t *app_for(cz_ota_index_t *ix, const char *id, size_t n)
{
    for (int i = 0; i < ix->napps; i++)
        if (strlen(ix->apps[i].id) == n && !memcmp(ix->apps[i].id, id, n))
            return &ix->apps[i];
    if (ix->napps >= CZ_OTA_MAX_APPS)
        return NULL;
    cz_ota_app_t *a = &ix->apps[ix->napps++];
    memset(a, 0, sizeof(*a));
    memcpy(a->id, id, n);
    a->abi = -1;
    return a;
}

/* app fields seen, to drop incomplete entries */
#define F_FILE 1
#define F_SIZE 2
#define F_SHA  4

int cz_ota_parse(const char *text, size_t len, cz_ota_index_t *ix, char *ebuf, size_t elen)
{
    char url[sizeof(ix->url)];
    memcpy(url, ix->url, sizeof(url));
    memset(ix, 0, sizeof(*ix));
    memcpy(ix->url, url, sizeof(url));
    int os_seen = 0, format = 0, lineno = 0;
    u8 app_seen[CZ_OTA_MAX_APPS] = { 0 };
    size_t i = 0;
    while (i < len) {
        size_t s = i;
        while (i < len && text[i] != '\n')
            i++;
        size_t e = i++;
        lineno++;
        if (e > s && text[e - 1] == '\r')
            e--;
        char line[300];
        if (e - s >= sizeof(line)) {
            err(ebuf, elen, "line too long", lineno);
            return -CZ_EINVAL;
        }
        memcpy(line, text + s, e - s);
        line[e - s] = 0;
        char *k = line;
        while (*k == ' ' || *k == '\t')
            k++;
        if (!*k || *k == '#')
            continue;
        char *eq = strchr(k, '=');
        if (!eq) {
            err(ebuf, elen, "no '='", lineno);
            return -CZ_EINVAL;
        }
        char *v = eq + 1;
        do
            *eq-- = 0;
        while (eq >= k && (*eq == ' ' || *eq == '\t'));
        while (*v == ' ' || *v == '\t')
            v++;
        for (char *t = v + strlen(v); t > v && (t[-1] == ' ' || t[-1] == '\t');)
            *--t = 0;
        bool ok = true;
        if (!strcmp(k, "format")) {
            format = atoi(v);
        } else if (!strncmp(k, "os.", 3)) {
            const char *f = k + 3;
            if (!strcmp(f, "version"))
                ok = snprintf(ix->version, sizeof(ix->version), "%s", v) < (int)sizeof(ix->version);
            else if (!strcmp(f, "build")) {
                ok = strlen(v) == 16;
                for (const char *p = v; ok && *p; p++)
                    ok = hexval(*p) >= 0;
                if (ok)
                    strcpy(ix->build, v);
                os_seen |= ok ? 8 : 0;
            } else if (!strcmp(f, "file")) {
                char name[96];
                ok = strlen(v) < sizeof(ix->file) && cz_ota_local_name(v, name, sizeof(name));
                if (ok)
                    strcpy(ix->file, v);
                os_seen |= ok ? F_FILE : 0;
            } else if (!strcmp(f, "size")) {
                ok = parse_u64(v, &ix->size);
                os_seen |= ok ? F_SIZE : 0;
            } else if (!strcmp(f, "sha256")) {
                ok = parse_sha(v, ix->sha256);
                os_seen |= ok ? F_SHA : 0;
            } else if (!strcmp(f, "time")) {
                ok = parse_u64(v, &ix->time);
            }
        } else if (!strncmp(k, "app.", 4)) {
            const char *id = k + 4, *dot = strrchr(id, '.');
            if (!dot || !valid_id(id, (size_t)(dot - id))) {
                err(ebuf, elen, "bad app id", lineno);
                return -CZ_EINVAL;
            }
            cz_ota_app_t *a = app_for(ix, id, (size_t)(dot - id));
            if (!a)
                continue;                              /* more apps than we keep */
            int ai = (int)(a - ix->apps);
            const char *f = dot + 1;
            if (!strcmp(f, "title")) {
                snprintf(a->title, sizeof(a->title), "%s", v);
            } else if (!strcmp(f, "file")) {
                char name[96];
                ok = strlen(v) < sizeof(a->file) && cz_ota_local_name(v, name, sizeof(name)) &&
                     strlen(name) > 4 && !strcmp(name + strlen(name) - 4, ".elf");
                if (ok)
                    strcpy(a->file, v);
                app_seen[ai] |= ok ? F_FILE : 0;
            } else if (!strcmp(f, "size")) {
                ok = parse_u64(v, &a->size);
                app_seen[ai] |= ok ? F_SIZE : 0;
            } else if (!strcmp(f, "sha256")) {
                ok = parse_sha(v, a->sha256);
                app_seen[ai] |= ok ? F_SHA : 0;
            } else if (!strcmp(f, "abi")) {
                a->abi = atoi(v);
            }
        }
        if (!ok) {
            char m[80];
            snprintf(m, sizeof(m), "bad value for %.40s", k);
            err(ebuf, elen, m, lineno);
            return -CZ_EINVAL;
        }
    }
    if (format != 1) {
        err(ebuf, elen, format ? "unknown format (a newer index?)" : "not a CardputerOS index (no format line)", 0);
        return -CZ_EINVAL;
    }
    ix->os_valid = (os_seen & (F_FILE | F_SIZE | F_SHA | 8)) == (F_FILE | F_SIZE | F_SHA | 8);
    /* drop incomplete apps, keep the order */
    int n = 0;
    for (int k = 0; k < ix->napps; k++) {
        if ((app_seen[k] & (F_FILE | F_SIZE | F_SHA)) != (F_FILE | F_SIZE | F_SHA))
            continue;
        if (!ix->apps[k].title[0])
            snprintf(ix->apps[k].title, sizeof(ix->apps[k].title), "%s", ix->apps[k].id);
        ix->apps[n++] = ix->apps[k];
    }
    ix->napps = n;
    return 0;
}
