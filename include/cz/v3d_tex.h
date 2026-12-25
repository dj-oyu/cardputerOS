/* cz/v3d_tex.h — textures for the V3D's TMUs (drivers/vc/v3d_tex.c).
 *
 * RGBA8888 in the TMU's own tiled layout, any size up to 1024x1024, with room for
 * all mip levels.  A plain memory format: it works without a V3D too.
 * Writing while the V3D draws with the texture is the caller's mistake. */
#pragma once
#include <cz/types.h>

/* tex_mode of cz_v3d_gl_fx_t: the low byte is the TMU's (parameter word 1) */
enum {
    CZ_V3D_TEX_REPEAT = 0, CZ_V3D_TEX_CLAMP = 1, CZ_V3D_TEX_MIRROR = 2,
    CZ_V3D_TEX_MAG_NEAREST = 1u << 7,
    CZ_V3D_TEX_LINEAR = 0, CZ_V3D_TEX_NEAREST = 1,
    CZ_V3D_TEX_NEAREST_MIP_NEAREST = 2, CZ_V3D_TEX_NEAREST_MIP_LINEAR = 3,    /* the filter in a level, between levels */
    CZ_V3D_TEX_LINEAR_MIP_NEAREST = 4, CZ_V3D_TEX_LINEAR_MIP_LINEAR = 5,
};
#define CZ_V3D_TEX_MODE(wrap_s, wrap_t, min, mag_nearest) \
    ((u32)(wrap_s) | (u32)(wrap_t) << 2 | (u32)(min) << 4 | ((mag_nearest) ? CZ_V3D_TEX_MAG_NEAREST : 0u))

#define CZ_V3D_TEX_MAX_SIZE 1024u
#define CZ_V3D_TEX_MAX      128u                /* textures at a time */
/* The texture (> 0), or -CZ_EINVAL, -CZ_ENOMEM.  Its pixels are undefined. */
int  cz_v3d_tex_create(u32 w, u32 h);
/* A picture that the V3D can draw into (cz_v3d_user_pass()) and read as a
 * texture afterwards: level 0 only, width and height multiples of 32, black
 * and transparent (all bits 0) at first.  The functions below work on it too. */
#define CZ_V3D_TARGET_STEP  32u
#define CZ_V3D_TARGET_MAX_W 320u
#define CZ_V3D_TARGET_MAX_H 192u
int  cz_v3d_target_create(u32 w, u32 h);
/* All levels black and transparent (all bits 0). */
void cz_v3d_tex_clear(int tex);
/* Nothing of the V3D may still run with it.  A pass is over when its function
 * returns, also with an error: a V3D that hangs is reset first. */
void cz_v3d_tex_free(int tex);
u32  cz_v3d_tex_levels(int tex);                /* down to 1x1; 0: no such texture */
void cz_v3d_tex_size(int tex, u32 level, u32 *w, u32 *h);
/* A rectangle of one level; pixels are r | g << 8 | b << 16 | a << 24. */
int  cz_v3d_tex_write(int tex, u32 level, u32 x, u32 y, u32 w, u32 h, const u32 *px, u32 stride);
u32  cz_v3d_tex_pixel(int tex, u32 level, u32 x, u32 y);
/* Fill the levels below 0 from it. */
void cz_v3d_tex_build_levels(int tex);
/* The driver's: where a target is, NULL when it is none. */
u8  *cz_v3d_target_memory(int tex, u32 *w, u32 *h);
/* The TMU's configuration words, or false. */
bool cz_v3d_tex_config(int tex, u32 mode, u32 p[2]);
