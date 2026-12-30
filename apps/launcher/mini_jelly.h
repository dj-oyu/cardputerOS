/* avatar_jelly: one pulsing bell and six three-link strands. Sample the same
 * premultiplied artwork and regular UV grids as the chat portrait. */
static bool jelly_ready;
static mini_texture_t jelly_tex[2];

static void jelly_load(void)
{
    static const char *const paths[]={"/sd/layers/dome.spr","/sd/layers/tentacle.spr"};
    jelly_ready=mini_layers(paths,jelly_tex,2);
}

typedef struct {
    float bones[4][12];
    float width,height,phase;
} jelly_pose_t;

/* Interpolate the small Home waveform. Use different periods for the
 * contraction, drift and the travelling wave along the free ends. */
static float jelly_wave(float phase)
{
    int i=(int)phase;
    if(phase<i)i--;
    return (swell(i)+(swell(i+1)-swell(i))*(phase-i))*.0625f;
}

static float jelly_rim(float u,float phase)
{
    return 1.3f*jelly_wave(24*u-phase)+.85f*jelly_wave(phase*.56875f+u*9);
}

static void jelly_key(float *r,int parent,float x,float y,float angle)
{
    r[0]=parent;
    r[1]=r[4]=x;
    r[2]=r[5]=y;
    r[3]=r[6]=angle;
}

static float jelly_length(int i)
{
    static const float span[]={8,7,7.5f,8,7.2f,6.8f};
    return span[i];
}

static float jelly_angle(float phase,float i,int j)
{
    float u=(i-2.5f)*.25f,lag=phase-j*3.2f-i*.4f;
    return -.3f*u*(1-.6f*jelly_wave(lag*.75f))+
        .23f*jelly_wave(lag+i*4)+(.1f+.05f*j)*jelly_wave(lag*.4f+i*9);
}

static void jelly_layers(const cz_shapo_surface_t *fb,void *user)
{
    const jelly_pose_t *p=user;
    const cz_rect_t c=fb->clip;
    // Mesh points are 16-bit Q4: count them from the clip's corner, so that
    // large scales fit.
    const int k=fb->scale;
    const float ox=(float)c.x0/k,oy=(float)c.y0/k,q4=16*k;
    cz_mesh_target_t dst={.pixels=fb->pixels+c.y0*fb->stride+c.x0,.stride=fb->stride,
                          .w=c.x1-c.x0,.h=c.y1-c.y0};
    int16_t xy[9*7*2];
    const mini_texture_t *tex=&jelly_tex[1];
    const float *bell=p->bones[0];
    for(int i=0;i<6;i++) {
        // The two roots share a frame. Bend the free mesh rows independently.
        const float *root=p->bones[1+i/2];
        float ca=root[9],sa=root[10],offset=(i&1?.125f:-.125f)*p->width;
        float x=root[7]+offset*ca,y=root[8]+offset*sa,len=jelly_length(i);
        for(int j=0;j<=3;j++) {
            if(j==1 || j==2) {
                // Absolute tangent in bell space. |a| < .74 rad.
                float a=jelly_angle(p->phase,i,j),q=a*a;
                float sn=a*(1-q*(1.f/6-q/120)),cs=1-q*(.5f-q/24);
                ca=bell[9]*cs-bell[10]*sn;
                sa=bell[10]*cs+bell[9]*sn;
            }
            for(int e=0;e<2;e++) {
                float d=(e?1:-1)*(4.5f-.18f*j);
                xy[4*j+2*e]=(int16_t)(q4*(x+d*ca-ox));
                xy[4*j+2*e+1]=(int16_t)(q4*(y+d*sa-oy));
            }
            x-=len*sa;
            y+=len*ca;
        }
        cz_mesh_draw(&dst,pixels+tex->offset-1,tex->w,tex->h,xy,1,3,true,!(i&1),0);
    }
    const float *b=p->bones[0];
    for(int i=0;i<=8;i++) {
        float u=(i-4)*.25f,rim=jelly_rim(u,p->phase);
        float crown=jelly_wave(p->phase*.4375f+u*6);
        for(int j=0;j<=6;j++) {
            float v=(j-3)/3.f;
            float x=u*p->width+v*v*crown;
            float y=v*p->height+v*v*(v>0?rim:crown);
            int at=2*(9*j+i);
            xy[at]=(int16_t)(q4*(b[7]+b[9]*x-b[10]*y-ox));
            xy[at+1]=(int16_t)(q4*(b[8]+b[10]*x+b[9]*y-oy));
        }
    }
    tex=&jelly_tex[0];
    cz_mesh_draw(&dst,pixels+tex->offset-1,tex->w,tex->h,xy,8,6,true,false,0);
}

