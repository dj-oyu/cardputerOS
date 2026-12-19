/* Ed25519 keys: OpenSSH "openssh-key-v1" private key files, public key lines,
 * SHA256 fingerprints, authorized_keys and known_hosts. */
#include "ssh_int.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <strings.h>

#define PEM_BEGIN "-----BEGIN OPENSSH PRIVATE KEY-----"
#define PEM_END   "-----END OPENSSH PRIVATE KEY-----"
#define KEY_MAGIC "openssh-key-v1"   /* followed by a NUL byte */

void ssh_key_blob(const u8 pub[32], u8 blob[SSH_ED25519_BLOB_LEN])
{
    ssh_wbe32(blob, 11);
    memcpy(blob + 4, "ssh-ed25519", 11);
    ssh_wbe32(blob + 15, 32);
    memcpy(blob + 19, pub, 32);
}

int ssh_key_blob_parse(const u8 *blob, size_t len, u8 pub[32])
{
    ssh_rd_t r;
    ssh_rd_init(&r, blob, len);
    size_t tl, pl;
    const u8 *t = ssh_get_str(&r, &tl);
    const u8 *p = ssh_get_str(&r, &pl);
    if (r.err || !ssh_str_is(t, tl, "ssh-ed25519") || pl != 32 || r.n != 0)
        return -CZ_EPROTO;
    memcpy(pub, p, 32);
    return 0;
}

/* base64 without padding, as OpenSSH prints fingerprints */
void ssh_fingerprint(const u8 pub[32], char out[64])
{
    u8 blob[SSH_ED25519_BLOB_LEN], h[32];
    char b64[64];
    ssh_key_blob(pub, blob);
    cz_sha256(blob, sizeof(blob), h);
    size_t n = cz_base64_encode(b64, sizeof(b64), h, 32);
    if (n >= sizeof(b64))
        n = sizeof(b64) - 1;
    b64[n] = 0;
    while (n && (b64[n - 1] == '=' || b64[n - 1] == 0))
        b64[--n] = 0;
    snprintf(out, 64, "SHA256:%s", b64);
}

int ssh_key_generate(ssh_key_t *k, const char *comment)
{
    cz_random_bytes(k->seed, 32);
    cz_ed25519_public(k->pub, k->seed);
    snprintf(k->comment, sizeof(k->comment), "%s", comment ? comment : "");
    return 0;
}

/* decode base64 text, skipping whitespace; returns bytes or <0 */
static int b64_decode_ws(const char *s, size_t n, u8 **out)
{
    char *clean = malloc(n + 1);
    if (!clean)
        return -CZ_ENOMEM;
    size_t m = 0;
    for (size_t i = 0; i < n; i++)
        if (!isspace((unsigned char)s[i]))
            clean[m++] = s[i];
    clean[m] = 0;
    size_t cap = m / 4 * 3 + 3;
    u8 *buf = malloc(cap);
    if (!buf) {
        free(clean);
        return -CZ_ENOMEM;
    }
    int r = cz_base64_decode(buf, cap, clean, m);
    free(clean);
    if (r < 0) {
        free(buf);
        return -CZ_EINVAL;
    }
    *out = buf;
    return r;
}

static const char *memstr(const char *h, size_t hl, const char *n)
{
    size_t nl = strlen(n);
    if (nl > hl)
        return NULL;
    for (size_t i = 0; i + nl <= hl; i++)
        if (memcmp(h + i, n, nl) == 0)
            return h + i;
    return NULL;
}

