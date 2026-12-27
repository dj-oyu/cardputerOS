/* A2 uses the same premultiplied layers as chat. Home owns one atlas
 * at a time. Reduce each layer in place before opening the next. */
enum { FOX_FACE, FOX_EAR, FOX_ARM, FOX_PAW };
static mini_texture_t fox_tex[4];
static bool fox_ready;
static u32 fox_seed;

static void fox_load(void)
{
    static const char *const names[]={"/sd/layers/fox.spr","/sd/layers/ear.spr",
                                     "/sd/layers/forearm.spr","/sd/layers/paw.spr"};
    int offset=0;
    fox_ready=false;
    for(int i=0;i<4;i++) {
        cz_file_t *file;
        u16 size[2];
        if(cz_open(names[i],CZ_O_RDONLY,&file))return;
        bool ok=cz_read(file,size,4)==4;
        u32 *dst=pixels+offset;
        if(ok) {
            int w=size[0],h=size[1];
            ok=w>=2 && h>=2 && (unsigned)w*h<=sizeof pixels/sizeof pixels[0]-offset &&
               cz_fsize(file)==4+4*w*h && cz_read(file,dst,4*w*h)==4*w*h;
        }
        cz_close(file);
        if(!ok)return;
        int w=size[0],h=size[1];
        fox_tex[i]=(mini_texture_t){offset,w/2,h/2};
        for(int j=0;j<h/2;j++)for(int k=0;k<w/2;k++) {
            const u32 *q=dst+2*(j*w+k);
            const u32 mask=0x00ff00ffu;
            u32 rb=(q[0]&mask)+(q[1]&mask)+(q[w]&mask)+(q[w+1]&mask);
            u32 ga=(q[0]>>8&mask)+(q[1]>>8&mask)+(q[w]>>8&mask)+(q[w+1]>>8&mask);
            dst[j*(w/2)+k]=((rb+0x20002)>>2&mask)|(((ga+0x20002)>>2&mask)<<8);
        }
        offset+=(w/2)*(h/2);
    }
    fox_seed=cz_random_u32();
    fox_ready=true;
}

typedef struct {
    float bones[6][12];
    float fold,lift;
    bool paws;
} fox_pose_t;

/* Scale about the resting paws, keeping the terminal edge fixed. */
static const float fox_scale=.9f;
static float fox_x(float x) { return 280.f+(x-280.f)*fox_scale; }
static float fox_y(float y) { return 120.f+(y-120.f)*fox_scale; }

static void fox_sprite(const cz_shapo_surface_t *fb,int id,const float *b,
                       float dx,float dy,int w,int h)
{
    const mini_texture_t *tex=&fox_tex[id];
    float a=b[9],s=b[10];
    int tr[]={0,0,(int)(16*fox_x(b[7]+a*dx-s*dy)),(int)(16*fox_y(b[8]+s*dx+a*dy)),
              (int)(w*16*fox_scale),(int)(h*16*fox_scale),(int)(4096*a),(int)(4096*s),0};
    cz_rect_t c=fb->clip;
    cz_sprite_project(fb->pixels,fb->stride,c.x0,c.y0,c.x1,c.y1,
                      pixels+tex->offset,tex->w,tex->h,tr,0);
}

static void fox_layers(const cz_shapo_surface_t *fb,void *user)
{
    fox_pose_t *p=user;
    if(!p->paws) {
        for(int i=0;i<2;i++)
            fox_sprite(fb,FOX_EAR,p->bones[2+i],0,-10,i?24:-24,30);
        fox_sprite(fb,FOX_FACE,p->bones[1],0,-3,65,52);
        return;
    }
    fox_sprite(fb,FOX_PAW,p->bones[4],0,0,-19,13);
    const float *paw=p->bones[5];
    if(p->lift>0) {
        cz_shapo_surface_t behind=*fb;
        behind.clip.y1=CZ_MIN(behind.clip.y1,121);
        if(behind.clip.y0<behind.clip.y1)
            fox_sprite(&behind,FOX_ARM,paw,0,(120-paw[8])*.5f,14,128-(int)paw[8]);
    }
    fox_sprite(fb,FOX_PAW,paw,0,0,19,13+(int)(p->lift*(4-6*p->fold)));
}

static float fox_ease(int elapsed,int span)
{
    float f=CZ_CLAMP(elapsed,0,span)/(float)span;
    return f*f*(3-2*f);
}

