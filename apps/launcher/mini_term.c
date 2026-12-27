/* Two 13px lines. Scroll cached 1bpp rows, never re-shape text per frame. */
#ifdef CZ_ZCLAW
#include <cz/kernel.h>
#include <cz/services.h>
#include <string.h>
#include "home_panel.h"
#include "mini_term.h"

enum { X=142, Y=123, W=96, H=13, STRIDE=W/8, DURATION=208 };
#define INK CZ_RGB(10,18,42)
#define GREEN CZ_RGB(113,239,184)
typedef struct {
    unsigned index;
    u8 result;
    u8 mask[H*STRIDE];
} row_t;
static struct {
    cz_font_t font;
    row_t rows[CZ_ZCLAW_LINES+1]; /* one extra mask slides out at the top */
    unsigned count;
    u64 start,next;
} term;

void mini_term_init(void)
{
    memset(&term,0,sizeof term);
    term.font=*SMALL;
    term.font.fallback=&cz_font_ja12;
}

/* Resolve only through the first glyph that doesn't fit. Each row has the
 * same baseline, including when its first character is Japanese. */
static void raster(row_t *row,const char *text)
{
    memset(row->mask,0,sizeof row->mask);
    int x=0;
    u32 cp;
    while (x<W && (cp=cz_utf8_next(&text))) {
        cz_glyph_t g;
        if (!cz_font_lookup(&term.font,cp,&g)) cz_font_lookup(&term.font,'?',&g);
        if (x+g.adv>W) break;
        int top=11-term.font.baseline+g.dy;
        if (g.bits) for (int y=0;y<g.h;y++) {
            if (top+y<0 || top+y>=H) continue;
            const u8 *src=g.bits+y*((g.w+7)/8);
            u8 *dst=row->mask+(top+y)*STRIDE;
            for (int i=0;i<g.w;i++)
                if (src[i/8]&(128>>(i%8))) dst[(x+i)/8]|=128>>((x+i)%8);
        }
        x+=g.adv;
    }
}

static row_t *cached(unsigned index)
{
    return &term.rows[(index-1)%(CZ_ZCLAW_LINES+1)];
}

static void line(unsigned index,int y)
{
    if (!index || y+H<=Y || y>=Y+2*H) return;
    const row_t *row=cached(index);
    if (row->index!=index) return;
    u16 color=row->result==2?CZ_RGB(255,134,129):index==term.count?GREEN:SOFT;
    cz_gfx_bitmap1(X,y,W,H,row->mask,color,INK,true);
}

void mini_term_sync(const cz_zclaw_activity_t *a,bool show,bool motion)
{
    unsigned count=show?a->count:0;
    if (count!=term.count) {
        term.start=motion && term.count && count==term.count+1 ? cz_time_ms():0;
        term.next=0;
        if (count<term.count) memset(term.rows,0,sizeof term.rows);
        term.count=count;
    }
    if (!motion) term.start=0;
    // Resolve the two visible lines now. Never retain the agent's text or
    // a borrowed state pointer across UI events.
    for (unsigned i=0;i<CZ_ZCLAW_LINES && i<count;i++) {
        unsigned index=count-i,slot=(index-1)%CZ_ZCLAW_LINES;
        row_t *row=cached(index);
        u8 result=a->result[slot];
        if (row->index==index && row->result==result) continue;
        char text[sizeof a->line[0]+1];
        text[0]=result==2?'!':result?'>':'$';
        strlcpy(text+1,a->line[slot],sizeof text-1);
        raster(row,text);
        row->index=index;
        row->result=result;
    }
}

int mini_term_timeout(u64 now,int limit)
{
    if (!term.next) return limit;
    return term.next<=now?0:CZ_MIN(limit,(int)(term.next-now));
}

static void paint(u64 now)
{
    term.next=0;
    cz_gfx_fill_rect(X,Y,W,2*H,INK);
    int offset=0;
    u64 elapsed=now-term.start;
    if (term.start && elapsed<DURATION && cz_pm_state()==CZ_PM_ACTIVE) {
        offset=H-(int)(elapsed*H/DURATION);
        term.next=now+32;
    } else term.start=0;
    cz_rect_t saved,clip=cz_rect_xywh(X,Y,W,2*H);
    cz_gfx_get_clip(&saved);
    cz_gfx_set_clip(&clip);
    if (offset>0) line(term.count-2,Y-H+offset);
    line(term.count-1,Y+offset);
    line(term.count,Y+H+offset);
    cz_gfx_set_clip(&saved);
}

bool mini_term_animate(void)
{
    u64 now=cz_time_ms();
    if (!term.next || now<term.next) return false;
    paint(now);
    return true;
}

void mini_term_frame(void)
{
    cz_gfx_round_rect(138,121,176,30,4,NAVY,true);
    cz_gfx_round_rect(139,122,174,28,3,INK,true);
    cz_gfx_hline(143,122,166,ICE);
}

void mini_term_draw(u64 now)
{
    mini_term_frame();
    if (term.count) paint(now);
    else cz_gfx_text(X,Y+4,"$",SMALL,GREEN,INK);
}
#endif
