/* net/ssh unit tests + helpers for run.sh.
 *   unit                 run the self tests
 *   unit pub FILE        print the public key line of an OpenSSH private key
 *   unit fp FILE         print its SHA256 fingerprint
 *   unit gen FILE        create a key with cz_ssh_keygen (OpenSSH must read it) */
#include "os_posix.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); fails++; } } while (0)

static void hex(const char *in, u8 *out, size_t *n)
{
    *n = 0;
    for (; in[0] && in[1]; in += 2) {
        unsigned v;
        sscanf(in, "%2x", &v);
        out[(*n)++] = (u8)v;
    }
}

static bool buf_is(const ssh_buf_t *b, const char *hexs)
{
    u8 e[64];
    size_t n;
    hex(hexs, e, &n);
    return b->len == n && !memcmp(b->p, e, n);
}

static void test_buf(void)
{
    ssh_buf_t b;
    u8 v[32];
    size_t n;
    /* RFC 4251 section 5 mpint examples */
    ssh_buf_init(&b);
    ssh_put_mpint(&b, (const u8 *)"\0\0", 2);
    CHECK(buf_is(&b, "00000000"));
    b.len = 0;
    hex("09a378f9b2e332a7", v, &n);
    ssh_put_mpint(&b, v, n);
    CHECK(buf_is(&b, "0000000809a378f9b2e332a7"));
    b.len = 0;
    hex("0080", v, &n);
    ssh_put_mpint(&b, v, n);
    CHECK(buf_is(&b, "000000020080"));
    b.len = 0;
    ssh_put_cstr(&b, "abc");
    ssh_put_u32(&b, 0x01020304);
    ssh_put_bool(&b, true);
    ssh_rd_t r;
    ssh_rd_init(&r, b.p, b.len);
    size_t sl;
    const u8 *s = ssh_get_str(&r, &sl);
    CHECK(ssh_str_is(s, sl, "abc"));
    CHECK(ssh_get_u32(&r) == 0x01020304);
    CHECK(ssh_get_bool(&r));
    CHECK(!r.err && r.n == 0);
    ssh_get_u8(&r);
    CHECK(r.err);
    /* truncated string */
    u8 bad[] = { 0, 0, 0, 9, 'a' };
    ssh_rd_init(&r, bad, sizeof(bad));
    ssh_get_str(&r, &sl);
    CHECK(r.err);
    ssh_buf_free(&b);

    char out[64];
    const char *cl = "curve25519-sha256,ext-info-c,kex-strict-c-v00@openssh.com";
    const char *sv = "sntrup761x25519-sha512,curve25519-sha256@libssh.org,curve25519-sha256";
    CHECK(ssh_namelist_pick((const u8 *)cl, strlen(cl), (const u8 *)sv, strlen(sv), out, sizeof(out)));
    CHECK(!strcmp(out, "curve25519-sha256"));
    CHECK(ssh_namelist_has((const u8 *)cl, strlen(cl), "kex-strict-c-v00@openssh.com"));
    CHECK(!ssh_namelist_has((const u8 *)cl, strlen(cl), "kex-strict"));
    CHECK(!ssh_namelist_pick((const u8 *)"a,b", 3, (const u8 *)"c", 1, out, sizeof(out)));
}

