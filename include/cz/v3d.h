/* cz/v3d.h — VideoCore IV V3D hardware 3D (tile binning + QPU rendering).

   Only real BCM2710A1 / BCM283x-class V3D hardware has the 3D block, so every
   entry point degrades cleanly on QEMU and the emulator (`present == false`).
   All buffers the GPU reads come from cz_dma_alloc() and are handed to it as
   VideoCore bus addresses (CZ_DMA_BUS(), the 0xC0000000 L2-uncached alias).
   See docs/modules/v3d-tinygl.md. */
#pragma once
#include <cz/types.h>

/* One NV vertex as the TinyGL frontend emits it into the V3D vertex buffer:
 * screen-space X/Y in 12.4 fixed point, depth for the HW Z-buffer, 1/w for
 * perspective interpolation and the Gouraud colour as three float varyings.
 * Total 24 bytes, num_varyings = 3 (see docs/modules/v3d-tinygl.md §2.3). */
typedef struct {
    i16 xs;                 /* 12.4 fixed-point screen X                */
    i16 ys;                 /* 12.4 fixed-point screen Y                */
    float zs;                 /* 0.0f .. 1.0f -> 24-bit hardware Z        */
    float rhw;                /* 1.0f / w                                  */
    float r, g, b;            /* interpolated colour / raytrace varyings   */
} cz_v3d_nv_vertex_t;

/* One vertex of the GL path (vertex work on the QPUs): object space, as
 * glVertex3f / glNormal3f / glColor3f gave it.  36 bytes. */
typedef struct {
    float x, y, z;
    float nx, ny, nz;
    float r, g, b;            /* 0..1                                      */
} cz_v3d_gl_vertex_t;

/* What a draw's pixels need beyond Gouraud colours: the word `shader` of
 * cz_v3d_gl_fx_t (drivers/vc/v3d_fx_shader.h builds a program for each). */
enum {
    CZ_V3D_FX_TEX = 1u << 0,        /* a texture, and which channels it has   */
    CZ_V3D_FX_TEX_RGB = 1u << 1, CZ_V3D_FX_TEX_A = 1u << 2,
    CZ_V3D_FX_BLEND = 1u << 11,
    CZ_V3D_FX_ENV_MODULATE = 0, CZ_V3D_FX_ENV_REPLACE, CZ_V3D_FX_ENV_DECAL, CZ_V3D_FX_ENV_BLEND, CZ_V3D_FX_ENV_ADD,
    CZ_V3D_FX_FOG_LINEAR = 1, CZ_V3D_FX_FOG_EXP, CZ_V3D_FX_FOG_EXP2,
    CZ_V3D_FX_ALPHA_LESS = 1, CZ_V3D_FX_ALPHA_LEQUAL, CZ_V3D_FX_ALPHA_GREATER, CZ_V3D_FX_ALPHA_GEQUAL,
    CZ_V3D_FX_ALPHA_EQUAL, CZ_V3D_FX_ALPHA_NOTEQUAL,
    CZ_V3D_FX_EQ_ADD = 0, CZ_V3D_FX_EQ_SUB, CZ_V3D_FX_EQ_REVSUB, CZ_V3D_FX_EQ_MIN, CZ_V3D_FX_EQ_MAX,
    CZ_V3D_BLEND_ZERO = 0, CZ_V3D_BLEND_ONE, CZ_V3D_BLEND_SRC_COLOR, CZ_V3D_BLEND_INV_SRC_COLOR,
    CZ_V3D_BLEND_DST_COLOR, CZ_V3D_BLEND_INV_DST_COLOR, CZ_V3D_BLEND_SRC_ALPHA, CZ_V3D_BLEND_INV_SRC_ALPHA,
    CZ_V3D_BLEND_DST_ALPHA, CZ_V3D_BLEND_INV_DST_ALPHA, CZ_V3D_BLEND_SRC_ALPHA_SATURATE,
};
#define CZ_V3D_FX_ENV(w)   ((w) >> 3 & 7u)
#define CZ_V3D_FX_FOG(w)   ((w) >> 6 & 3u)
#define CZ_V3D_FX_ALPHA(w) ((w) >> 8 & 7u)      /* 0: no alpha test           */
#define CZ_V3D_FX_SRC(w)   ((w) >> 12 & 15u)
#define CZ_V3D_FX_DST(w)   ((w) >> 16 & 15u)
#define CZ_V3D_FX_EQ(w)    ((w) >> 20 & 7u)
#define CZ_V3D_FX_MASK(w)  ((w) >> 23 & 15u)    /* channels r g b a NOT written; 15: Z only */

