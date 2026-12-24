/* cz/v3d_chain.h — frames drawn by the V3D and sent to the LCD by DMA alone.
 *
 * A ring of DMA control blocks starts the V3D's two passes, waits for them,
 * and sends the picture (already in the panel's byte order) through SPI.
 * What changes from frame to frame is one row of a table: the uniforms of the
 * frame's draws, that is matrices, light and viewport.  The rest of the frame is
 * fixed when the chain is opened: vertices, number and kind of draws, depth
 * test and culling, clear colour.  Two ways to use it:
 *
 *   loop    every row is written first (cz_v3d_chain_set), then the chain
 *           shows them round and round and the CPU does nothing at all;
 *   stream  the CPU writes rows while the chain runs (cz_v3d_chain_push), up
 *           to `rows` frames ahead; at an empty table the chain waits.
 *
 * While a chain is open it owns the V3D (cz_v3d_submit_frame() returns
 * -CZ_EBUSY), the whole panel, SPI0, two DMA channels and the PWM block, and
 * the vertex buffer must not be written.  The owner stops it when the
 * display goes off: turning the panel off waits for the chain.  Thread context, one owner.  Real
 * hardware only.  docs/modules/v3d-tinygl.md, "Frames with no CPU". */
#pragma once
#include <cz/types.h>
#include <cz/v3d.h>

typedef struct cz_v3d_chain cz_v3d_chain_t;

typedef struct {
    const cz_v3d_gl_draw_t *draws;  /* vertices are in cz_v3d_gl_vertex_buffer() */
    u32  num_draws;                 /* fixed; drawn once by open(), in full   */
    u16  clear_rgb565;
    u32  rows;                      /* loop: 1..256, stream: 2..; see _max_rows() */
    bool stream;
} cz_v3d_chain_cfg_t;

typedef struct {
    u32  frames;                    /* sent to the panel (loop) or taken from the
                                     * table (stream) since start             */
    u32  blocks, side_blocks, branches;     /* size of the ring               */
    int  dma, dma_rx;               /* channels                               */
    bool running;
    bool clean;                     /* the last stop ended at a frame's end   */
} cz_v3d_chain_info_t;

/* Rows that fit for a number of draws: the table is 64 KiB. */
u32  cz_v3d_chain_max_rows(u32 num_draws);
/* Draws the first frame the ordinary way, then takes panel, bus and channels.
 * -CZ_ENODEV without the hardware, -CZ_EBUSY when a chain is open, -CZ_EAGAIN
 * when the panel is off, -CZ_EINVAL, -CZ_ENOMEM, or the V3D's error. */
int  cz_v3d_chain_open(const cz_v3d_chain_cfg_t *cfg, cz_v3d_chain_t **out);
/* Loop: write row `row` (stopped or running; a running one may show half). */
int  cz_v3d_chain_set(cz_v3d_chain_t *c, u32 row, const cz_v3d_gl_draw_t *draws);
int  cz_v3d_chain_start(cz_v3d_chain_t *c);
/* Stream: queue a frame; sleeps while the table is full.  -CZ_ETIMEDOUT when
 * no row came free in time: the V3D or the bus hangs, close the chain. */
int  cz_v3d_chain_push(cz_v3d_chain_t *c, const cz_v3d_gl_draw_t *draws, int timeout_ms);
/* Loop: call at least once a second.  0, or -CZ_EIO when no frame has gone
 * out since the last call although 250 ms have passed. */
int  cz_v3d_chain_check(cz_v3d_chain_t *c);
/* Ends after the current frame; frames still queued are dropped.  A chain
 * that does not end is cut off and the V3D reset (-CZ_ETIMEDOUT).  It can be
 * started again. */
int  cz_v3d_chain_stop(cz_v3d_chain_t *c);
/* Stops, gives everything back and redraws the panel.  NULL is fine. */
void cz_v3d_chain_close(cz_v3d_chain_t *c);
void cz_v3d_chain_info(cz_v3d_chain_t *c, cz_v3d_chain_info_t *out);
/* The frame buffer the V3D draws into: 320x170, RGB565 with swapped bytes. */
const u16 *cz_v3d_chain_output(cz_v3d_chain_t *c);
