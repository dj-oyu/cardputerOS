#pragma once
#include "shader_stage.h"
#include <cz/v3d_linked.h>

/* One tile of 16 lanes in SoA order, max(1,attr_slots) input rows,
 * gl_Position, gl_PointSize and vary_slots output rows. The dispatcher
 * adds DMA addresses around the emitted vertex-uniform tokens. */
bool sl_native_feedback(const sl_prog_t *p, const sl_stage_t *s, sl_native_code_t *out);
/* Variant without instance-uniform specialization for divisor-zero
 * attributes spanning a wide VPM record. */
bool sl_native_vertex_vpm(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out, bool sprites);
bool sl_native_sprite(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out);
bool sl_native_vertex(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out);
/* Replace only the vertex path of a linked triangle program. Input records
 * contain clip XYZW followed by out->vary unmodified varying scalars. */
bool sl_native_prevertex(sl_native_t *out, bool pixel_grid);
bool sl_native_direct(const sl_prog_t *p, const sl_stage_t *s, const u8 *from, sl_native_t *out,
                      const sl_native_image_t *images);
bool sl_native_fragment(const sl_prog_t *p, const sl_stage_t *s, const u8 *from, sl_native_t *out);