/* The state of a draw with CZ_V3D_HOW_FX.  Its vertices carry no normal: nx ny
 * are s t and nz is alpha. */
typedef struct {
    u32   shader;             /* CZ_V3D_FX_*                               */
    u8    zfunc, zwrite;      /* 0 NEVER, LESS, EQUAL, LEQUAL, GREATER, NOTEQUAL, GEQUAL, 7 ALWAYS */
    u8    offset;             /* add offs[] to the depth                   */
    u8    faces;              /* which triangles: 1 counter-clockwise, 2 clockwise, 3 all */
    i16   clip[4];            /* x y w h in pixels: nothing is drawn outside */
    u32   tex;                /* cz_v3d_tex_create()                       */
    u32   tex_mode;           /* CZ_V3D_TEX_*                              */
    float fog[2];             /* linear: scale and offset (f = [1] - W * [0]); others: the exponent's factor */
    float fog_rgb[3];
    float alpha_ref;
    float offs[2];            /* glPolygonOffset's factor and units        */
    float env[3];             /* CZ_V3D_FX_ENV_BLEND's colour              */
} cz_v3d_gl_fx_t;
enum {
    CZ_V3D_HOW_FX = 1,        /* `fx` holds the state, `lit` is false      */
    CZ_V3D_HOW_LESS = 2,      /* the depth test is LESS, not LEQUAL        */
    CZ_V3D_HOW_LINES = 4, CZ_V3D_HOW_POINTS = 8,   /* 6 vertices are a line's / a point's quad */
};

/* One draw of the GL path: a range of the GL vertex buffer and the state it
 * is drawn with.  The coordinate shader (binning) and the vertex shader
 * (rendering) transform and light the vertices on the QPUs, and the binner
 * clips them against the near plane. */
typedef struct {
    u32   first, count;       /* vertices of cz_v3d_gl_vertex_buffer()    */
    u32   mode;               /* CZ_V3D_PRIM_*                             */
    bool  lit;                /* GL_LIGHT0: ambient + directional diffuse  */
    bool  depth_test, cull_back;
    u8    how;                /* CZ_V3D_HOW_*, 0: as before there were any */
    float mvp[16];            /* projection * modelview, column-major      */
    union {
        struct {
            float nmat[9];    /* for normals: the modelview's upper 3x3, column-major */
            float light[3];   /* eye-space direction the light shines along */
            float amb[3], diff[3];
        };
        cz_v3d_gl_fx_t fx;
    };
    float vp[4];              /* viewport x, y, w, h in pixels (y down)    */
} cz_v3d_gl_draw_t;
#define CZ_V3D_GL_MAX_DRAWS 2048u
#define CZ_V3D_GL_UNIF_BYTES 160u   /* from one draw's uniforms to the next */

/* Drawing modes understood by cz_v3d_submit_frame() (the V3D "Vertex Array
 * Primitives" mode field: GL_ARRAY_TRIANGLE* in vc4_packet.xml). */
enum {
    CZ_V3D_PRIM_TRIANGLES = 4,
    CZ_V3D_PRIM_TRIANGLE_STRIP = 5,
    CZ_V3D_PRIM_TRIANGLE_FAN = 6,
};

/* Built-in QPU fragment shaders pre-assembled in DMA microcode memory. */
typedef enum {
    CZ_V3D_FS_GOURAUD  = 0,  /* default 17-word Gouraud RGB shader (3 varyings) */
    CZ_V3D_FS_DUMMY    = 1,  /* solid-white diagnostic shader (0 varyings)      */
    CZ_V3D_FS_RAYTRACE = 2,  /* QPU hardware raytracing shader (2 varyings)     */
    CZ_V3D_FS_RAYTRACE_HEAVY = 3, /* heavy raytracer: loops, N spheres, S spp, B bounces */
    CZ_V3D_FS_USER     = 4,  /* the program of cz_v3d_user_shader() (2 varyings) */
    CZ_V3D_FS_RINGS = 5, CZ_V3D_FS_PLASMA, CZ_V3D_FS_CHECKER,
    CZ_V3D_FS_JULIA, CZ_V3D_FS_LENS,
} cz_v3d_fs_id_t;

