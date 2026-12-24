/* Sketch frames through the DMA chain (cz/v3d_chain.h).  Most sketches send
 * the same vertices every frame and move them with matrices.  Then only the
 * uniforms change, and the CPU's part of a frame ends when draw() returns. */
#include "run_priv.h"
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/v3d_chain.h>
#include <string.h>

#define AHEAD 2                         /* frames in the table: a key press is seen
                                         * at most this many frames (and the one
                                         * being drawn) later                 */
#define HANG_MS 500

typedef struct tgl_direct {
    cz_v3d_chain_t *chain;
    bool failed;                        /* never again in this run            */
    u32  same, need;                    /* equal frames in a row, and to start */
    /* what the chain cannot change */
    cz_v3d_gl_vertex_t *verts;
    cz_v3d_gl_draw_t *draws;
    u32  nverts, ndraws, vcap;
    u16  clear;
} direct_t;

static bool same_shape(const direct_t *d, const cz_gl_frame_info_t *f, u16 clear)
{
    if (f->num_verts != d->nverts || f->num_draws != d->ndraws || clear != d->clear) return false;
    for (u32 i = 0; i < d->ndraws; i++) {
        const cz_v3d_gl_draw_t *a = &d->draws[i], *b = &f->draws[i];
        if (a->first != b->first || a->count != b->count || a->mode != b->mode || a->lit != b->lit ||
            a->depth_test != b->depth_test || a->cull_back != b->cull_back || a->how != b->how || (b->how & CZ_V3D_HOW_FX) ||
            memcmp(a->vp, b->vp, sizeof(a->vp))) return false;
    }
    return !memcmp(d->verts, f->verts, d->nverts * sizeof(*d->verts));
}

static void keep_shape(direct_t *d, const cz_gl_frame_info_t *f, u16 clear)
{
    d->nverts = d->ndraws = 0;          /* until the copy is whole            */
    if (f->num_verts > d->vcap) {
        cz_free(d->verts);
        d->verts = cz_malloc(f->num_verts * sizeof(*d->verts));
        d->vcap = d->verts ? f->num_verts : 0;
        if (!d->verts) { d->failed = true; return; }
    }
    memcpy(d->verts, f->verts, f->num_verts * sizeof(*d->verts));
    memcpy(d->draws, f->draws, f->num_draws * sizeof(*d->draws));
    d->nverts = f->num_verts;
    d->ndraws = f->num_draws;
    d->clear = clear;
}

/* The last picture stays available for painting. */
static void end_chain(tgl_run_t *r)
{
    direct_t *d = r->direct;
    if (!d->chain) return;
    cz_v3d_chain_stop(d->chain);
    const u16 *px = cz_v3d_chain_output(d->chain);
    for (int i = 0; i < r->w * r->h; i++) r->pixels[i] = (u16)(px[i] << 8 | px[i] >> 8);
    r->shown = r->pixels;
    cz_v3d_chain_close(d->chain);
    d->chain = NULL;
}

/* The vertices are in the V3D's buffer.  open() draws this very frame. */
static bool begin_chain(direct_t *d, const cz_gl_frame_info_t *f, u16 clear)
{
    const cz_v3d_chain_cfg_t cfg = {
        .draws = f->draws, .num_draws = f->num_draws, .clear_rgb565 = clear, .rows = AHEAD, .stream = true,
    };
    if (cz_v3d_chain_max_rows(f->num_draws) < AHEAD) { d->failed = true; return false; }
    int rc = cz_v3d_chain_open(&cfg, &d->chain);
    if (!rc && !(rc = cz_v3d_chain_start(d->chain)) && !(rc = cz_v3d_chain_push(d->chain, f->draws, HANG_MS))) return true;
    cz_v3d_chain_close(d->chain);
    d->chain = NULL;
    if (rc != -CZ_EAGAIN) {             /* EAGAIN: the display goes off       */
        CZ_LOGW("tgl", "no DMA chain (%d), frames go the ordinary way", rc);
        d->failed = true;
    }
    d->same = 0;
    return false;
}

static bool to_v3d(const cz_gl_frame_info_t *f)
{
    cz_v3d_gl_vertex_t *vb = cz_v3d_gl_vertex_buffer(NULL);
    if (vb) memcpy(vb, f->verts, f->num_verts * sizeof(*vb));
    return vb != NULL;
}
static int submit(tgl_run_t *r, const cz_gl_frame_info_t *f, u16 clear, int tris)
{
    cz_v3d_frame_t fr = {
        .w = r->w, .h = r->h, .out_rgb565 = (u16 *)(uintptr_t)cz_gl_output(r->gl), .clear_rgb565 = clear,
        .store_ms = true, .draws = f->draws, .num_draws = f->num_draws,
    };
    const int rc = cz_v3d_submit_frame(&fr, NULL);
    return rc < 0 ? rc : tris;
}

int tgl_direct_frame(tgl_run_t *r, int tris)
{
    direct_t *d = r->direct;
    const u16 clear = tgl_clear565(r);
    cz_gl_frame_info_t f;
    cz_gl_frame_info(r->gl, &f);
    const bool same = !d->failed && same_shape(d, &f, clear);
    if (d->chain && same) {
        const int rc = cz_v3d_chain_push(d->chain, f.draws, HANG_MS);
        if (!rc) return tris;
        CZ_LOGW("tgl", "the DMA chain hangs (%d), frames go the ordinary way", rc);
        d->failed = true;
    } else if (d->chain) d->need = CZ_MIN(d->need * 4, 256u);   /* it did not last */
    end_chain(r);
    if (same) d->same++;
    else { d->same = 0; if (!d->failed) keep_shape(d, &f, clear); }

    if (!to_v3d(&f)) return -CZ_ENOMEM;
    if (!d->failed && d->same >= d->need && begin_chain(d, &f, clear)) return tris;
    return submit(r, &f, clear, tris);
}

int tgl_direct_plain(tgl_run_t *r, int tris)
{
    cz_gl_frame_info_t f;
    cz_gl_frame_info(r->gl, &f);
    tgl_direct_pause(r);
    return to_v3d(&f) ? submit(r, &f, tgl_clear565(r), tris) : -CZ_ENOMEM;
}

void tgl_direct_pause(tgl_run_t *r)
{
    end_chain(r);
    r->direct->same = 0;
}

bool tgl_run_direct_active(const tgl_run_t *r) { return r->direct && r->direct->chain; }

void tgl_run_direct(tgl_run_t *r, bool on)
{
    direct_t *d = r->direct;
    if (on == (d != NULL)) return;
    if (!on) {
        end_chain(r);
        cz_gl_set_recording(r->gl, false);
        cz_free(d->verts);
        cz_free(d->draws);
        cz_free(d);
        r->direct = NULL;
        return;
    }
    if (!r->gpu || r->w != CZ_LCD_WIDTH || r->h != CZ_LCD_HEIGHT) return;
    d = cz_calloc(1, sizeof(*d));
    if (!d) return;
    d->need = 4;
    d->draws = cz_malloc(CZ_V3D_GL_MAX_DRAWS * sizeof(*d->draws));
    if (!d->draws || cz_gl_set_recording(r->gl, true)) { cz_free(d->draws); cz_free(d); return; }
    r->direct = d;
}
