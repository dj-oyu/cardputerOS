/* Diagnostic export only. Nothing on the device consumes these files. */
#if defined(CZ_FOX_BENCH) && !defined(CZ_USER_LIB)
#include "shader.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/v3d_linked.h>
#include <cz/vfs.h>
#include <string.h>

#ifdef CZ_SHADER_PACK
extern void sl_pack_enable(bool enabled);
extern u32 sl_pack_hits(void);
#endif

#define DUMP_PATH "/tmp/shcache.bin"
enum { HEADER = 32, RECORD = 72 };

/* Little-endian fields, no implicit structure padding or kernel pointers.
 * The source fingerprint is an identifier only, never a cache lookup key. */
static u64 source_id(const void *src, size_t len)
{
    const u8 *s = src;
    u64 h = 14695981039346656037ull;
    for (size_t i = 0; i < len; ++i) h = (h ^ s[i]) * 1099511628211ull;
    return h;
}

static void append(u8 **dst, const void *data, size_t n)
{
    if (n) memcpy(*dst, data, n);
    *dst += n;
}

static void instructions(u8 **dst, const sl_ins_t *ins, u32 n)
{
    /* Do not include the uninitialized alignment byte after closed. */
    for (u32 i = 0; i < n; ++i) {
        const sl_ins_t *s = ins + i;
        u32 row[5] = {s->op | ((u32)s->cc << 8) | ((u32)s->closed << 16),
                      (u32)s->d, (u32)s->a, (u32)s->b, (u32)s->c};
        append(dst, row, sizeof(row));
    }
}

static size_t record_size(const sl_prog_t *p)
{
    return RECORD + (p->nraw + p->n + p->npre) * 20u + p->nk * 4u +
           (p->words + p->plain_words) * 8u;
}

static void shader_record(u8 **dst, const sl_prog_t *p, const char *src, size_t len, u32 kind)
{
    u64 id = source_id(src, len);
    u32 fields[16] = {kind, (u32)len, p->nraw, p->n, p->npre, p->nk, p->words,
                      p->plain_words, p->cost, p->nv, p->uniforms, p->inputs,
                      p->lookups, p->nown, 0, 0};
    append(dst, &id, sizeof(id));
    append(dst, fields, sizeof(fields));
    instructions(dst, p->raw, p->nraw);
    instructions(dst, p->ins, p->n);
    instructions(dst, p->pre, p->npre);
    append(dst, p->k, p->nk * 4u);
    append(dst, p->code, p->words * 8u);
    append(dst, p->plain, p->plain_words * 8u);
}

static int dump_cache(u32 *count, u32 *bytes)
{
    u32 fields[6] = {0};
    sl_cache_stats(&fields[2], &fields[3], &fields[4]);
    const u64 revision = sl_cache_revision();
    const unsigned linked = cz__gl_linked_count();
    /* The retained size includes source, layout and allocation headers.
     * Each record header is smaller than its resident program. */
    size_t cap = HEADER + fields[4] + linked * 3u * (RECORD + SL_NATIVE_WORDS * 8u);
    u8 *data = cz_malloc(cap);
    if (!data) return -CZ_ENOMEM;
    u8 *dst = data + HEADER;
    int rc = -CZ_EIO;
    /* Copy the small linked cache before yielding. Never hold a borrowed
     * pointer across a scheduling point, including VFS and tty calls. */
    for (unsigned i = 0; i < linked; ++i) {
        const void *key;
        size_t len;
        const sl_native_t *p = cz__gl_linked_get(i, &key, &len);
        if (!p) goto done;
        u64 id = source_id(key, len);
        const sl_native_code_t *parts[] = {&p->cs, &p->vs, &p->fs};
        for (unsigned j = 0; j < 3; ++j) {
            u32 n = parts[j]->words;
            if (n > SL_NATIVE_WORDS) goto done;
            u32 meta[16] = {3 + j, (u32)len, 0, 0, 0, 0, n};
            append(&dst, &id, sizeof(id));
            append(&dst, meta, sizeof(meta));
            append(&dst, parts[j]->code, n * 8u);
            ++fields[1];
        }
    }
    for (unsigned i = 0; ; ++i) {
        const char *src;
        size_t len;
        u32 kind;
        const sl_prog_t *p = sl_cache_get(i, &src, &len, &kind);
        if (!p) break;
        if (record_size(p) > cap - (size_t)(dst - data)) goto done;
        shader_record(&dst, p, src, len, kind);
        ++fields[1];
        cz_yield();
        if (revision != sl_cache_revision()) { rc = -CZ_EAGAIN; goto done; }
    }
    fields[0] = (u32)(dst - data);
    memcpy(data, "CZSHC001", 8);
    memcpy(data + 8, fields, sizeof(fields));
    rc = cz_write_file(DUMP_PATH ".part", data, fields[0]);
    if (!rc) rc = cz_rename(DUMP_PATH ".part", DUMP_PATH);
    if (rc) cz_unlink(DUMP_PATH ".part");
    *bytes = fields[0];
    *count = fields[1];
done:
    cz_free(data);
    return rc;
}

static int shcache(cz_tty_t *tty, int argc, char **argv)
{
    static bool busy;
    if (busy || argc > 2) return 1;
    const char *op = argc == 2 ? argv[1] : "stats";
    bool clear = !strcmp(op, "clear");
#ifdef CZ_SHADER_PACK
    if (!strcmp(op, "pack-on") || !strcmp(op, "pack-off")) {
        sl_pack_enable(!strcmp(op, "pack-on"));
        clear = true;
    }
#endif
    if (clear) {
        sl_cache_reset();
        cz__gl_linked_reset();
        cz_tty_printf(tty, "shcache %scleared\n", !strcmp(op, "clear") ? "" :
                      !strcmp(op, "pack-on") ? "pack-on " : "pack-off ");
        return 0;
    }
    if (!strcmp(op, "dump")) {
        u32 count = 0, bytes = 0;
        busy = true;
        int rc = dump_cache(&count, &bytes);
        busy = false;
        if (rc) {
            cz_tty_printf(tty, "shcache dump failed rc=%d\n", rc);
            return 1;
        }
        cz_tty_printf(tty, "shcache dump count=%u bytes=%u path=" DUMP_PATH "\n", count, bytes);
    } else if (strcmp(op, "stats")) return 1;
    u32 h, m, b;
    sl_cache_stats(&h, &m, &b);
    cz_tty_printf(tty, "shcache shader hits=%u misses=%u bytes=%u\n", h, m, b);
    cz__gl_linked_stats(&h, &m, &b);
    cz_tty_printf(tty, "shcache linked hits=%u misses=%u bytes=%u\n", h, m, b);
#ifdef CZ_SHADER_PACK
    cz_tty_printf(tty, "shcache pack hits=%u\n", sl_pack_hits());
#endif
    return 0;
}
#ifdef CZ_SHADER_PACK
CZ_SHELL_CMD(shcache, "shcache [stats|dump|clear|pack-on|pack-off] - shader cache diagnostics", shcache);
#else
CZ_SHELL_CMD(shcache, "shcache [stats|dump|clear] - shader cache diagnostics", shcache);
#endif
#endif
