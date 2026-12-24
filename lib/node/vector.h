/* Shared SVG and Canvas display list. Each command is nine int32s:
 * width (0 = even-odd fill, -1 = text), point count, two RGB stops,
 * alpha, clip x0/y0/x1/y1, then local xy pairs or xy and UTF-8 bytes.
 * The UI thread consumes only the copied, bounded list, never VM objects. */
#pragma once
#include <cz/gfx.h>
#include <string.h>

#define VECTOR_WORDS 4096
#define VECTOR_POINTS 128

static u16 vector_color(u32 c)
{
    return CZ_RGB(c >> 16, c >> 8, c & 255);
}

static bool vector_valid(const int *p, int n)
{
    while (n) {
        if (n < 9 || p[0] < -1 || p[0] > 12 || p[1] < 1 || p[1] > VECTOR_POINTS ||
            p[4] < 0 || p[4] > 255) return false;
        int words = 9 + (p[0] < 0 ? 2+p[1] : 2*p[1]);
        if (words > n) return false;
        for (int j = 5; j < words; j++)
            if (p[j] < -2048 || p[j] > 2048) return false;
        n -= words;
        p += words;
    }
    return true;
}

/* Pixel-centre intersections. Half-open y intervals count shared vertices once. */
static void vector_fill(const int *p, int n, int x, int y, cz_rect_t clip,
                        u16 first, u16 last, u8 alpha)
{
    int cuts[VECTOR_POINTS], lo = p[1], hi = lo;
    for (int i = 1; i < n; i++) {
        lo = CZ_MIN(lo,p[2*i+1]);
        hi = CZ_MAX(hi,p[2*i+1]);
    }
    for (int row = CZ_MAX(lo,clip.y0-y); row < CZ_MIN(hi,clip.y1-y); row++) {
        int used = 0;
        for (int a = n-1, b = 0; b < n; a = b++) {
            int ay = p[2*a+1], by = p[2*b+1];
            if ((ay > row) == (by > row)) continue;
            int ax = p[2*a], bx = p[2*b];
            // Round the absolute intersection, independent of edge direction.
            int den = 2*(by-ay);
            int num = den*ax + (2*(row-ay)+1)*(bx-ax);
            if (den < 0) { den = -den; num = -num; }
            int u = (num + (num >= 0 ? den/2 : -den/2))/den;
            int k = used++;
            while (k && cuts[k-1] > u) { cuts[k] = cuts[k-1]; k--; }
            cuts[k] = u;
        }
        u16 c = first == last ? first : cz_color_blend(last,first,255*(row-lo)/CZ_MAX(1,hi-lo-1));
        for (int k = 1; k < used; k += 2)
            cz_gfx_fill_rect_alpha(x+cuts[k-1],y+row,cuts[k]-cuts[k-1],1,c,alpha);
    }
}

/* Accumulate coverage before blending so translucent joins paint only once. */
static void vector_stroke(const int *p, int n, int x, int y, cz_rect_t clip,
                          int width, u16 color, u8 alpha)
{
    u8 mask[CZ_LCD_WIDTH];
    int lo = p[1], hi = lo;
    for (int i = 1; i < n; i++) {
        lo = CZ_MIN(lo,p[2*i+1]);
        hi = CZ_MAX(hi,p[2*i+1]);
    }
    for (int row = CZ_MAX(clip.y0,y+lo-width); row < CZ_MIN(clip.y1,y+hi+width+1); row++) {
        memset(mask,0,sizeof(mask));
        for (int i = 1; i < n; i++) {
            int ax = x+p[2*i-2], ay = y+p[2*i-1], bx = x+p[2*i], by = y+p[2*i+1];
            if (row < CZ_MIN(ay,by)-width || row > CZ_MAX(ay,by)+width) continue;
            float dx = bx-ax, dy = by-ay, d = dx*dx+dy*dy;
            float inv = d ? 1.0f/d : 0;
            int end = CZ_MIN(clip.x1,CZ_MAX(ax,bx)+width+1);
            for (int col = CZ_MAX(clip.x0,CZ_MIN(ax,bx)-width); col < end; col++) {
                float u = col-ax, v = row-ay;
                float t = (u*dx+v*dy)*inv;
                t = CZ_CLAMP(t,0.0f,1.0f);
                u -= t*dx;
                v -= t*dy;
                float a = (width+1)*(width+1)*0.25f - (u*u+v*v);
                if (a > 0) mask[col] = CZ_MAX(mask[col],(u8)(alpha*CZ_MIN(1.0f,a/width)));
            }
        }
        cz_gfx_alpha_mask(clip.x0,row,clip.x1-clip.x0,1,mask+clip.x0,color);
    }
}

static void vector_draw(const int *p, int n, int x, int y, int width, int height)
{
    cz_rect_t old;
    cz_gfx_get_clip(&old);
    while (n) {
        int line = p[0], count = p[1], words = 9 + (line < 0 ? count+2 : count*2);
        cz_rect_t clip = {CZ_MAX(old.x0,x+CZ_MAX(0,p[5])), CZ_MAX(old.y0,y+CZ_MAX(0,p[6])),
                          CZ_MIN(old.x1,x+CZ_MIN(width,p[7])), CZ_MIN(old.y1,y+CZ_MIN(height,p[8]))};
        if (!cz_rect_empty(&clip) && p[4]) {
            cz_gfx_set_clip(&clip);
            u16 c = vector_color(p[2]);
            if (line < 0) {
                char text[VECTOR_POINTS+1];
                for (int i = 0; i < count; i++) text[i] = (char)p[11+i];
                text[count] = 0;
                cz_gfx_text(x+p[9],y+p[10],text,p[3] <= 10 ? &cz_font_6x8 : &cz_font_8x16,c,c);
            } else if (line) vector_stroke(p+9,count,x,y,clip,line,c,p[4]);
            else vector_fill(p+9,count,x,y,clip,c,vector_color(p[3]),p[4]);
        }
        n -= words;
        p += words;
    }
    cz_gfx_set_clip(&old);
}