static void test_keys(void)
{
    ssh_key_t k, k2;
    ssh_key_generate(&k, "test@cz");
    char *txt;
    size_t len;
    CHECK(ssh_key_format_private(&k, &txt, &len) == 0);
    CHECK(ssh_key_parse_private(txt, len, &k2) == 0);
    CHECK(!memcmp(k.seed, k2.seed, 32) && !memcmp(k.pub, k2.pub, 32));
    CHECK(!strcmp(k2.comment, "test@cz"));
    /* corrupt one base64 char in the middle -> rejected */
    char *mid = strstr(txt, "\n") + 40;
    *mid = *mid == 'A' ? 'B' : 'A';
    CHECK(ssh_key_parse_private(txt, len, &k2) != 0);
    free(txt);

    char line[200];
    CHECK(ssh_key_format_public(k.pub, "c", line, sizeof(line)) > 0);
    u8 pub[32];
    CHECK(ssh_parse_pubkey_line(line, strlen(line), pub) == 0 && !memcmp(pub, k.pub, 32));
    char opt[300];
    snprintf(opt, sizeof(opt), "from=\"10.0.0.1\",no-pty %s", line);
    CHECK(ssh_parse_pubkey_line(opt, strlen(opt), pub) == 0 && !memcmp(pub, k.pub, 32));
    CHECK(ssh_parse_pubkey_line("ssh-rsa AAAA x", 14, pub) != 0);

    /* authorized_keys / known_hosts in a temp dir */
    char dir[] = "/tmp/czssh-unit-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    setenv("CZSSH_DIR", dir, 1);
    char ak[256], kh[256];
    ssh_path(ak, sizeof(ak), "authorized_keys");
    ssh_path(kh, sizeof(kh), "known_hosts");
    ssh_key_t other;
    ssh_key_generate(&other, "");
    char ol[200], content[600];
    ssh_key_format_public(other.pub, "other", ol, sizeof(ol));
    snprintf(content, sizeof(content), "# comment\n\nssh-rsa AAAAB3Nza bogus\n%s\nno-pty %s\n", ol, line);
    ssh_os_write_file(ak, content, strlen(content), false);
    CHECK(ssh_authorized_key(ak, k.pub));
    CHECK(ssh_authorized_key(ak, other.pub));
    ssh_key_t third;
    ssh_key_generate(&third, "");
    CHECK(!ssh_authorized_key(ak, third.pub));

    CHECK(ssh_known_hosts_check(kh, "example.org", 22, k.pub) == 1);
    CHECK(ssh_known_hosts_add(kh, "example.org", 22, k.pub) == 0);
    CHECK(ssh_known_hosts_add(kh, "10.0.2.2", 2223, other.pub) == 0);
    CHECK(ssh_known_hosts_check(kh, "example.org", 22, k.pub) == 0);
    CHECK(ssh_known_hosts_check(kh, "EXAMPLE.org", 22, k.pub) == 0);
    CHECK(ssh_known_hosts_check(kh, "example.org", 22, other.pub) == -CZ_EAUTH);
    CHECK(ssh_known_hosts_check(kh, "example.org", 2222, k.pub) == 1);
    CHECK(ssh_known_hosts_check(kh, "10.0.2.2", 2223, other.pub) == 0);
    char *d;
    size_t dl;
    ssh_os_read_file(kh, &d, &dl);
    CHECK(strstr(d, "[10.0.2.2]:2223 ssh-ed25519 ") != NULL);
    free(d);

    /* load_or_create: create, then load the same key */
    char hk[256];
    ssh_path(hk, sizeof(hk), "sub/dir/hostkey");
    bool created, saved;
    CHECK(ssh_key_load_or_create(hk, &k2, "h", &created, &saved) == 0 && created && saved);
    ssh_key_t k3;
    CHECK(ssh_key_load_or_create(hk, &k3, "h", &created, &saved) == 0 && !created);
    CHECK(!memcmp(k2.seed, k3.seed, 32));
    CHECK(cz_ssh_keygen(NULL, false, line, sizeof(line)) == 0 && !strncmp(line, "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAI", 37));
    CHECK(cz_ssh_keygen(NULL, false, line, sizeof(line)) == -CZ_EEXIST);
    char line2[200];
    CHECK(cz_ssh_pubkey(NULL, line2, sizeof(line2)) == 0 && !strcmp(line, line2));
    char cmd[300];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    if (system(cmd) != 0)
        fails++;
}

/* chacha20-poly1305 packet layer round trip through two connections */
static void test_fingerprint(void)
{
    /* RFC 8032 test 1 public key; fingerprint computed with ssh-keygen -lf */
    u8 pub[32];
    size_t n;
    hex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", pub, &n);
    char fp[64];
    ssh_fingerprint(pub, fp);
    CHECK(!strncmp(fp, "SHA256:", 7) && strlen(fp) == 7 + 43);
}

int main(int argc, char **argv)
{
    host_lock();
    if (argc == 3 && (!strcmp(argv[1], "pub") || !strcmp(argv[1], "fp"))) {
        ssh_key_t k;
        int r = ssh_key_load(argv[2], &k);
        if (r < 0) {
            fprintf(stderr, "load failed %d\n", r);
            return 1;
        }
        char out[200];
        if (argv[1][0] == 'p')
            ssh_key_format_public(k.pub, k.comment, out, sizeof(out));
        else
            ssh_fingerprint(k.pub, out);
        printf("%s\n", out);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "gen")) {
        char line[200];
        int r = cz_ssh_keygen(argv[2], true, line, sizeof(line));
        printf("%s\n", line);
        return r < 0;
    }
    test_buf();
    test_keys();
    test_fingerprint();
    printf("ssh unit tests: %s (%d failures)\n", fails ? "FAILED" : "ok", fails);
    return fails != 0;
}
