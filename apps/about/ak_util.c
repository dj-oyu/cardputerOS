/* appkit portable helpers: formatting, calendar, paths, text layout.
 * No dependencies besides string.h/stdio.h so it builds on the host too
 * (tests/host/apps).                                                        */
#include "appkit.h"
#include <string.h>
#include <stdio.h>
#include <ctype.h>

/* ---------------------------------------------------------------- format -- */
void ak_fmt_size(char *out, size_t n, u64 bytes)
{
    static const char *const units[] = { "B", "KiB", "MiB", "GiB", "TiB" };
    if (bytes < 1024) {
        snprintf(out, n, "%u B", (unsigned)bytes);
        return;
    }
    int u = 0;
    u64 div = 1;
    while (u < 4 && bytes >= div * 1024) {
        div *= 1024;
        u++;
    }
    u64 tenths = (bytes * 10 + div / 2) / div;
    if (tenths < 100)
        snprintf(out, n, "%u.%u %s", (unsigned)(tenths / 10), (unsigned)(tenths % 10), units[u]);
    else
        snprintf(out, n, "%u %s", (unsigned)((tenths + 5) / 10), units[u]);
}

void ak_fmt_duration(char *out, size_t n, u64 s)
{
    if (s < 60)
        snprintf(out, n, "%us", (unsigned)s);
    else if (s < 3600)
        snprintf(out, n, "%um %02us", (unsigned)(s / 60), (unsigned)(s % 60));
    else if (s < 86400)
        snprintf(out, n, "%uh %02um", (unsigned)(s / 3600), (unsigned)(s / 60 % 60));
    else
        snprintf(out, n, "%ud %02uh", (unsigned)(s / 86400), (unsigned)(s / 3600 % 24));
}

void ak_fmt_uptime(char *out, size_t n, u64 s)
{
    unsigned d = (unsigned)(s / 86400), h = (unsigned)(s / 3600 % 24);
    unsigned m = (unsigned)(s / 60 % 60), sec = (unsigned)(s % 60);
    if (d)
        snprintf(out, n, "%ud %02u:%02u:%02u", d, h, m, sec);
    else
        snprintf(out, n, "%02u:%02u:%02u", h, m, sec);
}

void ak_fmt_tz(char *out, size_t n, int tz)
{
    if (tz == 0) {
        snprintf(out, n, "UTC");
        return;
    }
    int a = tz < 0 ? -tz : tz;
    snprintf(out, n, "UTC%c%02d:%02d", tz < 0 ? '-' : '+', a / 60, a % 60);
}

/* -------------------------------------------------------------- calendar -- */
static i64 days_from_civil(i64 y, int m, int d)
{
    y -= m <= 2;
    i64 era = (y >= 0 ? y : y - 399) / 400;
    i64 yoe = y - era * 400;
    i64 doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    i64 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void ak_time_split(i64 t, ak_tm_t *tm)
{
    i64 days = t / 86400, rem = t % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    tm->hour = (int)(rem / 3600);
    tm->min = (int)(rem / 60 % 60);
    tm->sec = (int)(rem % 60);
    tm->wday = (int)(((days % 7) + 7 + 4) % 7);      /* 1970-01-01 was a Thursday */
    i64 z = days + 719468;
    i64 era = (z >= 0 ? z : z - 146096) / 146097;
    i64 doe = z - era * 146097;
    i64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    i64 y = yoe + era * 400;
    i64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    i64 mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y += m <= 2;
    tm->year = (int)y;
    tm->mon = m;
    tm->mday = d;
    tm->yday = (int)(days - days_from_civil(y, 1, 1));
}

i64 ak_time_make(const ak_tm_t *tm)
{
    return days_from_civil(tm->year, tm->mon, tm->mday) * 86400 + tm->hour * 3600 + tm->min * 60 + tm->sec;
}

static const char *const wday_full[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday",
                                         "Friday", "Saturday" };
static const char *const mon_full[] = { "January", "February", "March", "April", "May", "June", "July",
                                        "August", "September", "October", "November", "December" };
static const char *const wday_short[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const mon_short[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep",
                                         "Oct", "Nov", "Dec" };

const char *ak_wday_name(int wday, bool full)
{
    if (wday < 0 || wday > 6)
        return "?";
    return full ? wday_full[wday] : wday_short[wday];
}

const char *ak_month_name(int mon, bool full)
{
    if (mon < 1 || mon > 12)
        return "?";
    return full ? mon_full[mon - 1] : mon_short[mon - 1];
}

static int days_in_month(int y, int m)
{
    static const u8 dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0))
        return 29;
    return dm[m - 1];
}