int ssh_key_parse_private(const char *text, size_t len, ssh_key_t *k)
{
    const char *b = memstr(text, len, PEM_BEGIN);
    if (!b)
        return -CZ_EINVAL;
    b += strlen(PEM_BEGIN);
    const char *e = memstr(b, len - (size_t)(b - text), PEM_END);
    if (!e)
        return -CZ_EINVAL;
    u8 *bin;
    int n = b64_decode_ws(b, (size_t)(e - b), &bin);
    if (n < 0)
        return n;
    int ret = -CZ_EINVAL;
    ssh_rd_t r;
    ssh_rd_init(&r, bin, (size_t)n);
    if ((size_t)n < sizeof(KEY_MAGIC) || memcmp(bin, KEY_MAGIC, sizeof(KEY_MAGIC)) != 0)
        goto out;
    r.p += sizeof(KEY_MAGIC);
    r.n -= sizeof(KEY_MAGIC);
    size_t cl, kl, ol, pbl, pl;
    const u8 *cipher = ssh_get_str(&r, &cl);
    const u8 *kdf = ssh_get_str(&r, &kl);
    ssh_get_str(&r, &ol);
    u32 nkeys = ssh_get_u32(&r);
    ssh_get_str(&r, &pbl);
    const u8 *priv = ssh_get_str(&r, &pl);
    if (r.err || nkeys != 1)
        goto out;
    if (!ssh_str_is(cipher, cl, "none") || !ssh_str_is(kdf, kl, "none")) {
        ret = -CZ_ENOSYS;       /* passphrase protected */
        goto out;
    }
    ssh_rd_t p;
    ssh_rd_init(&p, priv, pl);
    u32 c1 = ssh_get_u32(&p), c2 = ssh_get_u32(&p);
    size_t tl, pkl, skl;
    const u8 *type = ssh_get_str(&p, &tl);
    const u8 *pk = ssh_get_str(&p, &pkl);
    const u8 *sk = ssh_get_str(&p, &skl);
    if (p.err || c1 != c2 || !ssh_str_is(type, tl, "ssh-ed25519") || pkl != 32 || skl != 64)
        goto out;
    char comment[sizeof(k->comment)];
    size_t cml;
    const u8 *cm = ssh_get_str(&p, &cml);
    if (p.err)
        goto out;
    if (cml >= sizeof(comment))
        cml = sizeof(comment) - 1;
    memcpy(comment, cm, cml);
    comment[cml] = 0;
    u8 check[32];
    cz_ed25519_public(check, sk);
    if (memcmp(check, pk, 32) != 0 || memcmp(sk + 32, pk, 32) != 0)
        goto out;
    memcpy(k->seed, sk, 32);
    memcpy(k->pub, pk, 32);
    memcpy(k->comment, comment, sizeof(comment));
    ret = 0;
out:
    cz_secure_zero(bin, (size_t)n);
    free(bin);
    return ret;
}

int ssh_key_format_private(const ssh_key_t *k, char **out, size_t *olen)
{
    ssh_buf_t b, p;
    ssh_buf_init(&b);
    ssh_buf_init(&p);
    u8 blob[SSH_ED25519_BLOB_LEN];
    ssh_key_blob(k->pub, blob);
    ssh_put(&b, KEY_MAGIC, sizeof(KEY_MAGIC));
    ssh_put_cstr(&b, "none");
    ssh_put_cstr(&b, "none");
    ssh_put_str(&b, "", 0);
    ssh_put_u32(&b, 1);
    ssh_put_str(&b, blob, sizeof(blob));
    u32 check = cz_random_u32();
    ssh_put_u32(&p, check);
    ssh_put_u32(&p, check);
    ssh_put_cstr(&p, "ssh-ed25519");
    ssh_put_str(&p, k->pub, 32);
    ssh_put_u32(&p, 64);
    ssh_put(&p, k->seed, 32);
    ssh_put(&p, k->pub, 32);
    ssh_put_cstr(&p, k->comment);
    for (u8 i = 1; p.len % 8; i++)
        ssh_put_u8(&p, i);
    ssh_put_str(&b, p.p, p.len);
    ssh_buf_free(&p);
    if (b.err) {
        ssh_buf_free(&b);
        return -CZ_ENOMEM;
    }
    size_t b64cap = b.len / 3 * 4 + 8;
    char *b64 = malloc(b64cap);
    size_t cap = b64cap + b64cap / 70 + 2 + sizeof(PEM_BEGIN) + sizeof(PEM_END) + 4;
    char *txt = malloc(cap);
    if (!b64 || !txt) {
        free(b64);
        free(txt);
        ssh_buf_free(&b);
        return -CZ_ENOMEM;
    }
    size_t n = cz_base64_encode(b64, b64cap, b.p, b.len);
    ssh_buf_free(&b);
    while (n && b64[n - 1] == 0)
        n--;
    size_t o = 0;
    o += (size_t)snprintf(txt + o, cap - o, "%s\n", PEM_BEGIN);
    for (size_t i = 0; i < n; i += 70) {
        size_t l = CZ_MIN((size_t)70, n - i);
        memcpy(txt + o, b64 + i, l);
        o += l;
        txt[o++] = '\n';
    }
    o += (size_t)snprintf(txt + o, cap - o, "%s\n", PEM_END);
    cz_secure_zero(b64, b64cap);
    free(b64);
    *out = txt;
    *olen = o;
    return 0;
}

