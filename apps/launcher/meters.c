/* Split home: four CPU readings over a 24-step heap gauge. */
#ifdef CZ_ZCLAW
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/pool.h>
#include <cz/services.h>
#include <string.h>
#include "meters.h"

enum { INTERVAL_MS = 1000, SEGMENTS = 24 };
static struct {
    u64 sampled_us, next_ms, idle_us, busy_us[CZ_POOL_CORES];
    int percent[CZ_POOL_CORES], segments;
} meter;

/* Core 0 runs the scheduler. For the other cores the pool tracks work
 * units and running residents, excluding parked time. */
static void sample(bool first)
{
    cz_pool_stats_t pool;
    cz_pool_stats(&pool);
    u64 now = cz_time_us(), idle = cz_idle_time_us();
    u64 span = now - meter.sampled_us;
    for (int i = 0; i < CZ_POOL_CORES; i++) {
        u64 busy = i ? pool.busy_us[i] - meter.busy_us[i]
                     : span - CZ_MIN(span, idle - meter.idle_us);
        meter.percent[i] = first || !span ? -1 :
            (int)((CZ_MIN(span, busy) * 100 + span/2) / span);
    }
    memcpy(meter.busy_us, pool.busy_us, sizeof meter.busy_us);
    meter.idle_us = idle;
    meter.sampled_us = now;
    meter.next_ms = now/1000 + INTERVAL_MS;
    cz_heap_stats_t heap;
    cz_heap_stats(&heap);
    meter.segments = heap.total ? (int)((heap.used * SEGMENTS + heap.total - 1) / heap.total) : 0;
}

void meters_init(void)
{
    sample(true);
}

int meters_timeout(u64 now, int limit)
{
    if (!meter.next_ms) return limit;
    return now >= meter.next_ms ? 0 : CZ_MIN(limit, (int)(meter.next_ms - now));
}

/* Center up to three 3x5 digits in an 11-pixel field. */
static void draw_percent(int x, int y, int value, u16 color)
{
    static const u8 glyphs[10][5] = {
        {7,5,5,5,7}, {2,6,2,2,7}, {7,1,7,4,7}, {7,1,7,1,7}, {5,5,7,1,1},
        {7,4,7,1,7}, {7,4,7,5,7}, {7,1,1,1,1}, {7,5,7,5,7}, {7,5,7,1,7}
    };
    if (value < 0) {
        cz_gfx_fill_rect(x+4,y+2,3,1,color);
        return;
    }
    x += value<10 ? 6 : value<100 ? 8 : 10;
    do {
        const u8 *glyph = glyphs[value%10];
        for (int row=0; row<5; row++)
            for (int bit=0; bit<3; bit++)
                if (glyph[row] & (1<<bit)) cz_gfx_pixel(x-bit,y+row,color);
        x -= 4;
        value /= 10;
    } while (value);
}

bool meters_update(bool redraw)
{
    static const u16 colors[] = {
        CZ_RGB(105,221,255), CZ_RGB(255,151,174), CZ_RGB(255,219,121), CZ_RGB(180,154,255)
    };
    if (cz_pm_state() != CZ_PM_ACTIVE) {
        meter.next_ms = 0;
    } else if (!meter.next_ms || cz_time_ms() >= meter.next_ms) {
        int previous[CZ_POOL_CORES], segments = meter.segments;
        memcpy(previous, meter.percent, sizeof previous);
        sample(!meter.next_ms);
        if (segments != meter.segments || memcmp(previous, meter.percent, sizeof previous))
            redraw = true;
    }
    if (!redraw) return false;
    /* Keep the tick marks outside the glyphs. Each core spans six steps. */
    enum { X = 234, Y = 32, STEP = 3, WIDTH = SEGMENTS * STEP };
    cz_gfx_fill_rect(X,Y,WIDTH,11,CZ_RGB(34,56,91));
    if (meter.segments)
        cz_gfx_fill_rect(X,Y,meter.segments*STEP,11,CZ_RGB(16,78,65));
    for (int i=0; i<SEGMENTS; i++) {
        u16 tick = i<meter.segments ? CZ_RGB(59,178,140) : CZ_RGB(66,89,120);
        cz_gfx_fill_rect(X+i*STEP,Y,STEP-1,1,tick);
        cz_gfx_fill_rect(X+i*STEP,Y+10,STEP-1,1,tick);
    }
    for (int i=0; i<CZ_POOL_CORES; i++)
        draw_percent(X+4+i*(WIDTH/CZ_POOL_CORES),Y+3,meter.percent[i],colors[i]);
    return true;
}
#endif
