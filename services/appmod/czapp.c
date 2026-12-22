/* .app packages: checking and linking (see czapp.h). */
#include "czapp.h"
#include <string.h>

u32 czapp_crc32(u32 crc, const void *data, size_t n)
{
    static const u32 t[16] = {
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c,
    };
    const u8 *p = data;
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ t[crc & 15];
        crc = (crc >> 4) ^ t[crc & 15];
    }
    return ~crc;
}

u64 czapp_hash(const char *s)
{
    u64 h = 0xcbf29ce484222325ull;
    while (*s)
        h = (h ^ (u8)*s++) * 0x100000001b3ull;
    return h;
}

uintptr_t czapp_lookup(const czapp_export_t *tab, size_t n, u64 hash)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (tab[mid].hash == hash)
            return tab[mid].addr;
        if (tab[mid].hash < hash)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}

static bool in_file(const czapp_hdr_t *h, u32 off, u32 count, u32 size)
{
    return off % 8 == 0 && off >= sizeof(*h) && (u64)off + (u64)count * size <= h->file_size;
}

static bool is_string(const char *s, size_t n) { return s[0] && memchr(s, 0, n) != NULL; }

const char *czapp_check_header(const czapp_hdr_t *h, u64 file_size, u32 abi)
{
    if (file_size < sizeof(*h) || memcmp(h->magic, CZAPP_MAGIC, 8) != 0)
        return "not an app package";
    if (h->abi != abi)
        return h->abi > abi ? "needs a newer CardputerOS" : "built for an older CardputerOS: rebuild it";
    if (h->file_size != file_size || file_size > CZAPP_MAX_FILE)
        return "incomplete file";
    if (!is_string(h->id, sizeof(h->id)) || !is_string(h->title, sizeof(h->title)) ||
        !memchr(h->version, 0, sizeof(h->version)))
        return "bad header";
    for (const char *c = h->id; *c; c++)          /* the id becomes a file name */
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_'))
            return "bad header";
    if (h->img_size > h->mem_size || h->mem_size > CZAPP_MAX_MEM || h->main >= h->img_size || h->main % 4 ||
        h->cmd_count > CZAPP_MAX_CMDS || h->str_size == 0 ||
        !in_file(h, h->img_off, h->img_size, 1) || !in_file(h, h->str_off, h->str_size, 1) ||
        !in_file(h, h->rel_off, h->rel_count, sizeof(czapp_rel_t)) ||
        !in_file(h, h->imp_off, h->imp_count, sizeof(czapp_imp_t)) ||
        !in_file(h, h->fix_off, h->fix_count, sizeof(czapp_fix_t)) ||
        !in_file(h, h->cmd_off, h->cmd_count, sizeof(czapp_cmd_t)) ||
        (h->icon_off && !in_file(h, h->icon_off, CZAPP_ICON_SIZE, 1)))
        return "bad header";
    return NULL;
}

static bool slot_ok(const czapp_hdr_t *h, u32 slot)
{
    return slot % 8 == 0 && (u64)slot + 8 <= h->img_size;
}

const char *czapp_check(const u8 *file, size_t n, u32 abi)
{
    const czapp_hdr_t *h = (const czapp_hdr_t *)file;
    const char *e = czapp_check_header(h, n, abi);
    if (e)
        return e;
    czapp_hdr_t copy = *h;
    copy.crc = 0;
    if (czapp_crc32(czapp_crc32(0, &copy, sizeof(copy)), file + sizeof(copy), n - sizeof(copy)) != h->crc)
        return "damaged file (checksum)";
    if (file[h->str_off + h->str_size - 1] != 0)
        return "bad string table";
    const czapp_rel_t *rel = (const czapp_rel_t *)(file + h->rel_off);
    for (u32 i = 0; i < h->rel_count; i++)
        if (!slot_ok(h, rel[i].slot) || rel[i].target > h->mem_size)
            return "bad relocation";
    const czapp_imp_t *imp = (const czapp_imp_t *)(file + h->imp_off);
    for (u32 i = 0; i < h->imp_count; i++)
        if (imp[i].name >= h->str_size)
            return "bad import";
    const czapp_fix_t *fix = (const czapp_fix_t *)(file + h->fix_off);
    for (u32 i = 0; i < h->fix_count; i++)
        if (!slot_ok(h, fix[i].slot) || fix[i].imp >= h->imp_count)
            return "bad relocation";
    const czapp_cmd_t *cmd = (const czapp_cmd_t *)(file + h->cmd_off);
    for (u32 i = 0; i < h->cmd_count; i++)
        if (cmd[i].name >= h->str_size || cmd[i].help >= h->str_size || cmd[i].fn >= h->img_size ||
            cmd[i].fn % 4)
            return "bad command";
    return NULL;
}

const char *czapp_missing(const u8 *file, const czapp_export_t *tab, size_t n)
{
    const czapp_hdr_t *h = (const czapp_hdr_t *)file;
    const czapp_imp_t *imp = (const czapp_imp_t *)(file + h->imp_off);
    for (u32 i = 0; i < h->imp_count; i++)
        if (!imp[i].weak && !czapp_lookup(tab, n, imp[i].hash))
            return (const char *)file + h->str_off + imp[i].name;
    return NULL;
}

void czapp_link(const u8 *file, u8 *mem, const czapp_export_t *tab, size_t n)
{
    const czapp_hdr_t *h = (const czapp_hdr_t *)file;
    memcpy(mem, file + h->img_off, h->img_size);
    memset(mem + h->img_size, 0, h->mem_size - h->img_size);
    const czapp_rel_t *rel = (const czapp_rel_t *)(file + h->rel_off);
    for (u32 i = 0; i < h->rel_count; i++)
        *(u64 *)(mem + rel[i].slot) = (u64)(uintptr_t)mem + rel[i].target;
    const czapp_imp_t *imp = (const czapp_imp_t *)(file + h->imp_off);
    const czapp_fix_t *fix = (const czapp_fix_t *)(file + h->fix_off);
    for (u32 i = 0; i < h->fix_count; i++) {
        /* a weak symbol the kernel lacks is NULL, whatever the addend */
        u64 a = czapp_lookup(tab, n, imp[fix[i].imp].hash);
        *(u64 *)(mem + fix[i].slot) = a ? a + (u64)fix[i].addend : 0;
    }
}