int ssh_key_format_public(const u8 pub[32], const char *comment, char *out, size_t outlen)
{
    u8 blob[SSH_ED25519_BLOB_LEN];
    char b64[80];
    ssh_key_blob(pub, blob);
    size_t n = cz_base64_encode(b64, sizeof(b64), blob, sizeof(blob));
    if (n >= sizeof(b64))
        n = sizeof(b64) - 1;
    b64[n] = 0;
    int r = snprintf(out, outlen, "ssh-ed25519 %s%s%s", b64,
                     comment && *comment ? " " : "", comment ? comment : "");
    return r < 0 || (size_t)r >= outlen ? -CZ_ENOSPC : r;
}

int ssh_key_load(const char *path, ssh_key_t *k)
{
    char *data;
    size_t len;
    int r = ssh_os_read_file(path, &data, &len);
    if (r < 0)
        return r;
    r = ssh_key_parse_private(data, len, k);
    cz_secure_zero(data, len);
    free(data);
    return r;
}

static void parent_dir(const char *path, char *out, size_t len)
{
    snprintf(out, len, "%s", path);
    char *s = strrchr(out, '/');
    if (s && s != out)
        *s = 0;
}

int ssh_key_save(const char *path, const ssh_key_t *k)
{
    char dir[160];
    parent_dir(path, dir, sizeof(dir));
    ssh_os_mkdirs(dir);
    char *txt;
    size_t len;
    int r = ssh_key_format_private(k, &txt, &len);
    if (r < 0)
        return r;
    r = ssh_os_write_file(path, txt, len, true);
    cz_secure_zero(txt, len);
    free(txt);
    if (r < 0)
        return r;
    char pubpath[200], line[200];
    snprintf(pubpath, sizeof(pubpath), "%s.pub", path);
    int n = ssh_key_format_public(k->pub, k->comment, line, sizeof(line) - 1);
    if (n > 0) {
        line[n++] = '\n';
        ssh_os_write_file(pubpath, line, (size_t)n, false);
    }
    return 0;
}

int ssh_key_load_or_create(const char *path, ssh_key_t *k, const char *comment,
                           bool *created, bool *saved)
{
    *created = false;
    *saved = true;
    int r = path ? ssh_key_load(path, k) : -CZ_ENOENT;
    if (r == 0)
        return 0;
    if (r != -CZ_ENOENT && path) {
        /* present but unreadable: do not overwrite somebody's key */
        char *d;
        size_t l;
        if (ssh_os_read_file(path, &d, &l) == 0) {
            free(d);
            return r;
        }
    }
    ssh_key_generate(k, comment);
    *created = true;
    if (!path || ssh_key_save(path, k) < 0)
        *saved = false;
    return 0;
}

/* ---- public key lines ---------------------------------------------------------- */
int ssh_parse_pubkey_line(const char *line, size_t len, u8 pub[32])
{
    const char *t = NULL;
    for (size_t i = 0; i + 12 <= len; i++) {
        if ((i == 0 || isspace((unsigned char)line[i - 1]) || line[i - 1] == ',') &&
            memcmp(line + i, "ssh-ed25519", 11) == 0 && isspace((unsigned char)line[i + 11])) {
            t = line + i + 12;
            break;
        }
    }
    if (!t)
        return -CZ_ENOENT;
    const char *end = line + len;
    while (t < end && isspace((unsigned char)*t))
        t++;
    const char *e = t;
    while (e < end && !isspace((unsigned char)*e))
        e++;
    u8 *bin;
    int n = b64_decode_ws(t, (size_t)(e - t), &bin);
    if (n < 0)
        return n;
    int r = ssh_key_blob_parse(bin, (size_t)n, pub);
    free(bin);
    return r;
}

typedef bool (*line_fn)(const char *line, size_t len, void *ctx);

static void for_each_line(const char *data, size_t len, line_fn fn, void *ctx)
{
    size_t i = 0;
    while (i < len) {
        size_t j = i;
        while (j < len && data[j] != '\n')
            j++;
        size_t s = i, e = j;
        while (s < e && isspace((unsigned char)data[s]))
            s++;
        while (e > s && isspace((unsigned char)data[e - 1]))
            e--;
        if (e > s && data[s] != '#')
            if (!fn(data + s, e - s, ctx))
                return;
        i = j + 1;
    }
}

struct auth_ctx { const u8 *pub; bool found; };