static void fox_draw(cz_shapo_rig_t **rig,u64 t,enum mini_mode pose)
{
    cz_shapo_t *g=cz_shapo_screen();
    if(!g)return;
    bool idle=pose==MINI_IDLE,think=pose==MINI_THINK,type=pose==MINI_TYPE;
    bool worry=pose==MINI_WORRY,nod=pose==MINI_NOD;
    bool blink=pose==MINI_SLEEP || t%3680>=3520;
    int u=idle && t<2750?(int)t:0;
    float lift=fox_ease(u-350,480)*fox_ease(2750-u,520);
    int phase=CZ_CLAMP(u-830,0,1400)%700;
    float fold=fox_ease(CZ_MIN(phase,700-phase),350);
    int step=type?200:310;
    int beat=t%(type?1600:2520);
    int tap=beat/step;
    float hit=(type || think) && tap<(type?6:4)?
        fox_ease(beat%step,step/2)*fox_ease(step-beat%step,step/2):0;
    // Independent, occasional flick on one ear, with a short recoil.
    u32 pick=fox_seed+(u32)(t/4800)*0x9e3779b9u;
    pick=(pick^(pick>>16))*0x85ebca6bu;
    int age=(int)(t%4800)-700-(int)(pick%3200);
    float flick=age>=0 && age<480?(age<160?.29f:age<320?-.12f:.04f):0;
    float spread=worry?.48f:pose==MINI_SLEEP?.32f:.09f;
    float turn=think?-.10f:worry?.10f:0;
    float f=fox_ease((int)(t%3200),1600)*fox_ease(3200-(int)(t%3200),1600);
    float dip=nod?4*fox_ease(t%720,360)*fox_ease(720-t%720,360):0;
    float leftEar=-spread-(pick&1?flick:0);
    float rightEar=spread+(pick&1?0:flick)+(think?.24f:0);
    float leftY=1-(tap%2?0:hit*6);
    float rightX=16+lift*(8-4*fold);
    float rightY=1-lift*(21-6*fold)-(tap%2?hit*6:0);
    float wrist=.04f+lift*(.24f*fold-.10f);
    fox_pose_t data={.lift=lift,.fold=fold,.bones={
        {-1,280,119,0,280,119,0},
        {0,-2,-31+dip,turn-.05f,1,-29+dip,turn+.05f},
        {1,-16,-10,leftEar,-16,-10,leftEar},
        {1,16,-10,rightEar,16,-10,rightEar},
        {0,-16,leftY,-.04f,-16,leftY,-.04f},
        {0,rightX,rightY,wrist,rightX,rightY,wrist}
    }};
    if(!cz_shapo_rig_pose(rig,data.bones[0],6,f))return;
    cz_rect_t area=cz_rect_xywh(238,49,82,80);
    bool aa=cz_shapo_set_antialias(g,true);
    const u16 ink=CZ_RGB(54,22,19),black=CZ_RGB(16,9,17);
    cz_shapo_fill_round_rect(g,259,100,42,21,9,ink,255);
    cz_shapo_fill_round_rect(g,260,101,40,20,9,CZ_RGB(255,123,35),255);
    cz_shapo_fill_circle(g,280,111,10,CZ_RGB(255,239,207),255);
    cz_shapo_raster(g,&area,fox_layers,&data);
    const float *face=data.bones[1];
    int x=fox_x(face[7])+(think?-2:0),y=fox_y(face[8])+2;
    for(int s=-1;s<=1;s+=2) {
        int ex=x+s*10,ey=y+(int)(face[10]*s*10);
        if(blink || nod || (s==1 && lift>.7f)) {
            cz_shapo_quad(g,ex-5,ey,ex,ey+(blink?2:-6),ex+5,ey,2,ink);
        } else {
            int h=think?2:3;
            cz_shapo_fill_round_rect(g,ex-6,ey-h,12,2*h,3,CZ_WHITE,255);
            cz_shapo_fill_circle(g,ex-s,ey,h,black,255);
            cz_shapo_quad(g,ex-6*s,ey,ex,ey-h,ex+6*s,ey-h,2,black);
            cz_shapo_quad(g,ex-s,ey+h,ex+4*s,ey+h,ex+6*s,ey-1,1,black);
            cz_shapo_fill_rect(g,ex-s+(int)(f*2)-1,ey-1,1,1,CZ_WHITE,255);
        }
        if(worry)cz_shapo_line(g,ex-3*s,ey-7,ex+3*s,ey-5,ink);
        cz_shapo_fill_round_rect(g,ex+4*s-3,ey+4,6,2,1,CZ_RGB(255,156,109),255);
    }
    cz_shapo_fill_round_rect(g,x-2,y+5,5,3,1,ink,255);
    int lip=y+(worry?12:9);
    cz_shapo_quad(g,x-4,lip,x,y+(worry?9:13),x+4,lip,2,ink);
    data.paws=true;
    cz_shapo_raster(g,&area,fox_layers,&data);
    cz_shapo_set_antialias(g,aa);
}
