/* packtool list PACK: "id type size" of every object; packtool rewrite PACK OUT: reads all, writes a new pack */
#include "gitpack.h"
#include <bearssl.h>
#include <cz/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* as in lib/crypto/legacy.c, which needs more of BearSSL */
void cz_sha1_init(cz_sha1_ctx *c) { br_sha1_init((br_sha1_context *)c); }
void cz_sha1_update(cz_sha1_ctx *c, const void *p, size_t n) { br_sha1_update((br_sha1_context *)c, p, n); }
void cz_sha1_final(cz_sha1_ctx *c, uint8_t out[20]) { br_sha1_out((br_sha1_context *)c, out); }
void cz_sha1(const void *p, size_t n, uint8_t out[20])
{
    cz_sha1_ctx c;
    cz_sha1_init(&c);
    cz_sha1_update(&c, p, n);
    cz_sha1_final(&c, out);
}

int main(int argc, char **argv)
{
    FILE *f = argc > 2 ? fopen(argv[2], "rb") : NULL;
    if (!f)
        return 2;
    fseek(f, 0, SEEK_END);
    size_t len = (size_t)ftell(f);
    rewind(f);
    u8 *data = malloc(len ? len : 1);                 /* exact size: ASan sees reads behind it */
    if (fread(data, 1, len, f) != len)
        return 2;
    fclose(f);
    gitpack_t p;
    if (gitpack_open(&p, data, len)) {
        printf("error: %s\n", p.why);
        free(data);
        return 1;
    }
    gitpack_out_t out;
    gitpack_begin(&out, 64u << 20);
    static const char *const names[] = { "?", "commit", "tree", "blob", "tag" };
    for (u32 i = 0; i < p.count; i++) {
        u32 n;
        const u8 *body = gitpack_read(&p, (int)i, &n);
        char hex[41];
        u8 id[20];
        if (!body)
            return 3;
        gitpack_id(p.obj[i].type, body, n, id);
        gitpack_hex(id, hex);
        if (memcmp(id, p.obj[i].id, 20) || gitpack_find(&p, id) < 0 || !gitpack_unhex(hex, id))
            return 3;
        if (p.obj[i].type == GIT_TREE) {
            size_t pos = 0;
            gitpack_entry_t e, last = { 0 };
            int r;
            while ((r = gitpack_tree_next(body, n, &pos, &e)) > 0) {
                if (last.name && gitpack_entry_cmp(last.name, last.mode, e.name, e.mode) >= 0)
                    return 4;
                last = e;
            }
            if (r)
                return 4;
        }
        if (argc == 3)
            printf("%s %s %u\n", hex, names[p.obj[i].type], n);
        gitpack_add(&out, p.obj[i].type, body, n);
    }
    if (argc > 3) {
        f = fopen(argv[3], "wb");
        if (gitpack_end(&out) || fwrite(out.buf, 1, out.len, f) != out.len)
            return 5;
        fclose(f);
    }
    free(out.buf);
    gitpack_close(&p);
    free(data);
    return 0;
}
