/* Image files (lib/image): JPEG (baseline and progressive), PNG, BMP and GIF
 * (first frame) decoded to RGB565, scaled down to fit a box.
 *
 * The decoder (stb_image) gives up the CPU every few milliseconds, so a big
 * picture can be decoded while music plays.  Pictures larger than
 * CZ_IMAGE_MAX_PIXELS are refused.  Transparent pixels are blended over bg. */
#pragma once
#include <cz/types.h>

#define CZ_IMAGE_MAX_PIXELS (24u * 1000 * 1000)

typedef struct {
    u16 *px;                 /* w * h RGB565 pixels, row major (free with cz_image_free) */
    int  w, h;
    int  src_w, src_h;       /* size of the picture in the file */
} cz_image_t;

/* Size of a picture without decoding it: 0 or -CZ_E* (not an image we read). */
int  cz_image_info(const void *data, size_t len, int *w, int *h);
/* Decode and scale down (area average, aspect kept) so that it fits in
 * max_w x max_h; smaller pictures keep their size unless upscale is set
 * (then they are scaled up to fit, nearest neighbour). */
int  cz_image_decode_fit(const void *data, size_t len, int max_w, int max_h, bool upscale, u16 bg,
                         cz_image_t *out);
int  cz_image_load_fit(const char *path, int max_w, int max_h, bool upscale, u16 bg, cz_image_t *out);
void cz_image_free(cz_image_t *img);
/* The reason of the last failure ("unknown image type", "too large", ...). */
const char *cz_image_error(void);
