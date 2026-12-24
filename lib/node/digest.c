#ifdef CZ_OXIDE_SHELL
#include "io.h"
#include <cz/crypto.h>
#include <mbedtls/md.h>
#include <string.h>

/* Each QuickJS runtime owns its class ID. No digest state crosses VMs. */
typedef struct {
    mbedtls_md_context_t md;
    size_t length;
    bool keyed;
} digest_t;

static int digest_init(digest_t *d, int bits, const u8 *key, size_t n, bool keyed)
{
    mbedtls_md_type_t type = bits == 256 ? MBEDTLS_MD_SHA256 :
                             bits == 384 ? MBEDTLS_MD_SHA384 :
                             bits == 512 ? MBEDTLS_MD_SHA512 : MBEDTLS_MD_NONE;
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(type);
    if (!info) return -1;
    d->length = mbedtls_md_get_size(info);
    d->keyed = keyed;
    mbedtls_md_init(&d->md);
    return mbedtls_md_setup(&d->md, info, keyed) ||
        (keyed ? mbedtls_md_hmac_starts(&d->md, key, n) : mbedtls_md_starts(&d->md));
}

static int digest_update(digest_t *d, const u8 *p, size_t n)
{
    while (n) {
        size_t take = CZ_MIN(n, 16384u);
        int rc = d->keyed ? mbedtls_md_hmac_update(&d->md, p, take)
                          : mbedtls_md_update(&d->md, p, take);
        if (rc) return -1;
        n -= take;
        p += take;
        if (n) cz_yield();
    }
    return 0;
}

#include "../oxide/io.h"

digest_t *oxide_hash_new(int bits, const u8 *key, size_t n)
{
    digest_t *d = node_buffer(oxide_io(), NULL, sizeof(*d));
    if (!d) return NULL;
    *d = (digest_t){0};
    if (!digest_init(d, bits, key, n, key != NULL)) return d;
    mbedtls_md_free(&d->md);
    node_buffer(oxide_io(), d, 0);
    return NULL;
}

void oxide_hash_drop(digest_t *d)
{
    if (d->length) mbedtls_md_free(&d->md);
    node_buffer(oxide_io(), d, 0);
}

int oxide_hash_run(digest_t *d, const u8 *p, size_t n, u8 *out)
{
    if (!d->length) return -1;
    if (!out) return digest_update(d,p,n);
    int rc = d->keyed ? mbedtls_md_hmac_finish(&d->md, out) : mbedtls_md_finish(&d->md, out);
    int length = d->length;
    mbedtls_md_free(&d->md);
    d->length = 0;
    return rc ? -1 : length;
}
#endif
