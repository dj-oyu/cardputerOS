/* Git's own object formats, SHA-1: packs, deltas, trees.  Portable and
 * without the database, see tests/host/czgit.  Everything here comes from
 * a server and is checked before use. */
#pragma once
#include <cz/types.h>

enum { GIT_COMMIT = 1, GIT_TREE, GIT_BLOB, GIT_TAG };
enum { GIT_M_DIR = 040000, GIT_M_FILE = 0100644, GIT_M_EXEC = 0100755, GIT_M_LINK = 0120000, GIT_M_SUB = 0160000 };

void gitpack_hex(const u8 id[20], char text[41]);
bool gitpack_unhex(const char *text, u8 id[20]);
void gitpack_id(int type, const void *data, size_t len, u8 id[20]);

/* ---- reading ---- */
typedef struct {
    u32 off;                    /* of the zlib data */
    u32 size;                   /* of the object, for a delta of the delta */
    int base;                   /* index of a delta's base, -1 = none or unknown */
    u8  type;                   /* resolved; 0 = could not be resolved */
    u8  kind;                   /* as stored: 1-4, 6 (offset delta), 7 (reference delta) */
    u8  id[20], ref[20];
} gitpack_obj_t;

#define GITPACK_CACHE 32
typedef struct {
    const u8 *data;             /* the caller's, unchanged while the pack is open */
    size_t len;
    gitpack_obj_t *obj;
    u32 count;
    u32 *sorted;                /* by id */
    struct { int idx; u8 *buf; u32 len, used; } cache[GITPACK_CACHE];
    u32 clock;
    size_t cached;
    const char *why;            /* reason of the last error */
} gitpack_t;

int  gitpack_open(gitpack_t *p, const u8 *data, size_t len);
void gitpack_close(gitpack_t *p);
int  gitpack_find(const gitpack_t *p, const u8 id[20]);          /* index or -1 */
/* The contents; valid until the next gitpack_read.  NULL: p->why. */
const u8 *gitpack_read(gitpack_t *p, int idx, u32 *len);

/* ---- trees ---- */
typedef struct {
    u32 mode;
    const char *name;           /* in the tree's data, NUL-terminated */
    const u8 *id;
} gitpack_entry_t;
/* 1 = entry, 0 = end, -1 = damaged.  *pos starts at 0. */
int  gitpack_tree_next(const u8 *data, size_t len, size_t *pos, gitpack_entry_t *e);
/* Git's order: a directory sorts as if its name ended in '/' */
int  gitpack_entry_cmp(const char *a, u32 amode, const char *b, u32 bmode);

/* ---- writing ---- */
typedef struct {
    u8 *buf;
    size_t len, cap, max;
    u32 count;
    bool failed;
} gitpack_out_t;
void gitpack_begin(gitpack_out_t *o, size_t max);
int  gitpack_add(gitpack_out_t *o, int type, const void *data, size_t len);
int  gitpack_end(gitpack_out_t *o);          /* count and checksum; -1 also after a failed add */
