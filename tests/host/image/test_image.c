/* Host tests: lib/image (stb_image + the area-average scaler).
 *
 *   test_image DIR   DIR holds pictures made by run.sh (PIL) and, for each,
 *                    NAME.WxH.rgb: PIL's reference (box filter) of the scaled
 *                    picture.  Our RGB565 result must be within a few levels. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/kernel.h>
#include <cz/vfs.h>
#include <cz/image.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- shim ---- */
static int yields;
void cz_breathe(void) { yields++; }
int cz_away(int (*fn)(void *), void *arg, size_t stack) { (void)stack; return fn(arg); }
#include <time.h>
u64 cz_time_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000u + (u64)ts.tv_nsec / 1000u;
}
static unsigned char *slurp(const char *p, size_t *n)
{
    FILE *f = fopen(p, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long l = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)l + 1);
    *n = fread(b, 1, (size_t)l, f);
    fclose(f);
    return b;
}
int cz_read_file(const char *path, char **data, size_t *len)
{
    *data = (char *)slurp(path, len);
    return *data ? 0 : -CZ_ENOENT;
}

static int maxdiff(const cz_image_t *im, const unsigned char *ref, double *mean)
{
    int worst = 0;
    long sum = 0;
    for (int i = 0; i < im->w * im->h; i++) {
        unsigned v = im->px[i];
        int r = (v >> 11) << 3, g = ((v >> 5) & 63) << 2, b = (v & 31) << 3;
        int d[3] = { abs(r - ref[3 * i]), abs(g - ref[3 * i + 1]), abs(b - ref[3 * i + 2]) };
        for (int k = 0; k < 3; k++) {
            sum += d[k];
            if (d[k] > worst)
                worst = d[k];
        }
    }
    *mean = (double)sum / (3.0 * im->w * im->h);
    return worst;
}

static void one(const char *dir, const char *name, int bw, int bh, int ew, int eh, int tol, bool upscale)
{
    char p[512], rp[512];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    snprintf(rp, sizeof rp, "%s/%s.%dx%d.rgb", dir, name, ew, eh);
    cz_image_t im;
    yields = 0;
    int r = cz_image_load_fit(p, bw, bh, upscale, 0x0000, &im);
    CHECK(r == 0, "%s: %d (%s)", name, r, cz_image_error());
    if (r)
        return;
    CHECK(im.w == ew && im.h == eh, "%s: %dx%d, want %dx%d", name, im.w, im.h, ew, eh);
    size_t rn;
    unsigned char *ref = slurp(rp, &rn);
    CHECK(ref && rn == (size_t)ew * eh * 3, "%s: reference %s", name, rp);
    if (ref && rn == (size_t)ew * eh * 3 && im.w == ew && im.h == eh) {
        double mean;
        int d = maxdiff(&im, ref, &mean);
        /* tol < 0: a ratio that is not a whole number, where PIL's box filter
         * weighs fractions of pixels and ours takes whole ones: compare the
         * mean (hard edges differ) */
        if (tol >= 0)
            CHECK(d <= tol, "%s: max difference %d > %d", name, d, tol);
        CHECK(mean <= 4.0, "%s: mean difference %.2f > 4", name, mean);
        printf("  %-14s %5dx%-5d -> %3dx%-3d  max diff %3d  mean %4.2f  yields %d\n", name, im.src_w, im.src_h, im.w,
               im.h, d, mean, yields);
    }
    free(ref);
    cz_image_free(&im);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: test_image DIR\n");
        return 2;
    }
    const char *d = argv[1];
    /* (name, box, expected size, tolerance): RGB565 loses 3/2 bits; JPEG
     * decoders differ by a few levels (IDCT and upsampling) */
    one(d, "photo.jpg", 56, 56, 56, 42, 24, false);
    one(d, "prog.jpg", 56, 56, 56, 42, 24, false);
    one(d, "gray.jpg", 64, 64, 64, 64, 16, false);
    one(d, "rgb.png", 100, 50, 67, 50, -1, false);  /* 300/67: not a whole ratio */
    one(d, "rgba.png", 40, 40, 40, 40, 9, false);
    one(d, "pal.png", 30, 30, 30, 30, 9, false);
    one(d, "gray16.png", 50, 50, 50, 25, 9, false);
    one(d, "inter.png", 64, 64, 64, 64, 9, false);
    one(d, "pic.bmp", 32, 32, 32, 24, 9, false);
    one(d, "anim.gif", 20, 20, 20, 20, 9, false);
    one(d, "tiny.png", 56, 56, 56, 28, 9, true);      /* scaled up (nearest) */
    one(d, "tiny.png", 56, 56, 8, 4, 9, false);       /* kept */
    one(d, "big.jpg", 112, 112, 112, 84, 24, false);  /* 4000x3000: many yields */

    /* refusals and damaged input (ASan watches) */
    cz_image_t im;
    static const unsigned char junk[100] = "definitely not a picture";
    CHECK(cz_image_decode_fit(junk, sizeof junk, 10, 10, false, 0, &im) < 0 && !im.px, "junk");
    CHECK(cz_image_decode_fit(junk, sizeof junk, 0, 10, false, 0, &im) < 0, "zero box");
    size_t n;
    const char *names[] = { "photo.jpg", "prog.jpg", "rgb.png", "pal.png", "inter.png", "pic.bmp", "anim.gif" };
    int ok = 0, bad = 0;
    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++) {
        char p[512];
        snprintf(p, sizeof p, "%s/%s", d, names[k]);
        unsigned char *b = slurp(p, &n);
        if (!b)
            continue;
        unsigned char *c = malloc(n);
        unsigned seed = 1234 + (unsigned)k;
        for (int t = 0; t < 60; t++) {
            memcpy(c, b, n);
            size_t len = n;
            if (t % 3 == 0)
                len = (size_t)(seed = seed * 1103515245u + 12345u) % n;          /* truncated */
            else
                for (int m = 0; m < 1 + t % 7; m++) {                             /* flipped bytes */
                    seed = seed * 1103515245u + 12345u;
                    c[seed % n] ^= (unsigned char)(1 + (seed >> 24) % 255);
                }
            if (cz_image_decode_fit(c, len, 48, 48, false, 0, &im) == 0) {
                ok++;
                cz_image_free(&im);
            } else {
                bad++;
            }
        }
        free(c);
        free(b);
    }
    printf("  damaged input: %d decoded, %d refused, no crash\n", ok, bad);
    char big[512];
    snprintf(big, sizeof big, "%s/huge.png", d);
    CHECK(cz_image_load_fit(big, 10, 10, false, 0, &im) == -CZ_ENOSPC, "huge picture refused (%s)", cz_image_error());
    int w = 0, h = 0;
    unsigned char *b = slurp(big, &n);
    CHECK(b && cz_image_info(b, n, &w, &h) == 0 && w == 6000 && h == 5000, "info %dx%d", w, h);
    free(b);
    printf("image: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
