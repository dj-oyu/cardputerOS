/* CBMC bounded model checking harness for Cardputer Zero 320x170 RGB565
 * video output geometry (aspect-ratio letterbox and fill-crop calculations).
 *
 * Verifies that for ANY valid input resolution (16x16 .. 1920x1080):
 *   1. Letterbox output rectangle stays strictly inside 320x170 with no overflow.
 *   2. Fill-crop source rectangle stays strictly inside src_w x src_h.
 *   3. Destination RGB565 buffer write offset never exceeds 320 * 170 * 2 bytes.
 */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CZ_LCD_W       320u
#define CZ_LCD_H       170u
#define CZ_FB_BYTES    (CZ_LCD_W * CZ_LCD_H * 2u)

typedef struct {
    uint32_t x, y, w, h;
} rect_t;

static inline bool src_dims_valid(uint32_t w, uint32_t h)
{
    return w >= 16u && w <= 1920u && h >= 16u && h <= 1080u;
}

/* Compute destination rectangle on 320x170 LCD preserving aspect ratio (letterbox) */
static inline rect_t calc_letterbox(uint32_t src_w, uint32_t src_h)
{
    rect_t r = {0, 0, CZ_LCD_W, CZ_LCD_H};
    /* Compare src_w/src_h vs 320/170 using 64-bit cross multiplication */
    uint64_t lhs = (uint64_t)src_w * (uint64_t)CZ_LCD_H;
    uint64_t rhs = (uint64_t)CZ_LCD_W * (uint64_t)src_h;
    if (lhs >= rhs) {
        /* Wider than 320:170 -> fit width = 320, pad top/bottom */
        r.w = CZ_LCD_W;
        r.h = (uint32_t)((uint64_t)CZ_LCD_W * (uint64_t)src_h / (uint64_t)src_w);
        if (r.h == 0u) r.h = 1u;
        if (r.h > CZ_LCD_H) r.h = CZ_LCD_H;
        r.x = 0u;
        r.y = (CZ_LCD_H - r.h) / 2u;
    } else {
        /* Taller than 320:170 -> fit height = 170, pad left/right */
        r.h = CZ_LCD_H;
        r.w = (uint32_t)((uint64_t)CZ_LCD_H * (uint64_t)src_w / (uint64_t)src_h);
        if (r.w == 0u) r.w = 1u;
        if (r.w > CZ_LCD_W) r.w = CZ_LCD_W;
        r.y = 0u;
        r.x = (CZ_LCD_W - r.w) / 2u;
    }
    return r;
}

/* Compute source crop rectangle for vc.ril.isp fill-crop into 320x170 */
static inline rect_t calc_fill_crop(uint32_t src_w, uint32_t src_h)
{
    rect_t c = {0, 0, src_w, src_h};
    uint64_t lhs = (uint64_t)src_w * (uint64_t)CZ_LCD_H;
    uint64_t rhs = (uint64_t)CZ_LCD_W * (uint64_t)src_h;
    if (lhs > rhs) {
        /* Source is wider -> crop left/right */
        c.h = src_h;
        c.w = (uint32_t)((uint64_t)src_h * (uint64_t)CZ_LCD_W / (uint64_t)CZ_LCD_H);
        if (c.w == 0u) c.w = 1u;
        if (c.w > src_w) c.w = src_w;
        c.y = 0u;
        c.x = (src_w - c.w) / 2u;
    } else if (lhs < rhs) {
        /* Source is taller -> crop top/bottom */
        c.w = src_w;
        c.h = (uint32_t)((uint64_t)src_w * (uint64_t)CZ_LCD_H / (uint64_t)CZ_LCD_W);
        if (c.h == 0u) c.h = 1u;
        if (c.h > src_h) c.h = src_h;
        c.x = 0u;
        c.y = (src_h - c.h) / 2u;
    }
    return c;
}

#ifdef __CPROVER__
uint32_t nondet_u32(void);
#else
static uint32_t nondet_u32(void) { return 1280u; }
#endif

int main(void)
{
    uint32_t src_w = nondet_u32();
    uint32_t src_h = nondet_u32();
    if (!src_dims_valid(src_w, src_h))
        return 0;

    rect_t lb = calc_letterbox(src_w, src_h);
    assert(lb.w >= 1u && lb.w <= CZ_LCD_W);
    assert(lb.h >= 1u && lb.h <= CZ_LCD_H);
    assert(lb.x + lb.w <= CZ_LCD_W);
    assert(lb.y + lb.h <= CZ_LCD_H);
    uint32_t last_byte = ((lb.y + lb.h - 1u) * CZ_LCD_W + (lb.x + lb.w - 1u)) * 2u + 2u;
    assert(last_byte <= CZ_FB_BYTES);

    rect_t cr = calc_fill_crop(src_w, src_h);
    assert(cr.w >= 1u && cr.w <= src_w);
    assert(cr.h >= 1u && cr.h <= src_h);
    assert(cr.x + cr.w <= src_w);
    assert(cr.y + cr.h <= src_h);

    return 0;
}
