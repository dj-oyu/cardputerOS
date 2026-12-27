/* Host stand-in for the target CSPRNG (lib/crypto/random.c is target-only). */
#include <cz/crypto.h>
#include <stdio.h>
#include <stdlib.h>

void cz_random_bytes(void *buf, size_t len)
{
    static FILE *f;
    if (!f)
        f = fopen("/dev/urandom", "rb");
    if (!f || fread(buf, 1, len, f) != len) {
        fprintf(stderr, "cannot read /dev/urandom\n");
        abort();
    }
}

uint32_t cz_random_u32(void)
{
    uint32_t v;
    cz_random_bytes(&v, sizeof(v));
    return v;
}

void cz_random_add_entropy(const void *buf, size_t len) { (void)buf; (void)len; }

void cz__crypto_yield(void) {}
