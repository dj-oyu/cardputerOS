#pragma once
#include <cz/gfx.h>

/* 11 x 11 pixels. The caller owns the backdrop and invalidation. */
enum cz_lamp { CZ_LAMP_OFF, CZ_LAMP_GREEN, CZ_LAMP_RED, CZ_LAMP_PULSE, CZ_LAMP_DIM };

static inline enum cz_lamp cz_lamp_frame(enum cz_lamp state, u64 ms)
{
    if (state != CZ_LAMP_PULSE) return state;
    return ms / 320 % 2 ? CZ_LAMP_GREEN : CZ_LAMP_DIM;
}

static inline void cz_lamp_draw(int x, int y, enum cz_lamp state, u64 ms)
{
    if (!state) return;
    /* Four nested facets. No backing plate, even during a pulse. */
    static const u16 mint[]={CZ_RGB(0,106,87),CZ_RGB(0,208,128),CZ_RGB(40,255,158),CZ_RGB(187,255,218)};
    static const u16 red[]={CZ_RGB(151,8,54),CZ_RGB(244,18,64),CZ_RGB(255,69,72),CZ_RGB(255,201,151)};
    static const u16 low[]={CZ_RGB(0,82,68),CZ_RGB(0,120,86),CZ_RGB(0,151,96),CZ_RGB(28,182,120)};
    const u16 *c=state==CZ_LAMP_RED?red:cz_lamp_frame(state,ms)==CZ_LAMP_GREEN?mint:low;
    for (int row=0;row<11;row++) {
        int inset=row<5?5-row:row-5;
        if (state==CZ_LAMP_DIM) {
            /* An open diamond means the run yielded no pass/fail result. */
            cz_gfx_fill_rect(x+inset,y+row,1,1,CZ_WHITE);
            if (inset!=5) cz_gfx_fill_rect(x+10-inset,y+row,1,1,CZ_WHITE);
            continue;
        }
        cz_gfx_fill_rect(x+inset,y+row,11-2*inset,1,c[0]);
        if (inset<5) cz_gfx_fill_rect(x+inset+1,y+row,9-2*inset,1,c[row<6?2:1]);
        if (inset<3) cz_gfx_fill_rect(x+inset+3,y+row,5-2*inset,1,c[3]);
    }
}
