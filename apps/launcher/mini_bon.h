/* Five rising streams above a fixed, round ember. Sample the source at
 * retarded times so missed Home frames need no catch-up or persistent grid. */
typedef struct {
    int x,y,layer;
    i16 center[5][9],heat[5][9];  // quarter pixels
} mini_fire_t;

// avatar_bon has no sprite layers. Use the idle atlas for four scanline masks.
// Keep the edge coverage separate: the background and the tips underneath
// the two inner circles change every frame.
static const struct { int dy,r; u16 color; } fire_disc[]={
    {0,19,RGB(255,106,23)}, {1,17,RGB(255,169,26)},
    {2,15,RGB(255,218,66)}, {5,12,RGB(255,243,119)}
};
static const u8 *fire_rows[4];

void mini_fire_prepare(void *atlas,unsigned bytes)
{
    enum { side=39, scratch=side*side*2 };
    fire_rows[0]=NULL;
    if(bytes<scratch+4*side*(side+4))return;
    u16 *buf=atlas;
    cz_shapo_t *g=cz_shapo_wrap(buf,side,side);
    if(!g)return;
    bool aa=cz_shapo_set_antialias(g,true);
    u8 *out=(u8 *)atlas+scratch;
    for(int i=0;i<4;i++) {
        int r=fire_disc[i].r;
        fire_rows[i]=out;
        // Green over red encodes ShapoGFX's 0..64 coverage exactly:
        // floor(63*a/64) = a-1 for a>0. Red distinguishes zero from one.
        cz_shapo_clear(g,0xf800);
        dot(g,19,19,r,0x07e0);
        for(int y=19-r;y<=19+r;y++) {
            const u16 *row=buf+y*side;
            int l=0,h=side;
            while(l<h && row[l]==0xf800)l++;
            while(h>l && row[h-1]==0xf800)h--;
            int a=l,b=h;
            while(a<h && row[a]!=0x07e0)a++;
            while(b>a && row[b-1]!=0x07e0)b--;
            *out++=l; *out++=a; *out++=b; *out++=h;
            for(int k=l;k<h;k++)if(k<a || k>=b)
                *out++=((row[k]>>5)&63)+1;
        }
    }
    cz_shapo_set_antialias(g,aa);
    cz_shapo_unwrap(g);
}

static u16 fire_blend(u16 dst,u16 src,unsigned a)
{
    // Same packed 6-bit interpolation as ShapoGFX blendAlphaRgb565<6>.
    unsigned rb=(dst&0xf81f)*(64-a)+(src&0xf81f)*a;
    unsigned g=(dst&0x07e0)*(64-a)+(src&0x07e0)*a;
    return ((rb>>6)&0xf81f)|((g>>6)&0x07e0);
}

static void fire_body(const cz_shapo_surface_t *dst,void *data)
{
    const mini_fire_t *p=data;
    const cz_rect_t c=dst->clip;
    int x=p->x-19;
    for(int i=p->layer;i<p->layer+2;i++) {
        int r=fire_disc[i].r,top=p->y+fire_disc[i].dy-r;
        u16 color=fire_disc[i].color;
        const u8 *v=fire_rows[i];
        for(int y=top;y<=top+2*r && y<c.y1;y++) {
            int l=v[0],a=v[1],b=v[2],h=v[3];
            const u8 *edge=v+4;
            v=edge+(a-l)+(h-b);
            if(y<c.y0)continue;
            u16 *row=cz_shapo_row(dst,y);
            for(int k=CZ_MAX(l,c.x0-x);k<CZ_MIN(a,c.x1-x);k++)
                row[x+k]=fire_blend(row[x+k],color,edge[k-l]);
            for(int k=CZ_MAX(a,c.x0-x);k<CZ_MIN(b,c.x1-x);k++)
                row[x+k]=color;
            for(int k=CZ_MAX(b,c.x0-x);k<CZ_MIN(h,c.x1-x);k++)
                row[x+k]=fire_blend(row[x+k],color,edge[a-l+k-b]);
        }
    }
}

