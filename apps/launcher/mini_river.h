/* A single ink wash for the fox. Local coordinates in the 188 x 130
 * Home cache. The moon sits between the speech balloon and the ears. */
enum { RIVER_Y=71, RIVER_END=99, MOON_X=107, MOON_Y=39, HALF_STRIP=32 };

static int paper_noise(unsigned x, unsigned y)
{
    u32 n=x*0x9e3779b9u+y*0x85ebca6bu;
    n=(n^(n>>16))*0x7feb352du;
    return (int)((n^(n>>15))&31);
}

static u16 wash(int v)
{
    v=CZ_CLAMP(v,0,255);
    return CZ_RGB(v*245/256,22+v*218/256,38+v*187/256);
}

/* Broken moonlight. Each scanline has a phase and a speed. The grain
 * stays put while the reflected strip bends and opens into fine ripples. */
static void river_light(const cz_shapo_surface_t *dst, unsigned tick)
{
    for (int y=0;y<RIVER_END-RIVER_Y;y++) {
        unsigned phase=y*13+tick;
        int x=MOON_X+(swell(phase)*(4+y/4)+swell(tick*2+y*5)*3)/16;
        int width=4+y/4+(swell(phase*3)+16)/5;
        int shine=115+swell(phase*2+y)*4;
        for (int i=MOON_X-HALF_STRIP;i<=MOON_X+HALF_STRIP;i++) {
            int d=i>x?i-x:x-i;
            int grit=paper_noise(i/3,y);
            int v=124-y*3+grit+2*swell(i/4+y*11);
            if (d<width && grit>5) v+=shine;
            else if (d<width+4) v+=shine/4;
            cz_shapo_row(dst,y+RIVER_Y)[i]=sky_palette[CZ_CLAMP(v,0,255)];
        }
    }
}

static void river_paint(const cz_shapo_surface_t *dst)
{
    for (int i=0;i<256;i++) sky_palette[i]=wash(i);
    for (int x=0;x<SKY_W;x++) {
        int ridge=RIVER_Y-5-(x<85?(85-x)/4:0)-(x>126?(x-126)/4:0)
                  +swell(x/3)/4+swell(x)/8+paper_noise(x,7)/12;
        for (int y=0;y<SKY_H;y++) {
            int grain=paper_noise(x,y);
            int dx=x-MOON_X, dy=y-MOON_Y, r=dx*dx+dy*dy;
            int v=25+y*2+grain/2+swell(y/2+x/10)+swell(y+x/16)/2;
            if (r<1024) v+=(1024-r)/15;
            if (r<101+grain/2) v=255-grain/4;
            if (y>=ridge) v=65+(y-ridge)*4+grain/2;
            if (y>=RIVER_Y) v=124-(y-RIVER_Y)*3+paper_noise(x/3,y-RIVER_Y)
                                  +2*swell(x/4+(y-RIVER_Y)*11);
            cz_shapo_row(dst,y)[x]=sky_palette[CZ_CLAMP(v,0,255)];
        }
    }
}
