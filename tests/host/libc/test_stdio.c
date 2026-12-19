/* Host test: stdio FILE layer on a POSIX-backed fake VFS (shim.c).  A random
 * operation fuzzer drives our FILE and the host FILE side by side. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include "czl.h"

extern int shim_open_count;
extern char shim_console[];
extern size_t shim_console_len;

static int fails;
static uint64_t rs = 0x5555aaaa1234ULL;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
#define FAIL(...) do { if (fails++ < 25) { printf("  FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define CHECK(c) do { if (!(c)) FAIL("%s", #c); } while (0)

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    *len = fread(b, 1, (size_t)n, f);
    b[*len] = 0;
    fclose(f);
    return b;
}

/* Apple's ftell on an append stream with buffered output reports the stale
 * offset + buffered bytes instead of end of file: flush the host first. */
static long host_tell(FILE *h, int last)
{
    if (last == 2)
        fflush(h);
    return ftell(h);
}

static void fuzz(const char *dir, int round)
{
    char p1[512], p2[512];
    snprintf(p1, sizeof p1, "%s/fz_host_%d", dir, round);
    snprintf(p2, sizeof p2, "%s/fz_ours_%d", dir, round);
    const char *modes[] = { "w+", "a+", "r+" };
    const char *mode = modes[round % 3];
    if (mode[0] == 'r') {   /* r+ needs an existing file */
        FILE *a = fopen(p1, "w"), *b = fopen(p2, "w");
        for (int i = 0; i < 9000; i++) { int c = 'a' + i % 26; fputc(c, a); fputc(c, b); }
        fclose(a); fclose(b);
    }
    FILE *h = fopen(p1, mode);
    czl_FILE *o = czl_fopen(p2, mode);
    if (!h || !o) { FAIL("fuzz fopen %s", mode); return; }
    if (round % 4 == 3) czl_setvbuf(o, NULL, 0, 64 + (size_t)(rnd() % 300));   /* tiny buffers */
    static unsigned char wb[20000], r1[20000], r2[20000];
    int last = 0;   /* 1 read, 2 write */
    char hist[16][48];
    int nh = 0;
#define HIST(...) snprintf(hist[nh++ % 16], sizeof hist[0], __VA_ARGS__)
#define DUMP() do { if (fails <= 3) { printf("    round %d mode %s, last ops:\n", round, mode); \
        for (int q_ = nh > 16 ? nh - 16 : 0; q_ < nh; q_++) printf("      %s\n", hist[q_ % 16]); } } while (0)
    for (int op = 0; op < 400; op++) {
        int k = (int)(rnd() % 9);
        size_t n = (rnd() & 3) == 0 ? (size_t)(rnd() % 12000) : (size_t)(rnd() % 100);
        HIST("op %d k=%d n=%zu pos=%ld", op, k, n, host_tell(h, last));
        int dir_op = (k <= 2 || k == 6) ? 1 : (k <= 5 ? 2 : 0);
        if (dir_op && last && dir_op != last) {      /* C requires a seek between read and write */
            fseek(h, 0, SEEK_CUR);
            czl_fseek(o, 0, SEEK_CUR);
        }
        if (dir_op) last = dir_op;
        switch (k) {
        case 0: case 1: {
            size_t a = fread(r1, 1, n, h), b = czl_fread(r2, 1, n, o);
            if (a != b || memcmp(r1, r2, a)) { FAIL("fuzz %s op %d fread %zu: %zu vs %zu", mode, op, n, a, b); DUMP(); goto out; }
            break;
        }
        case 2: {
            int a = fgetc(h), b = czl_fgetc(o);
            if (a != b) { FAIL("fuzz fgetc %d vs %d", a, b); DUMP(); goto out; }
            if (a != EOF && (rnd() & 1)) {
                if (ungetc(a ^ 1, h) != czl_ungetc(a ^ 1, o)) { FAIL("fuzz ungetc"); goto out; }
                if (ftell(h) != czl_ftell(o)) { FAIL("fuzz ftell after ungetc"); goto out; }
                a = fgetc(h);
                b = czl_fgetc(o);
                if (a != b) { FAIL("fuzz fgetc after ungetc %d vs %d", a, b); goto out; }
            }
            break;
        }
        case 3: case 4:
            for (size_t i = 0; i < n; i++) wb[i] = (unsigned char)rnd();
            if (fwrite(wb, 1, n, h) != czl_fwrite(wb, 1, n, o)) { FAIL("fuzz fwrite"); goto out; }
            break;
        case 5: {
            int c = (int)(rnd() & 0xff);
            if (fputc(c, h) != czl_fputc(c, o)) { FAIL("fuzz fputc"); goto out; }
            break;
        }
        case 6: {
            char a[64], b[64];
            char *x = fgets(a, (int)(rnd() % 60) + 2, h);
            char *y = czl_fgets(b, (int)(rs % 60) + 2, o);
            (void)x; (void)y;
            /* different random sizes would diverge: re-seek both to the same place */
            long pa = host_tell(h, last);
            fseek(h, pa, SEEK_SET);
            czl_fseek(o, pa, SEEK_SET);
            last = 0;
            break;
        }
        case 7: {
            long off = (long)(rnd() % 15000);
            int wh = (int)(rnd() % 3);
            if (wh == 1) off -= 7000;
            if (wh == 2) off = -(long)(rnd() % 3000);
            int a = fseek(h, off, wh), b = czl_fseek(o, off, wh);
            if ((a == 0) != (b == 0)) { FAIL("fuzz fseek(%ld,%d) %d vs %d", off, wh, a, b); DUMP(); goto out; }
            if (a == 0)
                last = 0;   /* a failed seek does not count as repositioning */
            break;
        }
        default: {
            long a = host_tell(h, last), b = czl_ftell(o);
            if (a != b) { FAIL("fuzz %s op %d ftell %ld vs %ld", mode, op, a, b); goto out; }
            if (rnd() & 1) { fflush(h); czl_fflush(o); }
        }
        }
        if (feof(h) != czl_feof(o)) { FAIL("fuzz %s op %d feof %d vs %d", mode, op, feof(h), czl_feof(o)); DUMP(); goto out; }
        if (host_tell(h, last) != czl_ftell(o)) { FAIL("fuzz %s op %d ftell %ld vs %ld", mode, op, host_tell(h, last), czl_ftell(o)); DUMP(); goto out; }
    }
    fclose(h);
    czl_fclose(o);
    size_t l1, l2;
    char *a = slurp(p1, &l1), *b = slurp(p2, &l2);
    if (!a || !b || l1 != l2 || memcmp(a, b, l1)) FAIL("fuzz %s final contents differ (%zu vs %zu bytes)", mode, l1, l2);
    free(a); free(b);
    return;