/* Maximum 32-bit uniform words accepted per frame by cz_v3d_submit_frame(). */
#define CZ_V3D_MAX_UNIFORMS 256u

/* Uniform layout for CZ_V3D_FS_RAYTRACE_HEAVY (words; floats as IEEE bits).
 * Word 0 is the stream's own bus address: the driver fills it in (the shader
 * re-reads the tables by pointing the uniform stream back at them), and so
 * are the words from CZ_V3D_RTH_U_BASIS on.  Scene: a checkerboard floor under a rippled water surface, spheres, a sun
 * (direction L) and fog in the air and in the water. */
enum {
    CZ_V3D_RTH_U_SELF      = 0,
    CZ_V3D_RTH_U_CAM_Y     = 1,   /* camera at (0, cam_y, cam_z), looking down -Z */
    CZ_V3D_RTH_U_CAM_Z     = 2,
    CZ_V3D_RTH_U_L_X       = 3,   /* normalized direction towards the sun        */
    CZ_V3D_RTH_U_L_Y       = 4,
    CZ_V3D_RTH_U_L_Z       = 5,
    CZ_V3D_RTH_U_FLOOR_Y   = 6,   /* checkerboard floor height                   */
    CZ_V3D_RTH_U_WATER_Y   = 7,   /* water surface height (above the floor)      */
    CZ_V3D_RTH_U_NSPH      = 8,   /* float: spheres in the table (1..12)         */
    CZ_V3D_RTH_U_NSAMP     = 9,   /* float: samples per pixel (1..8)             */
    CZ_V3D_RTH_U_NBOUNCE   = 10,  /* float: surface interactions per sample      */
    CZ_V3D_RTH_U_INVS      = 11,  /* float: 1 / samples                          */
    CZ_V3D_RTH_U_WAVE      = 12,  /* ripple phase (animate it)                   */
    CZ_V3D_RTH_U_FOG_STEPS = 13,  /* float: fog march steps per ray segment      */
    CZ_V3D_RTH_U_FOG_AIR   = 14,  /* fog density in the air (log2 units / length) */
    CZ_V3D_RTH_U_FOG_WATER = 15,  /* density under water (also scales absorption) */
    CZ_V3D_RTH_U_JITTER    = 16,  /* (dx, dy) of each sample, up to 8 samples      */
    CZ_V3D_RTH_U_WIND_X    = 32,  /* how far the wind has carried the fog (x, z)   */
    CZ_V3D_RTH_U_WIND_Z    = 33,
    CZ_V3D_RTH_U_FOG_VAR   = 34,  /* fog density variation (0: even fog)          */
    CZ_V3D_RTH_U_FLOW_X    = 35,  /* (derived) how far the current has carried it  */
    CZ_V3D_RTH_U_FLOW_Z    = 36,
    CZ_V3D_RTH_U_FLOW_VX   = 37,  /* the current's velocity (x, z), units/s       */
    CZ_V3D_RTH_U_FLOW_VZ   = 38,
    CZ_V3D_RTH_U_TIME      = 39,  /* seconds: the current and its wakes move      */
    CZ_V3D_RTH_U_SPHERES   = 40,  /* 8 words a sphere: x y z r^2 R G B m           */
    /* m < 1: opaque, m is its mirror share; m >= 1: glass with index m, RGB its tint */
    CZ_V3D_RTH_SPHERE_WORDS = 8,
    CZ_V3D_RTH_MAX_SPHERES = 12,
    CZ_V3D_RTH_MAX_SAMPLES = 8,
    CZ_V3D_RTH_MAX_BOUNCES = 12,
    /* derived by the driver before each frame (callers leave them 0): */
    CZ_V3D_RTH_U_BASIS     = 136, /* the sun's frame U, V, twice (12 words)        */
    CZ_V3D_RTH_U_SHADOW    = 148, /* 5 words a sphere (derived, read in shader order) */
    CZ_V3D_RTH_U_FLOWHDR   = 208, /* flow dir x z, offset x z, offset along dir    */
    CZ_V3D_RTH_U_WAKE      = 213, /* 6 words an obstacle: x z 1/R 1/w^2 1/len more */
    CZ_V3D_RTH_MAX_WAKES   = 6,   /* spheres through the water surface with wakes  */
    CZ_V3D_RTH_UNIF_COUNT = 213 + 6 * 6,
};

