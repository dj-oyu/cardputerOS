/* v3d_chain.c for `v3d dmaloop`: test modes and where a chain stands. */
#pragma once
#include <cz/v3d_chain.h>

typedef struct {
    bool swap;                  /* plain RGB565, bytes swapped by a DMA channel */
    bool single;                /* swap on one channel even if two are free    */
    const u16 *swap_src;        /* send this picture (DMA memory), not the V3D's */
    bool time;                  /* loop: the ring writes down the system timer */
    bool overlap;               /* loop: SPI sends the first picture while the
                                 * V3D draws: the pace of double buffering   */
} v3d_chain_test_t;

/* What `time` logs for a frame, in us (the low word of the system timer). */
enum {
    V3D_T_START, V3D_T_BIN, V3D_T_BINNED, V3D_T_RENDER, V3D_T_RENDERED,     /* started, seen done */
    V3D_T_SEND, V3D_T_PIXELS, V3D_T_SENT, V3D_T_END, V3D_T_COUNT,
};
/* The last (up to 256) frames, oldest first; after a stop.  Returns how many. */
u32 v3d_chain_times(cz_v3d_chain_t *c, u32 out[][V3D_T_COUNT], u32 max);

int v3d_chain_open(const cz_v3d_chain_cfg_t *cfg, const v3d_chain_test_t *test, cz_v3d_chain_t **out);
const char *v3d_chain_where(cz_v3d_chain_t *c, int *block);
const u8 *v3d_chain_swapped(cz_v3d_chain_t *c);     /* what SPI got in swap mode */
