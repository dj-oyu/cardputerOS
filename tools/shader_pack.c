/* Build-only producer. Use the same IR, QPU emitter and scheduler as the OS.
 * The image is private to one build and never accepted from the filesystem. */
#include "shader_stage.h"
#include "v3d_qpu_sched.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

u32 cz_v3d_pack(u64 *code, u32 words) { return v3d_qpu_pack_program(code, words); }

static void write_bytes(const void *ptr, size_t bytes)
{
    if (bytes && fwrite(ptr, 1, bytes, stdout) != bytes) exit(1);
}

/* Native IR contains one alignment byte. It must not carry compiler
 * scratch data into a reproducible kernel image. */
static void write_ir(const sl_ins_t *ins, size_t count)
{
    _Static_assert(sizeof(sl_ins_t) == 20 && offsetof(sl_ins_t, d) == 4, "IR record");
    for (size_t i = 0; i < count; ++i) {
        unsigned char bytes[sizeof(*ins)];
        memcpy(bytes, ins + i, sizeof(bytes));
        bytes[3] = 0;
        write_bytes(bytes, sizeof(bytes));
    }
}

/* The base and all specialized programs use the same pointer-free record.
 * Only the base may carry a stage layout or have children. */
static void write_program(const sl_prog_t *p, const sl_stage_t *layout)
{
    sl_prog_t header;
    memcpy(&header, p, sizeof(header));
    header.ins = header.raw = header.pre = NULL;
    header.code = header.plain = NULL;
    header.k = NULL;
    memset(header.variant, 0, sizeof(header.variant));
    write_bytes(&header, sizeof(header));
    if (layout) write_bytes(layout, sizeof(*layout));
    write_ir(p->raw, p->nraw);
    write_ir(p->ins, p->n);
    write_ir(p->pre, p->npre);
    write_bytes(p->k, p->nk * sizeof(*p->k));
    write_bytes(p->code, p->words * sizeof(*p->code));
    write_bytes(p->plain, p->plain_words * sizeof(*p->plain));
}

int main(int argc, char **argv)
{
    if (argc != 2 || sizeof(void *) != 8 || *(unsigned char *)&(int){1} != 1) return 1;
    char src[65536];
    size_t len = fread(src, 1, sizeof(src), stdin);
    if (!len || !feof(stdin)) return 1;
    tgl_error_t err;
    int kind = atoi(argv[1]);
    sl_stage_t layout = {.vertex = kind == 1};
    sl_prog_t *p = kind ? sl_compile_stage(src, len, &err, &layout)
                        : sl_compile_qpu(src, len, &err, false);
    if (!p) { fprintf(stderr, "shader: %s\n", err.msg); return 1; }
    u32 sizes[] = {sizeof(*p), sizeof(layout), sizeof(sl_ins_t)};
    write_bytes(sizes, sizeof(sizes));
    write_program(p, kind ? &layout : NULL);
    const unsigned slots = sizeof(p->variant) / sizeof(p->variant[0]);
    u32 mask = 0;
    for (unsigned i = 0; i < slots; ++i)
        if (p->variant[i]) mask |= 1u << i;
    write_bytes(&mask, sizeof(mask));
    for (unsigned i = 0; i < slots; ++i)
        if (p->variant[i]) write_program(p->variant[i], NULL);
    sl_free(p);
    return 0;
}