/* Uniform slot layout for CZ_V3D_FS_RAYTRACE (IEEE-754 float bits as u32). */
enum {
    CZ_V3D_RT_U_CAM_Y   = 0,  /* camera origin Y                             */
    CZ_V3D_RT_U_CAM_Z   = 1,  /* camera origin Z (zoom distance)             */
    CZ_V3D_RT_U_S1_X    = 2,  /* Sphere 1 (mirror ruby-gold) center X        */
    CZ_V3D_RT_U_S1_Y    = 3,  /* Sphere 1 center Y                           */
    CZ_V3D_RT_U_S1_Z    = 4,  /* Sphere 1 center Z                           */
    CZ_V3D_RT_U_S1_R2   = 5,  /* Sphere 1 radius^2                           */
    CZ_V3D_RT_U_S1_IR   = 6,  /* Sphere 1 1/radius                           */
    CZ_V3D_RT_U_S2_X    = 7,  /* Sphere 2 (cyan-emerald) center X            */
    CZ_V3D_RT_U_S2_Y    = 8,  /* Sphere 2 center Y                           */
    CZ_V3D_RT_U_S2_Z    = 9,  /* Sphere 2 center Z                           */
    CZ_V3D_RT_U_S2_R2   = 10, /* Sphere 2 radius^2                           */
    CZ_V3D_RT_U_S2_IR   = 11, /* Sphere 2 1/radius                           */
    CZ_V3D_RT_U_L_X     = 12, /* Normalized directional light X              */
    CZ_V3D_RT_U_L_Y     = 13, /* Normalized directional light Y              */
    CZ_V3D_RT_U_L_Z     = 14, /* Normalized directional light Z              */
    CZ_V3D_RT_U_PLANE_Y = 15, /* Checkerboard ground plane Y                 */
    CZ_V3D_RT_UNIF_COUNT = 16,
};

typedef struct {
    bool     present;        /* V3D_IDENT0 magic seen                    */
    u32      ident0, ident1, ident2;
    u32      ver;            /* tech revision from IDENT0 bits 31:24    */
    u32      rev;            /* IDENT1 bits 3:0                         */
    u32      slices;         /* IDENT1 NSLC                             */
    u32      qpus_per_slice; /* IDENT1 QUPS                             */
    u32      qpus_total;     /* slices * qpus_per_slice                 */
    u32      tmus_per_slice; /* IDENT1 TUPS/NTMU                        */
    u32      vpm_kb;         /* IDENT1 VPM size field (KB, 0 => 16 KB)  */
    i32      qpu_enable_err; /* mailbox tag 0x00030012 result           */
    bool     irq;            /* passes end by interrupt (GPU IRQ 10)    */
    u32      irqs;           /* V3D interrupts taken                    */
} cz_v3d_info_t;

/* Result of one cz_v3d_submit_frame(): the two control lists, timing and the
 * hardware counters / error state, so `v3d tri` can report ok/px/us/bfc/rfc. */
typedef struct {
    u32 bcl_words;
    u32 rcl_words;
    u32 tiles_x, tiles_y, tile_count; /* full bin grid, actual rendered tile count */
    u32 vertex_count;        /* NV vertices submitted                    */
    u32 bfc, rfc;            /* frame counters after each pass           */
    u32 errstat;             /* V3D_ERRSTAT read back                   */
    u32 ct0cs, ct1cs;        /* last control-list status                */
    u64 us;                  /* wall time of the submit                 */
    u32 bin_us, render_us;   /* each pass, start to completion          */
    bool irq;                /* completion came from the interrupt      */
} cz_v3d_stats_t;