static const char *parse_num(const char *s, int digits_min, int digits_max, int *out)
{
    int v = 0, n = 0;
    while (*s >= '0' && *s <= '9' && n < digits_max) {
        v = v * 10 + (*s++ - '0');
        n++;
    }
    if (n < digits_min)
        return NULL;
    *out = v;
    return s;
}

int ak_parse_datetime(const char *s, ak_tm_t *tm)
{
    ak_tm_t t = *tm;
    while (*s == ' ')
        s++;
    const char *p = s;
    int a;
    /* Date part? */
    if ((p = parse_num(s, 4, 4, &a)) && *p == '-') {
        t.year = a;
        if (!(p = parse_num(p + 1, 1, 2, &t.mon)) || *p != '-')
            return -CZ_EINVAL;
        if (!(p = parse_num(p + 1, 1, 2, &t.mday)))
            return -CZ_EINVAL;
        while (*p == ' ' || *p == 'T')
            p++;
        s = p;
        if (!*s) {
            t.hour = t.min = t.sec = 0;
            goto check;
        }
    }
    if (!(p = parse_num(s, 1, 2, &t.hour)) || *p != ':')
        return -CZ_EINVAL;
    if (!(p = parse_num(p + 1, 2, 2, &t.min)))
        return -CZ_EINVAL;
    t.sec = 0;
    if (*p == ':' && !(p = parse_num(p + 1, 2, 2, &t.sec)))
        return -CZ_EINVAL;
    while (*p == ' ')
        p++;
    if (*p)
        return -CZ_EINVAL;
check:
    if (t.year < 1970 || t.year > 2199 || t.mon < 1 || t.mon > 12 || t.mday < 1 ||
        t.mday > days_in_month(t.year, t.mon) || t.hour > 23 || t.min > 59 || t.sec > 59)
        return -CZ_EINVAL;
    ak_time_split(ak_time_make(&t), tm);
    return 0;
}

int ak_rssi_bars(int rssi)
{
    if (rssi >= 0)
        return 0;
    if (rssi >= -55)
        return 4;
    if (rssi >= -66)
        return 3;
    if (rssi >= -77)
        return 2;
    if (rssi >= -88)
        return 1;
    return 0;
}

/* ----------------------------------------------------------------- paths -- */
const char *ak_basename(const char *path)
{
    const char *s = strrchr(path, '/');
    if (!s)
        return path;
    if (s[1] == 0)
        return s == path ? path : s + 1;   /* "/" stays "/" */
    return s + 1;
}

void ak_dirname(char *out, size_t n, const char *path)
{
    const char *s = strrchr(path, '/');
    if (!s || s == path) {
        snprintf(out, n, "/");
        return;
    }
    size_t l = (size_t)(s - path);
    if (l >= n)
        l = n - 1;
    memcpy(out, path, l);
    out[l] = 0;
}

int ak_path_join(char *out, size_t n, const char *dir, const char *name)
{
    size_t dl = strlen(dir);
    int r;
    if (dl && dir[dl - 1] == '/')
        r = snprintf(out, n, "%s%s", dir, name);
    else
        r = snprintf(out, n, "%s/%s", dir, name);
    return (r < 0 || (size_t)r >= n) ? -CZ_EINVAL : 0;
}

