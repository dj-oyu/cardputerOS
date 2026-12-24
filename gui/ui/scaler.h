/* Shrinking the HDMI desktop for fractional scales (gui/ui/scaler.c):
 * portable, host-tested. */
#ifndef CZ_UI_SCALER_H
#define CZ_UI_SCALER_H
#include <cz/types.h>

/* the source pixels one output pixel averages along an axis */
typedef struct {
    u16 s0, n;                   /* first source pixel, how many (1..3) */
    u16 w[3];                    /* their weights, summing to 256 */
} ui_taps_t;

/* t[out_n] for shrinking in_n pixels to out_n (out_n <= in_n < 2 out_n): each
 * output pixel takes the source pixels its area covers, weighted by how much.
 * 0, or -1 for a ratio outside that range. */
int  ui_scaler_taps(ui_taps_t *t, int out_n, int in_n);

/* The output pixels [*o0, *o1) that read source pixels in [s0, s1). */
void ui_scaler_span(int in_n, int out_n, int s0, int s1, int *o0, int *o1);

/* Output rectangle [x0, x1) x [y0, y1) of dst from src (RGB565, strides in
 * pixels), dithered (interleaved gradient noise) back to 5/6/5 bits: a flat
 * colour stays exactly that colour.  A 4:3 shrink (1.5 on 1080p) takes a
 * faster path with the same result; it uses slot 0. */
void ui_scaler_rect(const u16 *src, int sstride, u16 *dst, int dstride, const ui_taps_t *tx,
                    const ui_taps_t *ty, int x0, int y0, int x1, int y1);
/* The same, for parts of a picture shrunk on several cores at once: calls that
 * overlap in time need different slots (their scratch memory). */
#define UI_SCALER_SLOTS 4
void ui_scaler_rect_slot(int slot, const u16 *src, int sstride, u16 *dst, int dstride, const ui_taps_t *tx,
                         const ui_taps_t *ty, int x0, int y0, int x1, int y1);
/* The same, always by the generic loop (the tests compare the two). */
void ui_scaler_rect_ref(const u16 *src, int sstride, u16 *dst, int dstride, const ui_taps_t *tx,
                        const ui_taps_t *ty, int x0, int y0, int x1, int y1);
#endif
