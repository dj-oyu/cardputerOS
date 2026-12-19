/* UTF-8 helpers (include/cz/utf8.h). */
#include <cz/utf8.h>
#include <string.h>

int cz_utf8_decode(const char *str, size_t len, uint32_t *cp)
{
    const unsigned char *s = (const unsigned char *)str;
    *cp = CZ_UTF8_REPLACEMENT;
    if (!len)
        return 0;
    unsigned c = s[0];
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    int n;
    uint32_t v;
    if (c < 0xC2) return 1;                  /* continuation byte or overlong C0/C1 */
    else if (c < 0xE0) { n = 2; v = c & 0x1F; }
    else if (c < 0xF0) { n = 3; v = c & 0x0F; }
    else if (c < 0xF5) { n = 4; v = c & 0x07; }
    else return 1;
    for (int i = 1; i < n; i++) {
        if ((size_t)i >= len)
            return 0;                        /* valid prefix, need more bytes */
        unsigned cc = s[i];
        if ((cc & 0xC0) != 0x80)
            return 1;
        if (i == 1) {
            if ((c == 0xE0 && cc < 0xA0) ||  /* overlong 3 byte form */
                (c == 0xED && cc > 0x9F) ||  /* UTF-16 surrogates */
                (c == 0xF0 && cc < 0x90) ||  /* overlong 4 byte form */
                (c == 0xF4 && cc > 0x8F))    /* above U+10FFFF */
                return 1;
        }
        v = (v << 6) | (cc & 0x3F);
    }
    *cp = v;
    return n;
}

uint32_t cz_utf8_next(const char **sp)
{
    const char *s = *sp;
    if (!*s)
        return 0;
    uint32_t cp;
    int n = cz_utf8_decode(s, strnlen(s, CZ_UTF8_MAX), &cp);
    if (n <= 0) {            /* truncated by the NUL terminator */
        cp = CZ_UTF8_REPLACEMENT;
        n = 1;
    }
    *sp = s + n;
    return cp;
}

int cz_utf8_encode(uint32_t cp, char out[CZ_UTF8_MAX])
{
    unsigned char *o = (unsigned char *)out;
    if (cp < 0x80) {
        o[0] = (unsigned char)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = 0xC0 | (cp >> 6);
        o[1] = 0x80 | (cp & 0x3F);
        return 2;
    }
    if (cp >= 0xD800 && cp <= 0xDFFF)
        cp = CZ_UTF8_REPLACEMENT;
    if (cp < 0x10000 || cp > 0x10FFFF) {
        if (cp > 0x10FFFF)
            cp = CZ_UTF8_REPLACEMENT;
        o[0] = 0xE0 | (cp >> 12);
        o[1] = 0x80 | ((cp >> 6) & 0x3F);
        o[2] = 0x80 | (cp & 0x3F);
        return 3;
    }
    o[0] = 0xF0 | (cp >> 18);
    o[1] = 0x80 | ((cp >> 12) & 0x3F);
    o[2] = 0x80 | ((cp >> 6) & 0x3F);
    o[3] = 0x80 | (cp & 0x3F);
    return 4;
}

size_t cz_utf8_strlen(const char *s)
{
    size_t n = 0;
    while (cz_utf8_next(&s))
        n++;
    return n;
}

size_t cz_utf8_count(const char *s, size_t len)
{
    size_t n = 0, i = 0;
    while (i < len) {
        uint32_t cp;
        int r = cz_utf8_decode(s + i, len - i, &cp);
        n++;
        if (r <= 0)
            break;
        i += (size_t)r;
    }
    return n;
}

bool cz_utf8_validate(const char *s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {      /* ASCII fast path */
            i++;
            continue;
        }
        uint32_t cp;
        int r = cz_utf8_decode(s + i, len - i, &cp);
        if (r <= 0 || (r == 1 && cp == CZ_UTF8_REPLACEMENT))
            return false;
        i += (size_t)r;
    }
    return true;
}