out:
    fclose(h);
    czl_fclose(o);
}

#define TOTAL (17 + 12 + 1 + 50000 + 5)

int test_stdio(const char *dir)
{
    fails = 0;
    char path[512], path2[512];
    snprintf(path, sizeof path, "%s/a.txt", dir);
    snprintf(path2, sizeof path2, "%s/b.txt", dir);

    /* write */
    czl_FILE *f = czl_fopen(path, "w");
    CHECK(f != NULL);
    CHECK(czl_fprintf(f, "line %d %s %.3f\n", 1, "one", 1.5) == 17);
    CHECK(czl_fputs("second line\n", f) == 0);
    CHECK(czl_fputc('x', f) == 'x');
    static char big[50000];
    for (size_t i = 0; i < sizeof big; i++) big[i] = (char)('A' + i % 23);
    CHECK(czl_fwrite(big, 1, sizeof big, f) == sizeof big);
    CHECK(czl_fwrite("\nend\n", 5, 1, f) == 1);
    CHECK(czl_ftell(f) == TOTAL);
    CHECK(czl_fclose(f) == 0);
    size_t len;
    char *data = slurp(path, &len);
    CHECK(data && len == TOTAL);
    CHECK(data && memcmp(data, "line 1 one 1.500\nsecond line\nx", 30) == 0);
    CHECK(data && memcmp(data + 30, big, sizeof big) == 0);
    free(data);

    /* read */
    f = czl_fopen(path, "r");
    CHECK(f != NULL);
    char line[128];
    CHECK(czl_fgets(line, sizeof line, f) && strcmp(line, "line 1 one 1.500\n") == 0);
    int n1 = 0; char w[32] = "";
    CHECK(czl_fscanf(f, "%31s %n", w, &n1) == 1 && strcmp(w, "second") == 0);
    CHECK(czl_fgetc(f) == 'l');
    CHECK(czl_ungetc('L', f) == 'L');
    CHECK(czl_fgetc(f) == 'L');
    CHECK(czl_fgetc(f) == 'i');
    CHECK(czl_ftell(f) == 17 + 9);
    CHECK(czl_fseek(f, 30, SEEK_SET) == 0);
    static char rb[50000];
    CHECK(czl_fread(rb, 1, sizeof rb, f) == sizeof rb && memcmp(rb, big, sizeof rb) == 0);
    CHECK(czl_fgets(line, sizeof line, f) && strcmp(line, "\n") == 0);
    CHECK(czl_fgets(line, 3, f) && strcmp(line, "en") == 0);
    CHECK(czl_fgets(line, sizeof line, f) && strcmp(line, "d\n") == 0);
    CHECK(!czl_feof(f));
    CHECK(czl_fgetc(f) == EOF && czl_feof(f));
    CHECK(czl_fgets(line, sizeof line, f) == NULL);
    czl_clearerr(f);
    CHECK(!czl_feof(f));
    CHECK(czl_fseek(f, -4, SEEK_END) == 0 && czl_fgetc(f) == 'e');
    CHECK(czl_fseek(f, -2, SEEK_CUR) == 0 && czl_fgetc(f) == '\n');
    czl_rewind(f);
    CHECK(czl_ftell(f) == 0 && czl_fgetc(f) == 'l');
    CHECK(czl_fputc('z', f) == EOF && czl_ferror(f));   /* read-only stream */
    CHECK(czl_fclose(f) == 0);

    /* append */
    f = czl_fopen(path2, "w");
    czl_fputs("abc", f);
    czl_fclose(f);
    f = czl_fopen(path2, "a");
    czl_fputs("def", f);
    czl_fseek(f, 0, SEEK_SET);
    czl_fputs("ghi", f);       /* still appended */
    czl_fclose(f);
    data = slurp(path2, &len);
    CHECK(data && strcmp(data, "abcdefghi") == 0);
    free(data);
    f = czl_fopen(path2, "a+");
    CHECK(czl_fgetc(f) == 'a');   /* a+ reads from the start */
    czl_fseek(f, 0, SEEK_CUR);
    czl_fputs("XYZ", f);
    CHECK(czl_ftell(f) == 12);
    czl_fseek(f, 9, SEEK_SET);
    CHECK(czl_fgets(line, sizeof line, f) && strcmp(line, "XYZ") == 0);
    czl_fclose(f);

    /* r+ overwrite in the middle */
    f = czl_fopen(path2, "r+");
    czl_fseek(f, 3, SEEK_SET);
    czl_fputs("DEF", f);
    czl_fseek(f, 0, SEEK_CUR);
    CHECK(czl_fgetc(f) == 'g');
    czl_fclose(f);
    data = slurp(path2, &len);
    CHECK(data && strcmp(data, "abcDEFghiXYZ") == 0);
    free(data);

    /* getline over a file with long lines */
    f = czl_fopen(path, "r");
    {
        extern long czl_getline(char **, size_t *, czl_FILE *);
        char *l = NULL;
        size_t cap = 0;
        long r, total = 0, lines = 0;
        while ((r = czl_getline(&l, &cap, f)) > 0) { total += r; lines++; }
        CHECK(lines == 4 && total == TOTAL);
        free(l);
    }
    czl_fclose(f);

    /* errors, remove, rename */
    czl_errno = 0;
    CHECK(czl_fopen("/nonexistent/dir/x", "r") == NULL && czl_errno == ENOENT);
    CHECK(czl_fopen(path, "q") == NULL && czl_errno == EINVAL);
    CHECK(czl_fopen(path, "wx") == NULL && czl_errno == EEXIST);
    CHECK(czl_rename(path2, path) == 0);
    data = slurp(path, &len);
    CHECK(data && strcmp(data, "abcDEFghiXYZ") == 0);
    free(data);
    CHECK(czl_remove(path) == 0);
    CHECK(czl_remove(path) == -1 && czl_errno == ENOENT);

    /* console streams */
    shim_console_len = 0;
    czl_fprintf(czl_stdout, "out %d|", 1);
    czl_fprintf(czl_stderr, "err %s|", "x");
    czl_fputc('!', czl_stdout);
    czl_fwrite("wr", 1, 2, czl_stdout);
    shim_console[shim_console_len] = 0;
    CHECK(strcmp(shim_console, "out 1|err x|!wr") == 0);
    CHECK(czl_fgetc(czl_stdin) == EOF && czl_feof(czl_stdin));
    CHECK(czl_getchar() == EOF);
    CHECK(czl_fseek(czl_stdout, 0, SEEK_SET) == -1);

    for (int r = 0; r < 120; r++)
        fuzz(dir, r);
    CHECK(shim_open_count == 0);

    printf("stdio: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
    return fails;
}
