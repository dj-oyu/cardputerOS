/* services/video private header: the row that turns I420 into RGB565.
 *
 * csc.c provides the portable scalar row unconditionally and looks for an
 * optional fast row through a WEAK symbol, so an AArch64 build can install the
 * NEON version from csc_neon.c without touching the generic scaler or the
 * geometry.  tests/host/video compiles csc.c alone (no NEON file), which is why
 * this must stay portable C11; test_video.c compares the two rows pixel for
 * pixel on aarch64 hosts when both are compiled in.                      */
#pragma once
#include <cz/types.h>

/* Convert `count` destination pixels of one row.
 *   y / u / v : source rows; chroma is already at half the luma rate
 *   step      : source bytes per destination pixel in the luma plane (1 = 1:1),
 *             so a pixel's chroma sample lives at offset (i * step) >> 1
 *   dst       : destination RGB565 row
 * Reads never leave the caller's bounds: csc.c computes the rectangles with the
 * arithmetic formal/cbmc_video_frame.c proves.                            */
void cz_csc_row_scalar(const u8 *y, const u8 *u, const u8 *v, int step,
                       u16 *dst, int count);

/* Optional vector row with identical results; installed only when present. */
void cz_csc_row_fast(const u8 *y, const u8 *u, const u8 *v, int step,
                     u16 *dst, int count);