static bool auth_line(const char *line, size_t len, void *vctx)
{
    struct auth_ctx *a = vctx;
    u8 pub[32];
    if (ssh_parse_pubkey_line(line, len, pub) == 0 && memcmp(pub, a->pub, 32) == 0) {
        a->found = true;
        return false;
    }
    return true;
}

bool ssh_authorized_key(const char *path, const u8 pub[32])
{
    char *data;
    size_t len;
    if (!path || ssh_os_read_file(path, &data, &len) < 0)
        return false;
    struct auth_ctx a = { pub, false };
    for_each_line(data, len, auth_line, &a);
    free(data);
    return a.found;
}

/* ---- known_hosts ------------------------------------------------------------------ */
static void host_pattern(char *out, size_t len, const char *host, u16 port)
{
    if (port == 22)
        snprintf(out, len, "%s", host);
    else
        snprintf(out, len, "[%s]:%u", host, port);
}

struct kh_ctx { const char *name; const u8 *pub; int result; };

static bool kh_line(const char *line, size_t len, void *vctx)
{
    struct kh_ctx *k = vctx;
    if (line[0] == '@' || line[0] == '|')    /* markers / hashed names: unsupported */
        return true;
    size_t hl = 0;
    while (hl < len && !isspace((unsigned char)line[hl]))
        hl++;
    /* comma separated host names */
    bool match = false;
    size_t nl = strlen(k->name);
    for (size_t i = 0; i < hl;) {
        size_t j = i;
        while (j < hl && line[j] != ',')
            j++;
        if (j - i == nl && strncasecmp(line + i, k->name, nl) == 0)
            match = true;
        i = j + 1;
    }
    if (!match)
        return true;
    u8 pub[32];
    if (ssh_parse_pubkey_line(line + hl, len - hl, pub) != 0)
        return true;                          /* other key type */
    if (memcmp(pub, k->pub, 32) == 0) {
        k->result = 0;
        return false;
    }
    k->result = -CZ_EAUTH;                    /* keep looking for a matching line */
    return true;
}

int ssh_known_hosts_check(const char *path, const char *host, u16 port, const u8 pub[32])
{
    char name[160];
    host_pattern(name, sizeof(name), host, port);
    char *data;
    size_t len;
    if (ssh_os_read_file(path, &data, &len) < 0)
        return 1;
    struct kh_ctx k = { name, pub, 1 };
    for_each_line(data, len, kh_line, &k);
    free(data);
    return k.result;
}

int ssh_known_hosts_add(const char *path, const char *host, u16 port, const u8 pub[32])
{
    char name[160], key[160], line[340];
    host_pattern(name, sizeof(name), host, port);
    if (ssh_key_format_public(pub, NULL, key, sizeof(key)) < 0)
        return -CZ_EINVAL;
    char dir[160];
    parent_dir(path, dir, sizeof(dir));
    ssh_os_mkdirs(dir);
    /* keep the file well formed if the last line has no newline */
    char *data;
    size_t len;
    bool need_nl = false;
    if (ssh_os_read_file(path, &data, &len) == 0) {
        need_nl = len && data[len - 1] != '\n';
        free(data);
    }
    int n = snprintf(line, sizeof(line), "%s%s %s\n", need_nl ? "\n" : "", name, key);
    return ssh_os_append_file(path, line, (size_t)n);
}

/* ---- public helpers (include/cz/ssh.h) ---------------------------------------------- */
int cz_ssh_keygen(const char *path, bool overwrite, char *publine, size_t len)
{
    char def[160];
    if (!path)
        path = ssh_path(def, sizeof(def), "id_ed25519");
    char *d;
    size_t l;
    if (!overwrite && ssh_os_read_file(path, &d, &l) == 0) {
        free(d);
        return -CZ_EEXIST;
    }
    ssh_key_t k;
    ssh_key_generate(&k, "cardputer");
    int r = ssh_key_save(path, &k);
    if (r == 0 && publine)
        r = ssh_key_format_public(k.pub, k.comment, publine, len) < 0 ? -CZ_ENOSPC : 0;
    cz_secure_zero(&k, sizeof(k));
    return r;
}

int cz_ssh_pubkey(const char *path, char *publine, size_t len)
{
    char def[160];
    if (!path)
        path = ssh_path(def, sizeof(def), "id_ed25519");
    ssh_key_t k;
    int r = ssh_key_load(path, &k);
    if (r == 0)
        r = ssh_key_format_public(k.pub, k.comment, publine, len) < 0 ? -CZ_ENOSPC : 0;
    cz_secure_zero(&k, sizeof(k));
    return r;
}