static void jelly_draw(cz_shapo_rig_t **rig,u64 t,enum mini_mode pose)
{
    cz_shapo_t *g=cz_shapo_screen();
    if(!g)return;
    bool think=pose==MINI_THINK,type=pose==MINI_TYPE,worry=pose==MINI_WORRY;
    bool asleep=pose==MINI_SLEEP,nod=pose==MINI_NOD;
    // 160 waveform cycles. Keep each frequency periodic across the wrap.
    float phase=(t%320000)*.016f;
    float drift=jelly_wave(phase*.2f+sea_seed%32);
    float beat=phase*.75f+2*drift;
    float pulse=.5f+.5f*jelly_wave(beat-2*jelly_wave(beat+8));
    float jet=.5f+.5f*jelly_wave(beat-3);
    float rise=asleep?5:type?4:worry?3:nod?2*jelly_wave(phase*2):0;
    jelly_pose_t p;
    p.phase=phase;
    p.width=30-4.5f*pulse;
    p.height=17+2.5f*pulse;
    jelly_key(p.bones[0],-1,279+3*drift+2*jelly_wave(phase*.5f),
              84+rise-(type?2:6)*jet,drift*.09f+(think?-.1f:0));
    for(int pair=0;pair<3;pair++) {
        float i=2*pair+.5f,u=(i-2.5f)*.25f;
        jelly_key(p.bones[1+pair],0,u*p.width,p.height*.38f+jelly_rim(u,phase),
                  jelly_angle(phase,i,0));
    }
    if(!cz_shapo_rig_pose(rig,p.bones[0],4,0))return;
    cz_rect_t area=cz_rect_xywh(238,49,82,76);
    cz_shapo_raster(g,&area,jelly_layers,&p);
    const float *b=p.bones[0];
    int x=b[7]+.5f,y=b[8]+1.5f;
    const u16 ink=CZ_RGB(38,19,71);
    bool aa=cz_shapo_set_antialias(g,true);
    for(int s=-1;s<=1;s+=2) {
        int ex=x+s*(int)(p.width*.37f+.5f),ey=y+(int)(s*10*b[10]);
        cz_shapo_fill_round_rect(g,ex+s*4-3,ey+6,6,2,1,CZ_RGB(255,175,213),220);
        if(asleep || t%3870>3680 || nod) {
            cz_shapo_quad(g,ex-4,ey+1,ex,ey+(nod?-5:3),ex+4,ey+1,2,ink);
            continue;
        }
        int h=type?4:6;
        cz_shapo_fill_round_rect(g,ex-4,ey-h,9,h*2,4,ink,255);
        cz_shapo_quad(g,ex-s*3,ey-h+1,ex,ey-h-1,ex+s*5,ey-1,2,ink);
        cz_shapo_fill_round_rect(g,ex-3,ey-h+2,7,h*2-3,3,CZ_RGB(82,23,142),255);
        cz_shapo_fill_round_rect(g,ex-3,ey,7,h-1,2,CZ_RGB(151,69,228),255);
        cz_shapo_fill_rect(g,ex-2,ey+h-3,5,1,CZ_RGB(230,164,255),255);
        cz_shapo_fill_circle(g,ex-1,ey-2,1,CZ_WHITE,255);
        for(int j=0;j<3;j++) {
            int q=(int)(phase*(.6f+j*.1f)+11*j+2*s+32)%32;
            int dx=swell(q+9*j)/7,dy=(16-q)*(h-2)/16;
            cz_shapo_fill_rect(g,ex+dx,ey+dy,1,1,j==1?CZ_RGB(144,255,255):CZ_WHITE,
                               255-CZ_MAX(q-16,16-q)*15);
        }
        if(worry || (think && s==1))
            cz_shapo_line(g,ex-3*s,ey-10,ex+3*s,ey-8,ink);
    }
    cz_shapo_quad(g,x-3,y+6,x,y+(worry||think?3:10),x+3,y+6,2,ink);
    cz_shapo_set_antialias(g,aa);
}