typedef struct {
    const cz_v3d_nv_vertex_t *verts;   /* DMA-backed buffer owned by caller */
    u32   count;                        /* vertices (3 for one triangle)   */
    u32   mode;                         /* CZ_V3D_PRIM_*                   */
    int   w, h;                         /* target size (<= 320x170)        */
    u16  *out_rgb565;                   /* DMA output: w*h u16, linear     */
    u32   clear_rgb565;                 /* background colour for counting  */
    bool  depth_test;                   /* enable Z compare + Z write      */
    bool  cull_back;
    bool  store_ms;
    /* Fragment shader & uniform stream selection (0 / NULL = default Gouraud). */
    u32          fs_id;                 /* cz_v3d_fs_id_t                  */
    const u32   *uniforms;              /* optional QPU uniform words      */
    u32          num_uniforms;          /* <= CZ_V3D_MAX_UNIFORMS          */
    /* Bring-up experiments:
     *   no_prims  - do not feed primitives to the binner
     *   no_branch - the render pass stores tiles without following sub-lists
     *   dummy_fs  - use a constant-colour fragment shader with no varyings   */
    bool  no_prims;
    bool  no_branch;
    bool  dummy_fs;
    bool  minimal_rcl;
    /* panel_order: write RGB565 in the ST7789's byte order (high byte first,
     * i.e. each halfword byte-swapped in memory), so out_rgb565 can go to the
     * panel's SPI as it is.  The Gouraud shader only (NV and GL paths); the
     * tile store then does not dither, and clear_rgb565 stays a plain
     * RGB565 value. */
    bool  panel_order;
    bool  no_dither;               /* store 565 without dithering (debug) */
    /* The GL path: when draws is set, verts / count / mode / depth_test /
     * cull_back are ignored and the frame is these draws (vertices from
     * cz_v3d_gl_vertex_buffer(), Gouraud fragment shader). */
    const cz_v3d_gl_draw_t *draws;
    u32   num_draws;               /* <= CZ_V3D_GL_MAX_DRAWS            */
    bool  wait_semaphore;            /* ask the renderer to wait on the binner's
                                      * semaphore; this V3D never releases it,
                                      * so we serialize passes in software by
                                      * default and leave this off           */
    /* The GL path with vertices of the caller's own, instead of
     * cz_v3d_gl_vertex_buffer(): cz_dma_alloc(), at least 32-byte aligned. */
    const cz_v3d_gl_vertex_t *gl_verts;
    u32   gl_verts_cap;              /* how many there are: draws stay inside */
    bool msaa4; /* 32px tiles for NV display passes */
} cz_v3d_frame_t;

/* The V3D is one, and a frame waits for it: whoever comes meanwhile waits for
 * the end of that frame.  Every function here takes this lock itself; take it
 * around calls that belong together (a program and the pass that runs it).  It
 * is recursive.  Core 0 only, like the driver (cz/smp.h). */
void cz_v3d_lock(void);
void cz_v3d_unlock(void);

/* Enable the QPU power domain (mailbox tag 0x00030012), read V3D_IDENT0..2 and
 * cache them.  Returns 0 when the block is there, -CZ_ENODEV when it is not
 * (QEMU / emulator), <0 for other failures (e.g. the mailbox rejected us). */
int  cz_v3d_init(void);
bool cz_v3d_available(void);
bool cz_v3d_busy(void);
const cz_v3d_info_t *cz_v3d_get_info(void);
/* Bring-up: rebuild the raytrace shader ending before stage `stop` (2..11)
 * with a constant magenta; >= 12 restores the full shader.  Returns words. */
int cz_v3d_raytrace_debug_stop(u32 stop);
/* Pass completion by interrupt (default) or by polling. */
int cz_v3d_set_irq(bool on);
/* Experiment, off by default: early-Z drops hidden quads before their pixels
 * are shaded, in draws with a depth test.  Not tried on the device yet. */
void cz_v3d_set_early_z(bool on);
bool cz_v3d_early_z(void);
/* Run the triangle, vertex and light raytracing shaders packed (add and mul
 * operations sharing instructions, the default) or as emitted, to compare. */
int cz_v3d_set_packed(bool on);
bool cz_v3d_packed(void);

/* Hardware performance counters over the render pass of each frame (off by
 * default).  Events are the V3D PCTRS sources (VideoCore IV reference guide,
 * the same numbers as Linux vc4's VC4_PERFCNT_*): 2 quads clipped by early-Z
 * or the near / far plane, 3 quads sent on to the QPUs, 5 quads whose pixels all
 * failed the Z test after shading, 13 QPU idle cycles, 14 vertex and
 * 15 fragment shading cycles, 16 cycles executing valid instructions,
 * 17/18/19 cycles stalled on TMU / scoreboard / varyings, 20/21 instruction
 * cache hits / misses, 22/23 uniforms cache hits / misses, 28/29 L2 cache
 * hits / misses.  cz_v3d_perf_read() returns how many counters it filled. */
#define CZ_V3D_PERF_MAX 16
void cz_v3d_perf_enable(bool on);
void cz_v3d_rth_pad(u32 words);   /* experiment: shift the heavy RT program */
int  cz_v3d_perf_read(u32 events[CZ_V3D_PERF_MAX], u32 counts[CZ_V3D_PERF_MAX]);

