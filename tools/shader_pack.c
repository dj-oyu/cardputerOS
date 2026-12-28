/* Build-only producer. Use the same IR, QPU emitter and scheduler as the OS.
 * The image is private to one build and never accepted from the filesystem. */
#include "shader_stage.h"
#include "v3d_qpu_sched.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

u32 cz_v3d_pack(u64 *code, u32 words) { return v3d_qpu_pack_program(code, words); }

static void write_bytes(const void *ptr, size_t bytes)
{
    if (bytes && fwrite(ptr, 1, bytes, stdout) != bytes) exit(1);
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
    sl_prog_t header = *p;
    header.ins = header.raw = header.pre = NULL;
    header.code = header.plain = NULL;
    header.k = NULL;
    write_bytes(&header, sizeof(header));
    if (kind) write_bytes(&layout, sizeof(layout));
#define WRITE(field, count) write_bytes(p->field, p->count * sizeof(*p->field))
    WRITE(raw, nraw);
    WRITE(ins, n);
    WRITE(pre, npre);
    WRITE(k, nk);
    WRITE(code, words);
    WRITE(plain, plain_words);
#undef WRITE
    sl_free(p);
    return 0;
}
