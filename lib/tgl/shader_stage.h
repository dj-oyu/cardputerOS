/* Optional WebGL interface for shader.c. sl_compile() keeps its original
 * fragment-only language, built-ins and QPU input conventions. */
#pragma once
#include "shader.h"

/* The vertex evaluator has a single scalar namespace. Fragment stages
 * and the sketch VM reserve slots from SL_U_TEX for built-ins. */
enum { SL_VERTEX_UNIFORMS = 128 * 4 };

typedef struct {
    char name[64];
    u32 type;                  /* GL enum */
    u32 offset;                /* scalar slot, or texture index for sampler2D */
    u32 count;                 /* number of elements, one for a scalar/vector/matrix */
    bool is_array;             /* distinguish x[1] from x at link and reflection */
    u8 location_plus_one;      /* zero for automatic location */
    u16 block_word;            /* std140 word offset, relative to the block */
} sl_field_t;

typedef struct {
    char name[64];
    u16 first, count, words;
} sl_block_t;

typedef struct {
    bool vertex, point_coord, derivatives, pixel_grid;
    bool integer_ops;          /* raw unsigned words; ELF submits remain restricted */
    i32 point_size;             /* vertex operand, defaults to 1.0 */
    u32 cube_mask;             /* sampler indices that require cube binding */
    u32 volume_mask, array_mask;
    u32 nblock;
    sl_block_t block[8];
    u32 nattr, nvary, nuniform, nsampler, attr_slots, vary_slots;
    sl_field_t attr[8], vary[16], uniform[32];
    /* Operand IDs in p->raw. Negative means constant p->k[~id]. */
    i32 position[4];           /* gl_Position or gl_FragColor */
    i32 outputs[32];           /* vary[].offset or 4*fragment location */
    u32 color_mask;            /* bit per declared fragment output */
    i32 discard;               /* nonzero skips all per-fragment updates */
} sl_stage_t;

/* Cache-only lookup for a graphics stage. Same ownership as sl_compile_stage,
 * but a miss returns NULL without invoking the compiler or requiring SL_STACK. */
sl_prog_t *sl_cached_stage(const char *src, size_t len, sl_stage_t *stage);

enum { SL_POINT_COORD = 4 + 32 }; /* follows the packed varying slots */

/* Set stage->vertex first. For SL_VARY, a=0..3 is gl_FragCoord.xyzw,
 * a=4+offset is a vertex attribute or a fragment varying. Each shader has
 * its own offsets, so the linker must match by name and type. Use the raw
 * operations directly, not the screen-space sl_tidy()/sl_qpu() path. */
sl_prog_t *sl_compile_stage(const char *src, size_t len, tgl_error_t *err, sl_stage_t *stage);
#ifndef CZ_USER_LIB
/* Kernel compilation of an ELF process's private sources bypasses the global
 * IR cache and optional shader pack in both directions. */
sl_prog_t *sl_compile_private_stage(const char *src, size_t len, tgl_error_t *err, sl_stage_t *stage);
#endif