size_t cz_utf8_offset(const char *s, size_t len, size_t index)
{
    size_t i = 0;
    while (index && i < len) {
        uint32_t cp;
        int r = cz_utf8_decode(s + i, len - i, &cp);
        if (r <= 0)
            return len;
        i += (size_t)r;
        index--;
    }
    return i < len ? i : len;
}

size_t cz_utf8_prev(const char *s, size_t pos)
{
    if (!pos)
        return 0;
    size_t start = pos - 1;
    int back = 0;
    while (start > 0 && back < 3 && ((unsigned char)s[start] & 0xC0) == 0x80) {
        start--;
        back++;
    }
    uint32_t cp;
    int r = cz_utf8_decode(s + start, pos - start, &cp);
    if (r > 0 && start + (size_t)r == pos)
        return start;
    return pos - 1;          /* invalid sequence: step one byte */
}

size_t cz_utf8_truncate(const char *s, size_t len, size_t max)
{
    if (len <= max)
        return len;
    size_t p = max;
    int back = 0;
    while (p > 0 && back < 3 && ((unsigned char)s[p] & 0xC0) == 0x80) {
        p--;
        back++;
    }
    if (back == 3 && ((unsigned char)s[p] & 0xC0) == 0x80)
        return max;          /* garbage: cut anywhere */
    return p;
}

/* ---- display width --------------------------------------------------------------- */
typedef struct { uint32_t lo, hi; } range_t;

/* zero width: combining marks, joiners, variation selectors (common subset) */
static const range_t zero_width[] = {
    { 0x0300, 0x036F }, { 0x0483, 0x0489 }, { 0x0591, 0x05BD }, { 0x05BF, 0x05BF },
    { 0x05C1, 0x05C2 }, { 0x05C4, 0x05C5 }, { 0x05C7, 0x05C7 }, { 0x0610, 0x061A },
    { 0x064B, 0x065F }, { 0x0670, 0x0670 }, { 0x06D6, 0x06DC }, { 0x06DF, 0x06E4 },
    { 0x06E7, 0x06E8 }, { 0x06EA, 0x06ED }, { 0x0711, 0x0711 }, { 0x0730, 0x074A },
    { 0x07A6, 0x07B0 }, { 0x0900, 0x0902 }, { 0x093A, 0x093A }, { 0x093C, 0x093C },
    { 0x0941, 0x0948 }, { 0x094D, 0x094D }, { 0x0951, 0x0957 }, { 0x0962, 0x0963 },
    { 0x0981, 0x0981 }, { 0x09BC, 0x09BC }, { 0x09C1, 0x09C4 }, { 0x09CD, 0x09CD },
    { 0x0E31, 0x0E31 }, { 0x0E34, 0x0E3A }, { 0x0E47, 0x0E4E }, { 0x0EB1, 0x0EB1 },
    { 0x0EB4, 0x0EBC }, { 0x0EC8, 0x0ECD }, { 0x1160, 0x11FF }, { 0x1AB0, 0x1AFF },
    { 0x1DC0, 0x1DFF }, { 0x200B, 0x200F }, { 0x202A, 0x202E }, { 0x2060, 0x2064 },
    { 0x20D0, 0x20FF }, { 0x302A, 0x302D }, { 0x3099, 0x309A }, { 0xFE00, 0xFE0F },
    { 0xFE20, 0xFE2F }, { 0xFEFF, 0xFEFF }, { 0x1F3FB, 0x1F3FF }, { 0xE0001, 0xE0001 },
    { 0xE0020, 0xE007F }, { 0xE0100, 0xE01EF },
};