const char *ak_ext(const char *path)
{
    const char *b = ak_basename(path);
    const char *d = strrchr(b, '.');
    if (!d || d == b)
        return "";
    return d + 1;
}

bool ak_path_inside(const char *path, const char *dir)
{
    size_t l = strlen(dir);
    while (l > 1 && dir[l - 1] == '/')
        l--;
    if (strncmp(path, dir, l) != 0)
        return false;
    return path[l] == 0 || path[l] == '/' || (l == 1 && dir[0] == '/');
}

bool ak_valid_filename(const char *name)
{
    if (!name || !*name || !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++)
        if (*p < 0x20 || strchr("/\\:*?\"<>|", *p))
            return false;
    size_t l = strlen(name);
    if (name[l - 1] == ' ' || name[l - 1] == '.')
        return false;
    return l < 256;
}

static bool ext_in(const char *ext, const char *list)
{
    size_t l = strlen(ext);
    if (!l)
        return false;
    for (const char *p = list; *p;) {
        const char *e = strchr(p, ' ');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == l && !strncasecmp(p, ext, l))
            return true;
        p += n;
        while (*p == ' ')
            p++;
    }
    return false;
}

int ak_file_type(const char *name, bool is_dir)
{
    if (is_dir)
        return AK_FT_DIR;
    const char *e = ak_ext(name);
    if (ext_in(e, "wav mp3 flac ogg oga opus m4a aac m3u m3u8"))
        return AK_FT_AUDIO;
    if (ext_in(e, "txt md log ini cfg conf json csv c h cc cpp hpp py sh xml html htm yml yaml toml rst "
                  "js css s lua go rs nfo srt pub pem cmd lst diz tex"))
        return AK_FT_TEXT;
    if (ext_in(e, "png jpg jpeg bmp gif ppm tga"))
        return AK_FT_IMAGE;
    if (ext_in(e, "zip gz tgz tar 7z xz bz2 zst"))
        return AK_FT_ARCHIVE;
    if (ext_in(e, "img bin elf dat hcd blob dtb"))
        return AK_FT_BIN;
    /* Common extensionless text files */
    const char *b = ak_basename(name);
    if (!strcasecmp(b, "README") || !strcasecmp(b, "LICENSE") || !strcasecmp(b, "authorized_keys") ||
        !strcasecmp(b, "config"))
        return AK_FT_TEXT;
    return AK_FT_OTHER;
}

int ak_natcmp(const char *a, const char *b)
{
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            while (*a == '0' && isdigit((unsigned char)a[1]))
                a++;
            while (*b == '0' && isdigit((unsigned char)b[1]))
                b++;
            size_t la = 0, lb = 0;
            while (isdigit((unsigned char)a[la]))
                la++;
            while (isdigit((unsigned char)b[lb]))
                lb++;
            if (la != lb)
                return la < lb ? -1 : 1;
            int c = strncmp(a, b, la);
            if (c)
                return c < 0 ? -1 : 1;
            a += la;
            b += lb;
            continue;
        }
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb)
            return ca < cb ? -1 : 1;
        a++;
        b++;
    }
    if (*a == *b)
        return 0;
    return *a ? 1 : -1;
}

/* ------------------------------------------------------------------ text -- */
static size_t utf8_len(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xC0) != 0x80)
            n++;
    return n;
}

/* byte offset of code point index i */
static size_t utf8_offset(const char *s, size_t i)
{
    size_t n = 0, o = 0;
    for (; s[o]; o++) {
        if (((unsigned char)s[o] & 0xC0) != 0x80) {
            if (n == i)
                return o;
            n++;
        }
    }
    return o;
}