static void fire_pair(cz_shapo_t *g,mini_fire_t *p,int layer)
{
    // The cached masks are for the LCD: draw smooth circles in a HiDPI window.
    if(!fire_rows[0] || cz_gfx_scale_of(cz_gfx())>1) {
        for(int i=layer;i<layer+2;i++)
            dot(g,p->x,p->y+fire_disc[i].dy,fire_disc[i].r,fire_disc[i].color);
        return;
    }
    p->layer=layer;
    cz_rect_t area=cz_rect_xywh(p->x-19,p->y-19,39,39);
    cz_shapo_raster(g,&area,fire_body,p);
}

static int fire_noise(unsigned t)
{
    unsigned i=t>>8,f=t&255;
    unsigned a=i*0x9e3779b9u,b=a+0x9e3779b9u;
    a=(a^(a>>16))&255;
    b=(b^(b>>16))&255;
    return (int)((a*(256-f)+b*f)>>8)-128;
}

// Four source samples at 9 px intervals plus a cold boundary at 36 px.
// Fill half steps with the Catmull-Rom midpoint using endpoint tangents.
static void fire_midpoints(i16 *v)
{
    for(int j=0;j<8;j+=2) {
        int a=j?v[j-2]:2*v[0]-v[2];
        int d=j<6?v[j+4]:2*v[8]-v[6];
        v[j+1]=(9*(v[j]+v[j+2])-a-d)/16;
    }
}

static void fire_tips(const cz_shapo_surface_t *dst,void *data)
{
    const mini_fire_t *p=data;
    const cz_rect_t c=dst->clip;
    const int z=dst->scale,den=9*z;
    static const u16 color[]={RGB(255,106,23),RGB(255,169,26),RGB(255,218,66)};
    for(int y=c.y0;y<c.y1;y++) {
        int h=2*(z*(p->y-7)-1-y),j=h/den,f=h%den;
        u16 *row=cz_shapo_row(dst,y);
        int mid[5],radius[5];
        for(int i=0;i<5;i++) {
            const i16 *x=p->center[i]+j,*r=p->heat[i]+j;
            mid[i]=(z*p->x*36+x[0]*(den-f)+x[1]*f+18)/36;
            radius[i]=r[0]*(den-f)+r[1]*f;
        }
        // Merge all five spans before advancing to the next hotter band.
        for(int k=0;k<3;k++)for(int i=0;i<5;i++) {
            int width=radius[i]-z*k*89;
            if(width<18)continue;
            int r=width/36;
            int end=CZ_MIN(c.x1,mid[i]+r+1);
            for(int x=CZ_MAX(c.x0,mid[i]-r);x<end;x++)row[x]=color[k];
        }
    }
}

static void mini_fire(cz_shapo_t *g,int x,int y,u64 t,bool type,bool sleep)
{
    mini_fire_t p;
    p.x=x;
    p.y=y;
    unsigned clock=(unsigned)(t/(sleep?3:1));
    int wind[4];
    for(int j=0;j<4;j++)wind[j]=fire_noise(clock/2+6500-j*68);
    for(int i=0;i<5;i++) {
        int s=i-2,edge=s<0?-s:s;
        i16 *center=p.center[i],*heat=p.heat[i];
        for(int j=0;j<4;j++) {
            unsigned phase=clock+7153*i-j*266;
            int ripple=fire_noise(phase+5081);
            center[2*j]=s*(24-j)+j*(wind[j]+ripple)/21;
            int fuel=fire_noise(phase);
            int r=34-6*edge-j*(12+2*edge)+(type?4*j:0)-(sleep?7*j:0);
            heat[2*j]=r+fuel*CZ_MIN(j,2)/16;
        }
        center[8]=center[6]+(center[6]-center[4])/2;
        heat[8]=-18;
        fire_midpoints(center);
        fire_midpoints(heat);
    }
    fire_pair(g,&p,0);
    cz_rect_t area=cz_rect_xywh(x-32,y-43,65,36);
    cz_shapo_raster(g,&area,fire_tips,&p);
    fire_pair(g,&p,2);
    for(int i=0;i<(type?5:2);i++) {
        unsigned age=(clock+487*i)%1120;
        int dx=(i&1?1:-1)*(15+i)+fire_noise(clock/2+i*512)/28;
        dot(g,x+dx,y-16-(int)age/36,age<400?2:1,
            age<580?RGB(255,238,110):RGB(255,135,31));
    }
}