/* East Asian Wide / Fullwidth and emoji presentation (Unicode 15, merged) */
static const range_t wide[] = {
    { 0x1100, 0x115F }, { 0x231A, 0x231B }, { 0x2329, 0x232A }, { 0x23E9, 0x23EC },
    { 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 }, { 0x25FD, 0x25FE }, { 0x2614, 0x2615 },
    { 0x2648, 0x2653 }, { 0x267F, 0x267F }, { 0x2693, 0x2693 }, { 0x26A1, 0x26A1 },
    { 0x26AA, 0x26AB }, { 0x26BD, 0x26BE }, { 0x26C4, 0x26C5 }, { 0x26CE, 0x26CE },
    { 0x26D4, 0x26D4 }, { 0x26EA, 0x26EA }, { 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 },
    { 0x26FA, 0x26FA }, { 0x26FD, 0x26FD }, { 0x2705, 0x2705 }, { 0x270A, 0x270B },
    { 0x2728, 0x2728 }, { 0x274C, 0x274C }, { 0x274E, 0x274E }, { 0x2753, 0x2755 },
    { 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF },
    { 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 }, { 0x2B55, 0x2B55 }, { 0x2E80, 0x303E },
    { 0x3041, 0x33FF }, { 0x3400, 0x4DBF }, { 0x4E00, 0x9FFF }, { 0xA000, 0xA4CF },
    { 0xA960, 0xA97F }, { 0xAC00, 0xD7A3 }, { 0xF900, 0xFAFF }, { 0xFE10, 0xFE19 },
    { 0xFE30, 0xFE6F }, { 0xFF00, 0xFF60 }, { 0xFFE0, 0xFFE6 }, { 0x16FE0, 0x16FE4 },
    { 0x17000, 0x18CFF }, { 0x1B000, 0x1B2FF }, { 0x1F004, 0x1F004 }, { 0x1F0CF, 0x1F0CF },
    { 0x1F18E, 0x1F18E }, { 0x1F191, 0x1F19A }, { 0x1F200, 0x1F265 }, { 0x1F300, 0x1F320 },
    { 0x1F32D, 0x1F335 }, { 0x1F337, 0x1F37C }, { 0x1F37E, 0x1F393 }, { 0x1F3A0, 0x1F3CA },
    { 0x1F3CF, 0x1F3D3 }, { 0x1F3E0, 0x1F3F0 }, { 0x1F3F4, 0x1F3F4 }, { 0x1F3F8, 0x1F3FA },
    { 0x1F400, 0x1F43E }, { 0x1F440, 0x1F440 }, { 0x1F442, 0x1F4FC }, { 0x1F4FF, 0x1F53D },
    { 0x1F54B, 0x1F54E }, { 0x1F550, 0x1F567 }, { 0x1F57A, 0x1F57A }, { 0x1F595, 0x1F596 },
    { 0x1F5A4, 0x1F5A4 }, { 0x1F5FB, 0x1F64F }, { 0x1F680, 0x1F6C5 }, { 0x1F6CC, 0x1F6CC },
    { 0x1F6D0, 0x1F6D2 }, { 0x1F6D5, 0x1F6D7 }, { 0x1F6DC, 0x1F6DF }, { 0x1F6EB, 0x1F6EC },
    { 0x1F6F4, 0x1F6FC }, { 0x1F7E0, 0x1F7EB }, { 0x1F7F0, 0x1F7F0 }, { 0x1F90C, 0x1F93A },
    { 0x1F93C, 0x1F945 }, { 0x1F947, 0x1F9FF }, { 0x1FA70, 0x1FAFF }, { 0x20000, 0x2FFFD },
    { 0x30000, 0x3FFFD },
};

static bool in_table(uint32_t cp, const range_t *t, size_t n)
{
    if (cp < t[0].lo || cp > t[n - 1].hi)
        return false;
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (cp > t[mid].hi) lo = mid + 1;
        else if (cp < t[mid].lo) hi = mid;
        else return true;
    }
    return false;
}

int cz_utf8_width(uint32_t cp)
{
    if (cp == 0)
        return 0;
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0))
        return -1;
    if (cp < 0x300)
        return 1;
    if (in_table(cp, zero_width, sizeof(zero_width) / sizeof(zero_width[0])))
        return 0;
    if (in_table(cp, wide, sizeof(wide) / sizeof(wide[0])))
        return 2;
    return 1;
}