void ak_fit(char *out, size_t n, const char *s, int max_chars)
{
    if (!n)
        return;
    if (max_chars < 0)
        max_chars = 0;
    size_t len = utf8_len(s);
    if ((int)len <= max_chars) {
        snprintf(out, n, "%s", s);
        return;
    }
    if (max_chars <= 2) {
        snprintf(out, n, "%.*s", max_chars, "..");
        return;
    }
    size_t o = utf8_offset(s, (size_t)max_chars - 2);
    if (o + 3 > n)
        o = n - 3;
    memcpy(out, s, o);
    memcpy(out + o, "..", 3);
}

void ak_fit_left(char *out, size_t n, const char *s, int max_chars)
{
    if (!n)
        return;
    if (max_chars < 0)
        max_chars = 0;
    size_t len = utf8_len(s);
    if ((int)len <= max_chars) {
        snprintf(out, n, "%s", s);
        return;
    }
    if (max_chars <= 2) {
        snprintf(out, n, "%.*s", max_chars, "..");
        return;
    }
    size_t o = utf8_offset(s, len - ((size_t)max_chars - 2));
    snprintf(out, n, "..%s", s + o);
}

/* One wrapped line of text[i..len): its end (trailing CR/LF left out) and where
 * the next line starts.  Returns false when the line runs into the end of the
 * buffer while more text may follow (!eof): the caller then has to supply more
 * text from the line start on (at most AK_WRAP_MAX_LINE + 4 bytes are needed). */
bool ak_wrap_one(const char *text, size_t len, size_t i, bool eof, int cols, size_t *end_out, size_t *next_out)
{
    if (cols < 1)
        cols = 1;
    size_t start = i, brk = 0, brk_next = 0, end, next;
    int col = 0;
    bool have_brk = false;
    for (;;) {
        if (i >= len) {
            if (!eof)
                return false;
            end = next = i;
            break;
        }
        unsigned char c = (unsigned char)text[i];
        if (c == '\n') {
            end = i;
            if (end > start && text[end - 1] == '\r')
                end--;
            next = i + 1;
            break;
        }
        int w;
        size_t clen = 1;
        if (c == '\t')
            w = 4 - (col % 4);
        else if (c < 0x20 || c == 0x7f)
            w = (c == '\r') ? 0 : 1;
        else {
            w = 1;
            if (c >= 0xC0) {
                while (i + clen < len && ((unsigned char)text[i + clen] & 0xC0) == 0x80 && clen < 4)
                    clen++;
                if (i + clen >= len && !eof && clen < 4)
                    return false;     /* the character may go on in the next part */
            }
        }
        if (col + w > cols && col > 0) {
            if (have_brk) {
                end = brk;
                next = brk_next;
            } else {
                end = next = i;
            }
            break;
        }
        col += w;
        i += clen;
        if (c == ' ' || c == '\t') {
            have_brk = true;
            brk = i;          /* keep the space on this line */
            brk_next = i;
        }
        if (i - start >= AK_WRAP_MAX_LINE) {   /* pathological long line without breaks */
            end = next = i;
            break;
        }
    }
    *end_out = end;
    *next_out = next;
    return true;
}

int ak_wrap_lines(const char *text, size_t len, int cols, u32 *starts, u16 *lens, int max)
{
    int nl = 0;
    size_t i = 0;
    while (i < len || (i == 0 && len == 0)) {
        size_t end, next;
        ak_wrap_one(text, len, i, true, cols, &end, &next);
        if (nl < max) {
            starts[nl] = (u32)i;
            lens[nl] = (u16)(end - i);
        }
        nl++;
        i = next;
        if (len == 0)
            break;
        if (i >= len) {
            /* a trailing newline does not start another (empty) line */
            break;
        }
    }
    return nl;
}

bool ak_is_text(const u8 *buf, size_t len)
{
    if (len > 4096)
        len = 4096;
    size_t bad = 0;
    for (size_t i = 0; i < len; i++) {
        u8 c = buf[i];
        if (c == 0)
            return false;
        if (c < 0x20 && c != '\n' && c != '\r' && c != '\t' && c != '\f' && c != 0x1b)
            bad++;
    }
    return bad * 20 <= len;    /* <= 5 % control characters */
}
