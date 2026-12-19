/* Replays real program output recorded by capture.py (tmux as the reference
 * emulator) and compares the cz_vt screen + cursor at every checkpoint. */
#include <cz/term_vt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DATA_DIR
#define DATA_DIR "tests/host/term/data"
#endif

static const char *const scenarios[] = { "vim", "vimscroll", "less", "nano", "bash", "htop" };

/* DEC special graphics letter for a Unicode box char (tmux reports ACS
 * cells by their ASCII letter). */
static u32 dec_letter(u32 cp)
{
    static const u16 tab[32] = {
        0x00A0, 0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0,
        0x00B1, 0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C,
        0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534,
        0x252C, 0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
    };
    for (int i = 0; i < 32; i++)
        if (tab[i] == cp)
            return 0x5f + i;
    return 0;
}

static int utf8_decode(const char *s, u32 *out, int max)
{
    int n = 0;
    const u8 *p = (const u8 *)s;
    while (*p && n < max) {
        u32 c = *p++;
        int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (extra)
            c &= 0x3f >> extra;
        while (extra-- > 0 && *p)
            c = (c << 6) | (*p++ & 0x3f);
        out[n++] = c;
    }
    return n;
}

static int row_cps(cz_vt_t *vt, int r, u32 *out)
{
    int cols, n = 0;
    cz_vt_size(vt, &cols, NULL);
    const cz_vt_cell_t *row = cz_vt_row(vt, r);
    for (int x = 0; x < cols; x++) {
        if (row[x].attr & CZ_VT_A_WIDE_CONT)
            continue;
        out[n++] = row[x].cp ? row[x].cp : ' ';
    }
    while (n > 0 && out[n - 1] == ' ')
        n--;
    return n;
}

static void print_row(cz_vt_t *vt, int r)
{
    char buf[512];
    cz_vt_row_text(vt, r, buf, sizeof buf);
    printf("      got : \"%s\"\n", buf);
}

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc(n + 1);
    if (fread(b, 1, n, f) != (size_t)n) {
        fclose(f);
        free(b);
        return NULL;
    }
    b[n] = 0;
    fclose(f);
    *len = n;
    return b;
}

static int run(const char *name)
{
    char path[512];
    size_t rawlen, sclen;
    snprintf(path, sizeof path, "%s/%s.raw", DATA_DIR, name);
    char *raw = slurp(path, &rawlen);
    snprintf(path, sizeof path, "%s/%s.screens", DATA_DIR, name);
    char *sc = slurp(path, &sclen);
    if (!raw || !sc) {
        printf("FAIL transcript %s: missing data\n", name);
        free(raw);
        free(sc);
        return 1;
    }
    cz_vt_t *vt = cz_vt_create(53, 19, 200);
    int fails = 0, cp_no = 0;
    size_t fed = 0;
    char *save = NULL;
    char *line = strtok_r(sc, "\n", &save);
    while (line) {
        size_t off;
        int cx, cy;
        if (sscanf(line, "@ %zu %d %d", &off, &cx, &cy) != 3) {
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        cp_no++;
        if (off > rawlen)
            off = rawlen;
        cz_vt_feed(vt, raw + fed, off - fed);
        fed = off;
        /* the 19 following lines (strtok skips empty lines, so parse manually) */
        char *p = save;
        for (int r = 0; r < 19; r++) {
            char *nl = p ? strchr(p, '\n') : NULL;
            char exp[512] = "";
            if (p && nl) {
                size_t l = CZ_MIN((size_t)(nl - p), sizeof exp - 1);
                memcpy(exp, p, l);
                exp[l] = 0;
                p = nl + 1;
            }
            u32 e[512], g[256], tmp[256];
            int tn = utf8_decode(exp, tmp, 256), en = 0;
            for (int i = 0; i < tn && en < 256; i++) {      /* tmux keeps tabs: expand */
                if (tmp[i] == '\t')
                    do e[en++] = ' '; while (en % 8 && en < 256);
                else
                    e[en++] = tmp[i];
            }
            while (en > 0 && e[en - 1] == ' ')
                en--;
            int gn = row_cps(vt, r, g);
            bool ok = en == gn;
            for (int i = 0; ok && i < en; i++)
                ok = e[i] == g[i] || (dec_letter(g[i]) && dec_letter(g[i]) == e[i]);
            if (!ok) {
                fails++;
                printf("FAIL transcript %s checkpoint %d row %d\n      want: \"%s\"\n", name, cp_no, r, exp);
                print_row(vt, r);
            }
        }
        save = p;
        int gx, gy;
        cz_vt_cursor(vt, &gx, &gy);
        if (cx >= 53)
            cx = 52;                  /* tmux reports pending wrap as x = width */
        if (gx != cx || gy != cy) {
            fails++;
            printf("FAIL transcript %s checkpoint %d cursor %d,%d want %d,%d\n", name, cp_no, gx, gy, cx, cy);
        }
        line = strtok_r(NULL, "\n", &save);
    }
    printf("transcript %-5s %5zu bytes %d checkpoints: %s\n", name, rawlen, cp_no, fails ? "FAIL" : "ok");
    cz_vt_destroy(vt);
    free(raw);
    free(sc);
    return fails;
}

int test_transcripts(void)
{
    int f = 0;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(scenarios); i++)
        f += run(scenarios[i]);
    return f;
}