/* One clean two-pass TBDR frame: binning control list -> V3D_CT0CA/CT0EA, then
 * the rendering control list -> V3D_CT1CA/CT1EA, both with bounded waits.
 * The RGB565 target is filled by the hardware tile stores; the caller reads it
 * after this returns (the driver keeps the required barriers).  Returns 0, or
 * -CZ_E* (-CZ_ETIMEDOUT on a wedged pass, which is reset before returning). */
int  cz_v3d_submit_frame(cz_v3d_frame_t *f, cz_v3d_stats_t *stats_out);

/* Statistics of the last submit (false when none happened yet). */
bool cz_v3d_last_stats(cz_v3d_stats_t *out);

/* Kernel diagnostics only. Keep separate from the ELF submit ABI.
 * Times measure software observation, not the GPU completion instant.
 * Checks and sleeps count the cooperative polling path only. */
typedef struct {
    u32 checks, sleeps, requested_us;
    u32 predicted_sleep_us, first_check_us, elapsed_us;
    int result;
    bool attempted, irq_wait;
} cz_v3d_pass_wait_t;

typedef struct {
    cz_v3d_pass_wait_t bin, render;
} cz_v3d_wait_stats_t;

/* Last finished wait pair, including timeout. No hardware access. */
bool cz_v3d_last_waits(cz_v3d_wait_stats_t *out);
/* Which pass timed out on the most recent submit ("bin", "render" or ""). */
const char *cz_v3d_last_stage(void);
/* Shader-record shape for experiments: 0 = the project NV record, 1 = Mesa's
 * documented V3D 2.x record with an attribute array. */
void cz_v3d_set_shader_record_variant(int v);
/* Override the shader-record flag word (bring-up experiments). */
void cz_v3d_set_shader_flags(u32 flags);

/* The NV vertex buffer the frontend writes into: DMA memory, `*max_count`
 * vertices of 24 bytes each.  cz_v3d_submit_frame() only accepts this buffer. */
cz_v3d_nv_vertex_t *cz_v3d_vertex_buffer(u32 *max_count);
/* The GL path's vertex buffer (the same memory as the NV one: a frame uses
 * one or the other). */
cz_v3d_gl_vertex_t *cz_v3d_gl_vertex_buffer(u32 *max_count);
/* The shader record (36 bytes + 2 attribute records) and uniform stream the
 * last GL frame used for draw i, for the host suite and `v3d dump`. */
const u8  *cz_v3d_gl_record(u32 i, u32 *len_out);
const u32 *cz_v3d_gl_draw_uniforms(u32 i, u32 *count_out);
/* The coordinate shader and the vertex shaders (lit / unlit). */
const u64 *cz_v3d_gl_code(u32 which, u32 *words_out);   /* 0 CS, 1 VS lit, 2 VS unlit, 3 and 4 VS of FX draws without / with a texture */

/* Diagnostics (used by `v3d dump` and by the host suite): read one V3D
 * register, reach the tile allocation memory, and reach the control lists and
 * the shader record we emitted for the last frame. */
u32  cz_v3d_hw_read(u32 off);
void cz_v3d_hw_write(u32 off, u32 val);   /* bring-up experiments only */
/* What a DMA chain needs to run the last submitted frame again on its own
 * (drivers/vc/v3d_dma_chain.c): control lists and overflow pool as V3D bus
 * addresses, and draw 0's uniform stream (GL frames only, else NULL). */
typedef struct {
    u32  bcl, bcl_end, rcl, rcl_end;
    u32  binpool, binpool_bytes;
    u32 *unif;
    u32  unif_words;          /* room for the stream (V3D_GL_UNIF_WORDS) */
} cz_v3d_replay_t;
int cz_v3d_replay_info(cz_v3d_replay_t *r);
/* Lend the V3D to a DMA chain: cz_v3d_submit_frame() and
 * cz_v3d_set_packed() return -CZ_EBUSY until it is given back. */
int cz_v3d_lend(bool on);
int cz_v3d_reset(void);     /* V3D off and on through the firmware, registers set up again */
u32 cz_v3d_gl_build_uniforms(const cz_v3d_gl_draw_t *d, u32 *u);   /* words */
const u8 *cz_v3d_tile_memory(u32 *len_out, u32 *alloc_off_out);
const u8 *cz_v3d_shader_record(u32 *len_out);
const u8 *cz_v3d_bcl_bytes(u32 *len_out);
const u8 *cz_v3d_rcl_bytes(u32 *len_out);
const u64 *cz_v3d_fs_code_ptr(u32 *words_out);
/* A fragment program for CZ_V3D_FS_USER frames, copied; it stays until the
 * next one.  It reads two varyings, then up to `uniforms` words, and may use
 * registers, the SFU, branches and the tile buffer, but nothing that reaches
 * memory: -CZ_EINVAL otherwise (drivers/vc/v3d_user_shader.h). */
