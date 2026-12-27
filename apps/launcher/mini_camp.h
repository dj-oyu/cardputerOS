/* avatar_bon. The visible gap between the network bar and terminal is 72 rows.
 * Keep the sun in the notch between the speech balloon and the flame. */
enum { CAMP_GROUND=85 };
#define CAMP_RGB(c) CZ_RGB((c)>>16,((c)>>8)&255,(c)&255)
typedef struct { u16 top,horizon,peak,snow,slope,trees,near,soil,rim; } camp_light_t;
#define CAMP(a,b,c,d,e,f,g,h,i) {CAMP_RGB(a),CAMP_RGB(b),CAMP_RGB(c),CAMP_RGB(d),                                CAMP_RGB(e),CAMP_RGB(f),CAMP_RGB(g),CAMP_RGB(h),CAMP_RGB(i)}
static const camp_light_t camp_lights[]={
    CAMP(0x78b4e8,0xffeacb,0x7387b3,0xffedda,0x547c96,0x386273,0x193847,0x536655,0xffd680),
    CAMP(0x307dd3,0xc3f3fa,0x5479aa,0xddeffe,0x356884,0x1b535c,0x102f44,0x486344,0xc6db79),
    CAMP(0x793883,0xff9957,0x994573,0xffbe78,0x623865,0x402955,0x211b38,0x613843,0xffaf50),
    CAMP(0x080e36,0x514485,0x393467,0x8584bb,0x292857,0x191e47,0x0b112e,0x252040,0xed8748)
};
#undef CAMP

static unsigned camp_seed;
static unsigned camp_noise(unsigned i)
{
    unsigned n=(i+camp_seed)*0x9e3779b9u;
    return n^(n>>16);
}

static void camp_pine(const cz_shapo_surface_t *dst,int x,int base,int height,
                      int wind,u16 shade,u16 rim)
{
    for (int j=0;j<height;j++) {
        int y=base-height+j;
        if (y<SKY_TOP) continue;
        // Displace broad horizontal bands, anchoring the roots.
        int mid=x+wind*((height-j+3)/6)*6/(height*8);
        int radius=(j*2+(j*5%height))/11;
        u16 *row=cz_shapo_row(dst,y);
        int edge=mid+(mid<130?radius:-radius);
        for (int i=CZ_MAX(0,mid-radius);i<=CZ_MIN(SKY_W-1,mid+radius);i++)
            row[i]=(i==edge && j%3)?rim:shade;
    }
}

