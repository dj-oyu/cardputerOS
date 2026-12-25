/* .m3u / .m3u8 playlists (portable: built by tests/host/music as well).
 *
 * One entry per line; blank lines and lines starting with '#' are skipped,
 * except "#EXTINF:<seconds>,<title>", whose title is handed to the callback
 * with the next entry.  A UTF-8 byte order mark, CR LF line ends and
 * backslashes (playlists written on Windows) are accepted.  An entry is
 *   - a path relative to the playlist's folder ("Album/01 x.mp3", "../y.flac"),
 *   - an absolute path: "/sd/music/x.mp3" as it is; "/music/x.mp3" (the card
 *     seen from a PC) and "C:\Music\x.mp3" (drive letter dropped) are tried
 *     under /sd as well,
 *   - a file:// URL (percent-decoded, then as above).
 * Other URLs (http://, ...) are skipped: there is no streaming.  Whether a
 * candidate exists is the caller's question (the exists callback), so this
 * file touches no file system.                                             */
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include "m3u.h"

/* Collapse "//", "/./" and "/../" in an absolute path, in place. */
static void normalise(char *p)
{
    char *out = p, *s = p;
    while (*s) {
        while (*s == '/')
            s++;
        if (!*s)
            break;
        char *e = s;
        while (*e && *e != '/')
            e++;
        size_t n = (size_t)(e - s);
        if (n == 1 && s[0] == '.') {
            /* skip */
        } else if (n == 2 && s[0] == '.' && s[1] == '.') {
            while (out > p && *--out != '/')
                ;
        } else {
            *out++ = '/';
            memmove(out, s, n);
            out += n;
        }
        s = e;
    }
    if (out == p)
        *out++ = '/';
    *out = 0;
}

static int hexv(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void percent_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        int a, b;
        if (*s == '%' && (a = hexv(s[1])) >= 0 && (b = hexv(s[2])) >= 0) {
            *o++ = (char)(a << 4 | b);
            s += 2;
        } else {
            *o++ = *s;
        }
    }
    *o = 0;
}

static bool has_scheme(const char *s)
{
    if (!isalpha((unsigned char)*s))
        return false;
    const char *p = s;
    while (isalnum((unsigned char)*p) || *p == '+' || *p == '-' || *p == '.')
        p++;
    return p - s >= 2 && p[0] == ':' && p[1] == '/' && p[2] == '/';
}

static bool try_path(char *out, size_t n, const char *a, const char *b, const m3u_cb_t *cb)
{
    int l = snprintf(out, n, "%s%s%s", a, a[0] && b[0] && b[0] != '/' ? "/" : "", b);
    if (l <= 0 || (size_t)l >= n)
        return false;
    normalise(out);
    return !cb->exists || cb->exists(cb->ctx, out);
}

int czp_m3u_resolve(const char *entry, const char *base_dir, char *out, size_t n, const m3u_cb_t *cb)
{
    char e[CZP_M3U_PATH];
    if (strlen(entry) >= sizeof(e))
        return -1;
    strcpy(e, entry);
    for (char *p = e; *p; p++)
        if (*p == '\\')
            *p = '/';
    if (!strncasecmp(e, "file://", 7)) {
        char *p = e + 7;
        if (strncasecmp(p, "localhost/", 10) == 0)
            p += 9;
        percent_decode(p);
        if (p[0] == '/' && isalpha((unsigned char)p[1]) && p[2] == ':')   /* file:///C:/x */
            p++;
        memmove(e, p, strlen(p) + 1);
    } else if (has_scheme(e)) {
        return -1;                                     /* http:// etc. */
    }
    char *p = e;
    bool drive = isalpha((unsigned char)p[0]) && p[1] == ':';
    if (drive)
        p += 2;                                         /* "C:/Music/x.mp3" */
    if (p[0] != '/')
        return try_path(out, n, drive ? "/sd" : base_dir, p, cb) ? 0 : -1;
    if (!drive && try_path(out, n, "", p, cb))
        return 0;
    if (strncmp(p, "/sd/", 4) && try_path(out, n, "/sd", p, cb))
        return 0;
    /* a path from another machine ("/home/me/Music/Artist/Album/01.mp3"):
     * its last components below the playlist's folder */
    const char *q = p + 1;
    while ((q = strchr(q, '/')) != NULL) {
        q++;
        if (*q && try_path(out, n, base_dir, q, cb))
            return 0;
    }
    return -1;
}

int czp_m3u_parse(const char *text, size_t len, const char *base_dir, const m3u_cb_t *cb)
{
    const char *s = text, *end = text + len;
    if (len >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF)
        s += 3;
    char line[CZP_M3U_PATH], title[CZP_M3U_TITLE], path[CZP_M3U_PATH];
    title[0] = 0;
    int count = 0;
    while (s < end) {
        const char *e = memchr(s, '\n', (size_t)(end - s));
        if (!e)
            e = end;
        const char *a = s, *b = e;
        s = e < end ? e + 1 : end;
        while (a < b && (*a == ' ' || *a == '\t'))
            a++;
        while (b > a && (b[-1] == '\r' || b[-1] == ' ' || b[-1] == '\t'))
            b--;
        if (a == b)
            continue;
        if ((size_t)(b - a) >= sizeof(line)) {
            title[0] = 0;
            continue;
        }
        memcpy(line, a, (size_t)(b - a));
        line[b - a] = 0;
        if (line[0] == '#') {
            if (!strncasecmp(line, "#EXTINF:", 8)) {
                const char *c = strchr(line + 8, ',');
                snprintf(title, sizeof(title), "%s", c ? c + 1 : "");
            }
            continue;
        }
        if (czp_m3u_resolve(line, base_dir, path, sizeof(path), cb) == 0) {
            int r = cb->entry ? cb->entry(cb->ctx, path, title) : 0;
            if (r < 0)
                return r;
            count++;
            if (r > 0)
                break;
        } else if (cb->skipped) {
            cb->skipped(cb->ctx, line);
        }
        title[0] = 0;
    }
    return count;
}
