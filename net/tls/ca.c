/* Trust anchors for the TLS client: every certificate in /sd/system/certs
 * (*.pem, *.crt, *.cer; PEM, one or many per file, or a single DER
 * certificate).  ca-bundle.pem is put on the card by tools/mkimage.py (the
 * Mozilla CA list, as packaged by curl; downloaded, not part of the source).
 * Add your own CA (a home server, a company proxy) as another file there.
 *
 * Loaded on the first TLS connection (about 150 anchors, ~60 KiB of RAM),
 * kept until `tls ca reload`.  Only the name and the public key of each
 * certificate are kept (that is all X.509 path validation needs of an
 * anchor). */
#include <cz/away.h>
#include <cz/kernel.h>
#include <cz/vfs.h>
#include <cz/tls.h>
#include <stdlib.h>
#include <string.h>
#include "tls_priv.h"

#define TAG "tls"
#define CA_MAX_FILE (4u << 20)

static cz_mutex_t ca_lock = CZ_MUTEX_INIT(ca_lock);
static br_x509_trust_anchor *anchors;
static size_t nanchors;
static bool loaded;
/* Handshakes use the array without the lock (tls_ca_get .. tls_ca_put): a
 * reload during one retires the old array, freed when the last user is done. */
static int users;
static br_x509_trust_anchor *retired;
static size_t nretired;

static void free_retired(void)
{
    if (users || !retired)
        return;
    tls_ca_free(retired, nretired);
    free(retired);
    retired = NULL;
    nretired = 0;
}

/* ---- one certificate -> one anchor ------------------------------------------------ */
typedef struct {
    u8 *buf;
    size_t len, cap;
    bool oom;
} vbuf_t;

static void vb_append(void *ctx, const void *data, size_t len)
{
    vbuf_t *v = ctx;
    if (v->oom)
        return;
    if (v->len + len > v->cap) {
        size_t cap = CZ_MAX(v->cap * 2, v->len + len + 256);
        u8 *n = realloc(v->buf, cap);
        if (!n) {
            v->oom = true;
            return;
        }
        v->buf = n;
        v->cap = cap;
    }
    memcpy(v->buf + v->len, data, len);
    v->len += len;
}

static void *dup(const void *p, size_t n)
{
    void *d = malloc(n ? n : 1);
    if (d && n)
        memcpy(d, p, n);
    return d;
}

static int add_anchor(const u8 *der, size_t len, br_x509_trust_anchor **tas, size_t *n, size_t *cap)
{
    vbuf_t dn = { 0 };
    br_x509_decoder_context dc;
    br_x509_decoder_init(&dc, vb_append, &dn);
    br_x509_decoder_push(&dc, der, len);
    const br_x509_pkey *pk = br_x509_decoder_get_pkey(&dc);
    if (!pk || dn.oom) {
        free(dn.buf);
        return dn.oom ? -CZ_ENOMEM : -CZ_EINVAL;
    }
    if (*n == *cap) {
        size_t c = *cap ? *cap * 2 : 64;
        br_x509_trust_anchor *t = realloc(*tas, sizeof(*t) * c);
        if (!t) {
            free(dn.buf);
            return -CZ_ENOMEM;
        }
        *tas = t;
        *cap = c;
    }
    br_x509_trust_anchor *ta = &(*tas)[*n];
    memset(ta, 0, sizeof(*ta));
    ta->dn.data = dn.buf;
    ta->dn.len = dn.len;
    ta->flags = br_x509_decoder_isCA(&dc) ? BR_X509_TA_CA : 0;
    ta->pkey.key_type = pk->key_type;
    if (pk->key_type == BR_KEYTYPE_RSA) {
        ta->pkey.key.rsa.n = dup(pk->key.rsa.n, pk->key.rsa.nlen);
        ta->pkey.key.rsa.nlen = pk->key.rsa.nlen;
        ta->pkey.key.rsa.e = dup(pk->key.rsa.e, pk->key.rsa.elen);
        ta->pkey.key.rsa.elen = pk->key.rsa.elen;
        if (!ta->pkey.key.rsa.n || !ta->pkey.key.rsa.e)
            goto oom;
    } else if (pk->key_type == BR_KEYTYPE_EC) {
        ta->pkey.key.ec.curve = pk->key.ec.curve;
        ta->pkey.key.ec.q = dup(pk->key.ec.q, pk->key.ec.qlen);
        ta->pkey.key.ec.qlen = pk->key.ec.qlen;
        if (!ta->pkey.key.ec.q)
            goto oom;
    } else {
        free(dn.buf);
        return -CZ_EINVAL;
    }
    (*n)++;
    return 0;
oom:
    tls_ca_free(ta, 1);
    return -CZ_ENOMEM;
}

void tls_ca_free(br_x509_trust_anchor *tas, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(tas[i].dn.data);
        if (tas[i].pkey.key_type == BR_KEYTYPE_RSA) {
            free(tas[i].pkey.key.rsa.n);
            free(tas[i].pkey.key.rsa.e);
        } else if (tas[i].pkey.key_type == BR_KEYTYPE_EC) {
            free(tas[i].pkey.key.ec.q);
        }
    }
}