static void camp_scene(const cz_shapo_surface_t *dst,unsigned tick,int period,bool initial)
{
    const camp_light_t *c=&camp_lights[period];
    if (initial) {
        camp_seed=(unsigned)cz_time_us();
        for (int y=0;y<SKY_H;y++)
            sky_palette[y]=cz_color_blend(c->horizon,c->top,CZ_CLAMP((y-SKY_TOP)*8,0,255));
    }
    int sx=period==1?116:109,sy=period==2?48:period==1?35:40;
    int radius=period==2?10:7;
    u16 sun=period==3?CAMP_RGB(0xffe8a1):period==2?CAMP_RGB(0xffdb88):CAMP_RGB(0xfffbd8);
    for (int y=dst->clip.y0;y<dst->clip.y1;y++) {
        u16 *row=cz_shapo_row(dst,y);
        for (int x=0;x<SKY_W;x++)
            row[x]=y>=CAMP_GROUND?c->soil:sky_palette[y];
        if (y<SKY_TOP || y>=SKY_BOTTOM) continue;
        for (int dx=-18;dx<=18;dx++) {
            int dy=y-sy,d=dx*dx+dy*dy;
            if (d>=324) continue;
            if (d<=radius*radius && (period!=3 || (dx+4)*(dx+4)+(dy+2)*(dy+2)>49))
                row[sx+dx]=sun;
            else row[sx+dx]=cz_color_blend(sun,row[sx+dx],(324-d)/4);
        }
    }
    if (period==3) {
        for (int i=0;i<32;i++) {
            unsigned r=camp_noise(i+51);
            int x=r%SKY_W,y=SKY_TOP+(r>>10)%27;
            cz_shapo_row(dst,y)[x]=cz_color_blend(sun,sky_palette[y],155+swell(tick+i)*6);
        }
    }
    for (int x=0;x<SKY_W;x++) {
        int d=x-55;
        int peak=CZ_MIN(59+swell(x/5)/2,36+(d<0?-d:d)/2);
        peak+=swell(x*2)/8+(int)(camp_noise(x)%3)-1;
        int foot=68+swell(x/4)/3+swell(x)/6;
        for (int y=peak;y<foot;y++) {
            int snow=46+swell(x*2)/4;
            cz_shapo_row(dst,y)[x]=y<snow && x+y<96+swell(y*2)/5?c->snow:c->peak;
        }
        for (int y=foot;y<CAMP_GROUND;y++) cz_shapo_row(dst,y)[x]=c->slope;
    }
    for (int i=0;i<39;i++) {
        unsigned r=camp_noise(i+121);
        int x=i*5+(int)(r%3)-1;
        int height=13+(int)((r>>10)%18);
        camp_pine(dst,x,CAMP_GROUND,height,swell(tick+i/3),c->trees,c->slope);
    }
    for (int i=0;i<6;i++)
        camp_pine(dst,i<3?i*9:187-(i-3)*9,89,56-i%3*9,swell(tick+i*2),c->near,c->trees);

    // Pool of firelight and a narrow trail leading back to the cabin.
    for (int y=CAMP_GROUND;y<SKY_BOTTOM;y++) {
        u16 *row=cz_shapo_row(dst,y);
        int path=72+(y-CAMP_GROUND)*3+swell(y)/2;
        for (int x=0;x<SKY_W;x++) {
            int dx=x-145;
            int glow=145-dx*dx/15-(SKY_BOTTOM-y)*6+swell(tick*3);
            if (x>=path && x<=path+(y-CAMP_GROUND)/2+2) glow=89;
            if (glow>0) row[x]=cz_color_blend(c->rim,c->soil,glow);
        }
    }
    // A timber hut beneath a short message. Lit panes and a steep roof.
    for (int j=0;j<19;j++) {
        u16 *row=cz_shapo_row(dst,70+j);
        int w=j<9?j*2:13;
        for (int x=-w;x<=w;x++) {
            u16 v=c->near;
            if (j>=9 && j<18 && x>-10 && x<12) {
                v=j%2?CAMP_RGB(0x783f3c):CAMP_RGB(0x552e36);
                if (x>=1 && x<=4 && j>10) v=c->near;
                if (j>=11 && j<=14 && ((x>=-7 && x<=-3 && x!=-5) || (x>=7 && x<=9)))
                    v=CAMP_RGB(0xffcf69);
            }
            if (j<9 && x>=w-1) v=c->rim;
            row[68+x]=v;
        }
    }
    for (int i=0;i<46;i++) {
        unsigned r=camp_noise(i+220);
        int x=r%SKY_W,h=3+(int)((r>>8)%6);
        if (x<18 || x>169) h+=10;
        int lean=swell(tick+x/6)/4;
        for (int j=0;j<h;j++) {
            int u=x+(lean*j*j)/(h*h);
            if (u<1 || u>=SKY_W-1) continue;
            u16 *row=cz_shapo_row(dst,SKY_BOTTOM-1-j);
            row[u]=c->near;
            if (j<h/2) row[u-1]=c->near;
            if (j==h-1 && i%3==0) row[u]=c->rim;
        }
    }
    for (int i=0;i<9;i++) {
        int age=(tick+7*i)%40;
        int x=141+(int)(camp_noise(300+i)%35)-17+swell(tick/2+i*7)/3;
        int y=87-age;
        u16 *row=cz_shapo_row(dst,y);
        row[x]=cz_color_blend(CAMP_RGB(0xffbd46),row[x],245-age*5);
    }
}
#undef CAMP_RGB
