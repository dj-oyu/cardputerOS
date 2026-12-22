/* The .app package: a position-independent image, what to patch in it, and
 * the kernel symbols it needs.  Written by tools/appsdk.py (pack), which must
 * be changed together with this file.  Little endian, all offsets from the
 * start of the file; offsets into the image are called "image offsets".
 *
 * This part is plain C on a buffer: tests/host/appmod runs it on the host. */
#pragma once
#include <cz/types.h>

#define CZAPP_MAGIC     "CZAPP\r\n\1"      /* 8 bytes; the last is the format version */
#define CZAPP_MAX_FILE  (16u << 20)
#define CZAPP_MAX_MEM   (64u << 20)
#define CZAPP_MAX_CMDS  8
#define CZAPP_ICON_SIZE (32u * 32u * 2u)
#define CZAPP_ALIGN     4096u              /* the image must start on a page (ADRP) */

typedef struct {
    char magic[8];
    u32  abi;                    /* CZ_APP_ABI                                 */
    u32  file_size;
    u32  crc;                    /* CRC-32 of the file with this field as 0    */
    u32  flags;                  /* CZ_APP_F_*                                 */
    i32  order;
    u16  color;
    char glyph;
    u8   pad;
    char id[24], title[32], version[16];
    u32  icon_off;               /* 32x32 RGB565, or 0                         */
    u32  img_off, img_size;      /* code and data                              */
    u32  mem_size;               /* img_size + zeroed memory                   */
    u32  rel_off, rel_count;     /* czapp_rel_t                                */
    u32  imp_off, imp_count;     /* czapp_imp_t                                */
    u32  fix_off, fix_count;     /* czapp_fix_t                                */
    u32  cmd_off, cmd_count;     /* czapp_cmd_t                                */
    u32  str_off, str_size;      /* NUL-terminated strings; the last byte is 0 */
    u32  main;                   /* image offset of the app's main()           */
    u32  reserved[7];
} czapp_hdr_t;
_Static_assert(sizeof(czapp_hdr_t) == 192, "czapp_hdr_t: also in tools/appsdk.py");

typedef struct { u32 slot, target; } czapp_rel_t;     /* *(slot) = base + target          */
typedef struct { u64 hash; u32 name, weak; } czapp_imp_t;   /* name: offset in strings    */
typedef struct { u32 slot, imp; i64 addend; } czapp_fix_t;  /* *(slot) = import + addend  */
typedef struct { u32 name, help, fn, pad; } czapp_cmd_t;    /* strings, image offset      */

typedef struct { u64 hash; uintptr_t addr; } czapp_export_t;     /* sorted by hash */

u32 czapp_crc32(u32 crc, const void *data, size_t n);            /* start with 0 */
u64 czapp_hash(const char *name);                                /* FNV-1a 64    */
uintptr_t czapp_lookup(const czapp_export_t *tab, size_t n, u64 hash);   /* 0: no */

/* All functions return NULL when all is well, else what is wrong. */

/* The header alone, against the size of the file: every table is in range. */
const char *czapp_check_header(const czapp_hdr_t *h, u64 file_size, u32 abi);
/* A whole file (8-byte aligned): header, checksum and the content of every
 * table.  After this, czapp_link() cannot go out of bounds. */
const char *czapp_check(const u8 *file, size_t n, u32 abi);
/* The first symbol a checked file needs that the table lacks; NULL: none. */
const char *czapp_missing(const u8 *file, const czapp_export_t *tab, size_t n);
/* Build the image of a checked file in mem (mem_size bytes, CZAPP_ALIGN). */
void czapp_link(const u8 *file, u8 *mem, const czapp_export_t *tab, size_t n);