/* ---- files ---------------------------------------------------------------------- */
int tls_ca_parse(const void *data, size_t len, br_x509_trust_anchor **tas, size_t *n, size_t *cap)
{
    const u8 *p = data;
    if (len > 0 && p[0] == 0x30)                 /* DER: one certificate */
        return add_anchor(p, len, tas, n, cap) < 0 ? 0 : 1;
    br_pem_decoder_context pc;
    br_pem_decoder_init(&pc);
    vbuf_t obj = { 0 };
    bool in_cert = false;
    int added = 0;
    while (len > 0) {
        cz_breathe();
        size_t k = br_pem_decoder_push(&pc, p, len);
        p += k;
        len -= k;
        switch (br_pem_decoder_event(&pc)) {
        case BR_PEM_BEGIN_OBJ: {
            const char *name = br_pem_decoder_name(&pc);
            in_cert = !strcmp(name, "CERTIFICATE") || !strcmp(name, "X509 CERTIFICATE") ||
                      !strcmp(name, "TRUSTED CERTIFICATE");
            obj.len = 0;
            obj.oom = false;
            br_pem_decoder_setdest(&pc, in_cert ? vb_append : NULL, &obj);
            break;
        }
        case BR_PEM_END_OBJ:
            if (in_cert && !obj.oom && add_anchor(obj.buf, obj.len, tas, n, cap) == 0)
                added++;
            in_cert = false;
            break;
        case BR_PEM_ERROR:
            free(obj.buf);
            return added;
        default:
            break;
        }
    }
    free(obj.buf);
    return added;
}

typedef struct { const char *data; size_t len; br_x509_trust_anchor **tas; size_t *n, *cap; } parse_t;
static int parse(void *arg)
{
    parse_t *p = arg;
    return tls_ca_parse(p->data, p->len, p->tas, p->n, p->cap);
}

static bool cert_name(const char *name)
{
    size_t l = strlen(name);
    if (l < 5 || name[0] == '.')
        return false;
    const char *e = name + l - 4;
    return !strcasecmp(e, ".pem") || !strcasecmp(e, ".crt") || !strcasecmp(e, ".cer");
}

static int load_locked(void)
{
    br_x509_trust_anchor *tas = NULL;
    size_t n = 0, cap = 0;
    cz_dir_t *d;
    int r = cz_opendir(TLS_CA_DIR, &d);
    if (r < 0) {
        CZ_LOGW(TAG, "no trust anchors: %s missing (%d)", TLS_CA_DIR, r);
        return r;
    }
    cz_dirent_t ent;
    u64 t0 = cz_time_ms();
    int files = 0;
    while (cz_readdir(d, &ent) > 0) {
        if (ent.is_dir || !cert_name(ent.name) || ent.size > CA_MAX_FILE)
            continue;
        char path[CZ_PATH_MAX];
        cz_path_join(path, sizeof(path), TLS_CA_DIR, ent.name);
        char *data;
        size_t len;
        if (cz_read_file(path, &data, &len) < 0)
            continue;
        int k = cz_away(parse, &(parse_t){ data, len, &tas, &n, &cap }, 16384);     /* 0.25 s for all of Mozilla's */
        free(data);
        files++;
        CZ_LOGD(TAG, "%s: %d trust anchors", ent.name, k);
        cz_yield();
    }
    cz_closedir(d);
    if (users && anchors) {
        free_retired();
        if (retired) {                    /* a second reload during one handshake: keep both */
            tls_ca_free(tas, n);
            free(tas);
            return -CZ_EBUSY;
        }
        retired = anchors;
        nretired = nanchors;
    } else {
        tls_ca_free(anchors, nanchors);
        free(anchors);
    }
    anchors = tas;
    nanchors = n;
    loaded = true;
    CZ_LOGI(TAG, "%u trust anchors from %d files in %llu ms", (unsigned)n, files,
            (unsigned long long)(cz_time_ms() - t0));
    return (int)n;
}

int tls_ca_get(const br_x509_trust_anchor **tas, size_t *n)
{
    cz_mutex_lock(&ca_lock);
    int r = 0;
    if (!loaded)
        r = load_locked();
    *tas = anchors;
    *n = nanchors;
    users++;
    cz_mutex_unlock(&ca_lock);
    return r < 0 ? r : (int)nanchors;
}

void tls_ca_put(void)
{
    cz_mutex_lock(&ca_lock);
    if (users > 0)
        users--;
    free_retired();
    cz_mutex_unlock(&ca_lock);
}

int cz_tls_ca_reload(void)
{
    cz_mutex_lock(&ca_lock);
    int r = load_locked();
    cz_mutex_unlock(&ca_lock);
    http_pool_flush();                    /* kept connections were checked against the old ones */
    return r;
}

int cz_tls_ca_count(void)
{
    const br_x509_trust_anchor *tas;
    size_t n;
    int r = tls_ca_get(&tas, &n);
    tls_ca_put();
    return r < 0 ? r : (int)n;
}