int  cz_v3d_user_shader(const u64 *code, u32 words, u32 uniforms);
/* The same for a program that also reads textures: lookup i is a write to
 * TMU0_T, then one to TMU0_S, and a load of the result; it reads the texture
 * that cz_v3d_user_pass() has at unit units[i].  Where a texture is in memory
 * is added to the uniforms by the driver: the program never sees it.  Lookups
 * may not be in a loop or be jumped over. */
#define CZ_V3D_USER_UNITS       4u
#define CZ_V3D_USER_MAX_LOOKUPS 64u
int  cz_v3d_user_shader_tex(const u64 *code, u32 words, u32 uniforms, const u8 *units, u32 lookups);
/* The driver keeps the last 4 programs: one of them is not checked and copied
 * again, so taking turns with a few costs little.  How many were, since boot. */
u32  cz_v3d_user_loads(void);
u64  cz_v3d_busy_us(void);  /* total time of all passes: the CPU governor counts it as load */

/* One rectangle drawn with that program, into a target or as RGB565.  The
 * varyings are the pixel's place: x from the left; y from row 0 of a target
 * up, from the bottom of a picture.  So what is in row y of a target is at
 * the texture coordinate (y + 0.5) / height in every later pass, and only
 * the picture for the screen has its rows turned round.
 * It returns when the V3D is done.  -CZ_EINVAL: not a target, a unit without
 * a texture, or a texture that is the target itself. */
typedef struct {
    int  target;                /* cz_v3d_target_create(), or 0: the next three  */
    u16 *out_rgb565;            /* w * h pixels, cz_dma_alloc()                  */
    int  w, h;                  /* at most 320 x 170                             */
    const u32 *uniforms;
    u32  num_uniforms;
    int  tex[CZ_V3D_USER_UNITS];        /* 0: none.  Always clamped at the edge  */
    bool linear[CZ_V3D_USER_UNITS];     /* or the nearest pixel                  */
} cz_v3d_pass_t;
int  cz_v3d_user_pass(const cz_v3d_pass_t *p, cz_v3d_stats_t *stats_out);
/* One picture of a built-in raytracer (CZ_V3D_FS_RAYTRACE, _HEAVY) on a
 * rectangle that the driver makes; edge: the two varyings at the left, top,
 * right and bottom. */
int  cz_v3d_rt_pass(u32 fs_id, u16 *out_rgb565, int w, int h, u16 clear, const float edge[4],
                    const u32 *uniforms, u32 num_uniforms, cz_v3d_stats_t *stats_out);
#define CZ_V3D_USER_MAX_WORDS 4096u
/* Pack a program of n words two operations to an instruction, in place: the
 * new length.  Works without a V3D. */
u32  cz_v3d_pack(u64 *code, u32 n);
const u64 *cz_v3d_fs_code_for(u32 fs_id, u32 *words_out);
const u32 *cz_v3d_uniforms_ptr(u32 *count_out);

/* A colour (0 to 1) as RGB565 the way the tile store rounds it without dither
 * (measured with `v3d storetest`): a clear colour made with this is the shade
 * a face of the same colour gets. */
static inline u16 cz_v3d_565_of8(u32 r, u32 g, u32 b)
{
    return (u16)((r - r / 32 + 4) >> 3 << 11 | (g - g / 64 + 2) >> 2 << 5 | (b - b / 32 + 4) >> 3);
}
static inline u16 cz_v3d_565(float r, float g, float b)
{
    const float in[3] = { r, g, b };
    u32 c[3];
    for (int i = 0; i < 3; i++) c[i] = in[i] > 0 ? in[i] < 1 ? (u32)(in[i] * 255.f + .5f) : 255u : 0u;
    return cz_v3d_565_of8(c[0], c[1], c[2]);
}

/* Number of pixels in `fb` (w*h RGB565) that differ from bg.  This is how the
 * shell commands prove the GPU really wrote something; no CPU rasterisation. */
u32  cz_v3d_count_pixels(const u16 *fb, int w, int h, u16 bg);
