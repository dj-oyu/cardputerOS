#ifdef CZ_OXIDE_SHELL
#include "io.h"
#include <cz/crypto.h>
#include <bearssl.h>
#include <string.h>

/* Digest state belongs to the calling VM. */
typedef struct {
    br_hash_compat_context hash;
    br_hmac_context hmac;
    size_t length;
    bool keyed;
} digest_t;

static int digest_init(digest_t *d, int bits, const u8 *key, size_t n, bool keyed)
{
    const br_hash_class *type = bits == 256 ? &br_sha256_vtable : bits == 384 ? &br_sha384_vtable :
                                bits == 512 ? &br_sha512_vtable : NULL;
    if (!type) return -1;
    d->length = bits / 8;
    d->keyed = keyed;
    if (keyed) {
        br_hmac_key_context k;
        br_hmac_key_init(&k, type, key, n);
        br_hmac_init(&d->hmac, &k, 0);
        cz_secure_zero(&k, sizeof(k));
    } else {
        type->init(&d->hash.vtable);
    }
    return 0;
}

static void digest_update(digest_t *d, const u8 *p, size_t n)
{
    while (n) {
        size_t take = CZ_MIN(n, 16384u);
        if (d->keyed) br_hmac_update(&d->hmac, p, take);
        else d->hash.vtable->update(&d->hash.vtable, p, take);
        n -= take;
        p += take;
        if (n) cz_yield();
    }
}

#include "../oxide/io.h"

digest_t *oxide_hash_new(int bits, const u8 *key, size_t n)
{
    digest_t *d = node_buffer(oxide_io(), NULL, sizeof(*d));
    if (!d) return NULL;
    *d = (digest_t){0};
    if (!digest_init(d, bits, key, n, key != NULL)) return d;
    node_buffer(oxide_io(), d, 0);
    return NULL;
}

void oxide_hash_drop(digest_t *d)
{
    cz_secure_zero(d, sizeof(*d));
    node_buffer(oxide_io(), d, 0);
}

int oxide_hash_run(digest_t *d, const u8 *p, size_t n, u8 *out)
{
    if (!d->length) return -1;
    if (!out) { digest_update(d, p, n); return 0; }
    int length = d->length;
    if (d->keyed) br_hmac_out(&d->hmac, out);
    else d->hash.vtable->out(&d->hash.vtable, out);
    cz_secure_zero(d, sizeof(*d));
    return length;
}
#endif
