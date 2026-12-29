#pragma once
#include "shader_stage.h"
#include <cz/v3d_linked.h>

bool sl_native_sprite(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out);
bool sl_native_vertex(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out);
bool sl_native_fragment(const sl_prog_t *p, const sl_stage_t *s, const u8 *from, sl_native_t *out);
