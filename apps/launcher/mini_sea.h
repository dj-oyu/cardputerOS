/* Shallow water for avatar_jelly. Only rows between the network bar and terminal
 * move. Build a one-dimensional light profile and fan it out with depth. */
static unsigned sea_seed;

static unsigned sea_random(unsigned n)
{
    n=(n+sea_seed)*0x9e3779b9u;
    return n^(n>>16);
}

static void sea_dot(const cz_shapo_surface_t *dst,int x,int y,u16 color)
{
    if ((unsigned)x<SKY_W && y>=SKY_TOP && y<SKY_BOTTOM)
        cz_shapo_row(dst,y)[x]=color;
}

/* avatar_jelly.js spot mask at Home scale. Store just one quadrant of each
 * ellipse: peak * max(0, 1 - u*u - v*v)^2, height/width = 0.84. */
static void sea_shadow(const cz_shapo_surface_t *dst,int x,int y,int size)
{
    static const u8 opacity[3][3][3]={
        {{87,56,4},{45,24,0},{0,0,0}},
        {{125,92,24},{80,55,7},{5,1,0}},
        {{163,131,55},{118,91,31},{27,15,0}}
    };
    if (x<-2 || x>=SKY_W+2) return;
    for (int dy=-2;dy<=2;dy++) {
        if (y+dy<SKY_TOP || y+dy>=SKY_BOTTOM) continue;
        u16 *row=cz_shapo_row(dst,y+dy);
        const u8 *mask=opacity[size][dy<0?-dy:dy];
        for (int dx=-2;dx<=2;dx++) {
            u8 a=mask[dx<0?-dx:dx];
            if (a && (unsigned)(x+dx)<SKY_W)
                row[x+dx]=cz_color_blend(CZ_RGB(6,26,67),row[x+dx],a);
        }
    }
}

static void sea_life(const cz_shapo_surface_t *dst,unsigned t)
{
    /* Keep the two inexpensive paths independent of the spot rendering. */
    for (int k=0;k<2;k++) {
        int dir=k?-1:1;
        int lead=k?212-(int)((t/2+140)%276):(int)((t/3+133)%276)-24;
        for (int i=0;i<8;i++) {
            unsigned r=sea_random(23*k+i);
            int x=lead-dir*(i*8+(int)(r%6))+swell(t/3+r)/6;
            int y=(k?86:36)+(int)((r>>8)%11)-5+swell(t/2+i+13*k)/6;
            sea_shadow(dst,x,y,(k*8+i)%3);
        }
    }
    for (int i=0;i<22;i++) {
        unsigned r=sea_random(i+55);
        int x=(int)(r%SKY_W)+swell(t/2+r)/4;
        int y=101-(int)((t*(1+i%3)/2+(r>>9))%78);
        u16 rim=sky_palette[y<60?108:78];
        if (i%3) {
            sea_dot(dst,x,y,rim);
        } else {
            for (int d=-1;d<=1;d++) {
                sea_dot(dst,x+d,y-2,rim);
                sea_dot(dst,x+d,y+2,sky_palette[63]);
                sea_dot(dst,x-2,y+d,rim);
                sea_dot(dst,x+2,y+d,sky_palette[71]);
            }
            sea_dot(dst,x-1,y-1,CZ_RGB(220,255,255));
        }
    }
}

static void sea_frame(const cz_shapo_surface_t *dst,unsigned t,bool initial)
{
    if (initial) {
        sea_seed=(unsigned)cz_time_us();
        for (int i=0;i<128;i++)
            sky_palette[i]=CZ_RGB(7+i*i/95,24+i*7/4,65+i*11/8);
    }
    u8 light[256]={0};
    for (int i=0;i<5;i++) {
        unsigned r=sea_random(80+i);
        int center=31+i*43+(int)(r%15)+swell(t/2+r)/4;
        int width=9+(int)((r>>8)%17);
        int power=30+swell(t/2+i*7)+swell(t/3+r)/2;
        for (int d=-width;d<=width;d++)
            light[center+d]+=(u8)(power*(width*width-d*d)/(width*width));
    }
    u8 indices[SKY_W];
    int start=dst->clip.y0,end=dst->clip.y1;
    for (int y=start;y<end;y++) {
        int step=256-y/2;
        int u=24*256+y*100+swell(t/3+y/13)*24;
        int level=81-y*3/5;
        // Ease the shafts into the stationary margins above and below.
        int fade=CZ_CLAMP(CZ_MIN(y-SKY_TOP,SKY_BOTTOM-1-y),0,6);
        int gain=(144-y)*fade/6;
        for (int x=0;x<SKY_W;x++,u+=step) {
            int v=level+(light[u>>8]*gain>>7);
            indices[x]=(u8)CZ_MIN(v,127);
        }
        cz_shapo_indexed(cz_shapo_row(dst,y),indices,SKY_W,sky_palette);
    }
    sea_life(dst,t);
}
