/* The face stays at LCD resolution. The light transport pass reads a half
 * size emissive image and four segments of the actual moving wire model. */
#include <cz/smp.h>

enum { ROOM_W=AVATAR_CAT_W/2, ROOM_H=AVATAR_CAT_H/2, LIGHT_W=128,
       AVATAR_CAT_STRIPS=3, AVATAR_CAT_MARGIN=1+3+3,
       AVATAR_CAT_PITCH=(ROOM_W+AVATAR_CAT_STRIPS-1)/AVATAR_CAT_STRIPS+2*AVATAR_CAT_MARGIN };

static void avatar_cat_lighting_worker(void *unused);

static tgl_filter_t *avatar_cat_shader(const char *path)
{
    char *source=NULL;
    size_t len=0;
    if(cz_read_file(path,&source,&len))return NULL;
    tgl_error_t err={0};
    tgl_filter_t *shader=tgl_filter_open(source,len,&err);
    cz_free(source);
    if(!shader)CZ_LOGI("zclaw","%s %d:%d %s",path,err.line,err.col,err.msg);
    return shader;
}

static bool avatar_cat_room_open(void)
{
    if(avatar_cat.room)return true;
    avatar_cat.room=avatar_cat_shader("/sd/zclaw/avatar_cat.glsl");
    if(!avatar_cat.room)return false;
    cz_sem_init(&avatar_cat.work,0);
    cz_sem_init(&avatar_cat.ready,0);
    cz_sem_init(&avatar_cat.done,0);
    avatar_cat.worker=cz_thread_create("cat-light",avatar_cat_lighting_worker,NULL,32u<<10,cz_thread_get_prio(cz_thread_self()));
    if(!avatar_cat.worker)return false;
    avatar_cat.light=cz_dma_alloc(LIGHT_W*ROOM_H*2,64);
    avatar_cat.trail=cz_calloc((3*ROOM_W+AVATAR_CAT_STRIPS*AVATAR_CAT_PITCH)*ROOM_H,sizeof(u32));
    if(!avatar_cat.trail)return false;
    avatar_cat.near=avatar_cat.trail+ROOM_W*ROOM_H;
    avatar_cat.wide=avatar_cat.near+ROOM_W*ROOM_H;
    avatar_cat.scratch=avatar_cat.wide+ROOM_W*ROOM_H;
    avatar_cat.texture=cz_v3d_tex_create(ROOM_W,ROOM_H);
    return avatar_cat.light && avatar_cat.trail && avatar_cat.texture>0;
}

/* Find luminous wire segments near the temples and lower cheeks once per
 * mask. Score in model space: the sources must not jump as the head turns. */
static void avatar_cat_emitters(const u16 *lines,int count)
{
    float best[4]={0};
    memset(avatar_cat.sources,0,sizeof(avatar_cat.sources));
    const u16 *xyz=avatar_cat.data+32;
    for(int i=0;i<count;i++){
        const u16 *q=lines+4*i;
        const short *a=(const short *)(xyz+4*q[0]),*b=(const short *)(xyz+4*q[1]);
        if(q[0]==q[1] || q[3]==1 || q[3]==2 || q[3]==5 || q[3]==6 || q[3]==11)continue;
        float x=(a[0]+b[0])/16384.f,y=(a[1]+b[1])/16384.f;
        int k=(x>0)+2*(y>.19f);
        float dx=(a[0]-b[0])/8192.f,dy=(a[1]-b[1])/8192.f;
        float u=fabsf(x)-.62f,v=y-(k<2?-.35f:.56f);
        float score=fminf(.036f,dx*dx+dy*dy)*q[2]/(.09f+u*u+v*v);
        if(score>best[k]){best[k]=score;avatar_cat.sources[k]=(u16)i;}
    }
}

/* Accumulate actual wire power at four receiver patches in the room.
 * Use a midpoint quadrature per segment, with its projected length and
 * diameter as emitting area. Specular rays still use the four long edges. */
static void avatar_cat_radiance(float *out,const u16 *lines,int count,float scale,int pair)
{
    for(int i=0;i<count;i++){
        const u16 *q=lines+4*i;
        avatar_cat_point rgb=avatar_cat.ink[q[3]];
        avatar_cat_point a=avatar_cat.points[q[0]],b=avatar_cat.points[q[1]];
        float dx=a.x-b.x,dy=a.y-b.y;
        float area=(sqrtf(dx*dx+dy*dy)+.25f)*q[2]*(scale/4096.f);
        float x=(a.x+b.x)*.5f-206,y=54-(a.y+b.y)*.5f,z=(a.z+b.z)*.5f*scale;
        float r=rgb.x,g=rgb.y,blue=rgb.z;
        for(int j=2*pair;j<2*pair+2;j++){
            float u=x-((j&1)?34:-34),v=y-(j<2?-38:24),w=z+(j<2?0:64);
            float inv=1.f/sqrtf(140+u*u+v*v+w*w);
            float k=area*fmaxf(0,j<2?v:w)*inv*inv*inv;
            out[3*j]+=r*r*k;
            out[3*j+1]+=g*g*k;
            out[3*j+2]+=blue*blue*k;
        }
    }
    for(int i=6*pair;i<6*pair+6;i++)out[i]=sqrtf(out[i]/(.18f+out[i]));
}

/* Sliding box filters. Each pass has the same cost at either radius. */
static void avatar_cat_blur(const u32 *src,u32 *dst,u32 *temp,int radius,int width,int pitch)
{
    for(int pass=0;pass<2;pass++){
        int n=pass?ROOM_H:width,step=pass?AVATAR_CAT_PITCH:1,rows=pass?width:ROOM_H;
        const u32 *in=pass?temp:src;
        u32 *out=pass?dst:temp;

        for(int j=0;j<rows;j++){
            unsigned r=0,g=0,b=0;
            int base=j*(pass?1:AVATAR_CAT_PITCH);
            int from=j*(pass?1:pitch);
            for(int x=-radius;x<n;x++){
                if(x+radius<n){
                    u32 c=in[from+(x+radius)*step];
                    r+=c&255;g+=(c>>8)&255;b+=(c>>16)&255;
                }
                if(x>radius){
                    u32 c=in[from+(x-radius-1)*step];
                    r-=c&255;g-=(c>>8)&255;b-=(c>>16)&255;
                }
                if(x>=0)out[base+x*step]=radius==1?
                    r/3|((g/3)<<8)|((b/3)<<16):r/7|((g/7)<<8)|((b/7)<<16);
            }
        }
    }
}

static inline unsigned avatar_cat_channel(unsigned value,unsigned peak,unsigned glow)
{
    /* Screen blend: lift the filament core but keep coloured fringes. */
    unsigned sum=value+(value*value>>9)+((255-value)*glow>>8);
    if(peak>215)sum+=(peak-215)/2;
    return sum>255?255:sum;
}

static float avatar_cat_valve(float t)
{
    const float r=.58778525f; /* sin(pi/5), Geneva pin radius / shaft distance */
    float a=3.35f*t,c=cosf(2*(a-.51f*sinf(a))+.2f);
    if(c<=r)return 0;
    return sqrtf((c-r)*(1-r)/(1+r*r-2*r*c)*(1-.51f*cosf(a))/1.51f);
}

/* A single writer owns both tiled targets. The next pass consumes the
 * previous one through the TMU, never by CPU readback. Bound catch-up
 * after a missed frame, and clear the feedback after pauses or mask swaps. */
static bool avatar_cat_flow(void)
{
    int tick=(int)floorf(avatar_cat.time*30);
    if(!avatar_cat.valid || tick<avatar_cat.tick || tick-avatar_cat.tick>15){
        avatar_cat.valid=false;
        avatar_cat.tick=tick-1;
    }
    if(tick-avatar_cat.tick>3)avatar_cat.tick=tick-3;
    while(avatar_cat.tick<tick){
        float t=++avatar_cat.tick/30.f;
        /* The same joint(.012) as the brass mouth in export.mjs. Move the
         * source with the head, never the steam already in the room. */
        float cs=cosf(avatar_cat.yaw),sn=sinf(avatar_cat.yaw),pitch=.04f*cosf(2*t);
        float center=48+.5f*avatar_cat.scale*sn*(-.04f+.56703f*pitch);
        float lift=.5f*(58+1.2f*sinf(2*t)-avatar_cat.scale*(.56703f+.04f*pitch));
        float args[]={fabsf(cs)*avatar_cat.scale*1.28972f*.5f,lift,avatar_cat_valve(t-.14f),avatar_cat.valid?1.f:0,
                      .07f*sinf(14*t-2),.07f*sinf(14*t+2),
                      center,fmaxf(.1f,fabsf(cs)),avatar_cat_valve(t),avatar_cat_valve(t-.085f)};
        if(!tgl_filter_draw(avatar_cat.steam,avatar_cat.gpu,avatar_cat.gas[avatar_cat.read],0,avatar_cat.gas[avatar_cat.read^1],
                            args,10,t,NULL,0,0))return false;
        avatar_cat.read^=1;
        avatar_cat.valid=true;
    }
    return true;
}

/* One in-flight job under river_lock. All V3D work stays serial, while
 * the owner can blur wires concurrently. */
static void avatar_cat_lighting_worker(void *unused)
{
    (void)unused;
    for(;;){
        cz_sem_wait(&avatar_cat.work,-1);
        if(avatar_cat.stop)return;
#ifdef CZ_AVATAR_CAT_PROFILE
        u64 start=cz_time_us();
#endif
        bool gas=avatar_cat.skin==2 && avatar_cat.steam && avatar_cat.gas[0]>0 && avatar_cat.gas[1]>0 && avatar_cat_flow();
#ifdef CZ_AVATAR_CAT_PROFILE
        avatar_cat.cost[0]=(u32)(cz_time_us()-start);
#endif
        cz_sem_wait(&avatar_cat.ready,-1);
#ifdef CZ_AVATAR_CAT_PROFILE
        start=cz_time_us();
#endif
        avatar_cat.uniforms[40]=gas?1:0;
        avatar_cat.ok=avatar_cat.uploaded && tgl_filter_draw(avatar_cat.room,avatar_cat.gpu,avatar_cat.texture,gas?avatar_cat.gas[avatar_cat.read]:avatar_cat.texture,0,
                              avatar_cat.uniforms,41,avatar_cat.time,avatar_cat.light,LIGHT_W,ROOM_H);
        if(avatar_cat.skin==2 && !gas)CZ_LOGI("zclaw","avatar_cat steam unavailable");
#ifdef CZ_AVATAR_CAT_PROFILE
        avatar_cat.cost[1]=(u32)(cz_time_us()-start);
#endif
        cz_sem_post(&avatar_cat.done);
    }
}

typedef struct {
    const u16 *dst,*lines;
    int count,retain,lo,hi;
    float pulse;
} avatar_cat_frame_t;

/* The V3D calls stay on core 0. Start CPU units on the workers before
 * yielding to the submitter. Even a short polling pass can now overlap
 * useful work. No buffers are written by both sides. */


/* The image and each pair of receivers have separate output ranges.
 * Preserve the wire summation order within a receiver. */
static void avatar_cat_prepare(void *opaque,int unit,int core)
{
    avatar_cat_frame_t *job=opaque;
    if(!unit){
        const u16 *dst=job->dst;
        int retain=job->retain;
        for(int y=0;y<ROOM_H;y++)for(int x=0;x<ROOM_W;x++){
            int i=y*ROOM_W+x;
            avatar_cat.wide[i]=0;
            const u16 *a=dst+2*y*AVATAR_CAT_W+2*x;
            if(!retain && !(a[0]|a[1]|a[AVATAR_CAT_W]|a[AVATAR_CAT_W+1])){
                avatar_cat.trail[i]=0xff000000u;
                avatar_cat.near[i]=0;
                continue;
            }
            if(x<job->lo)job->lo=x;
            if(x>job->hi)job->hi=x;
            u32 prev=avatar_cat.trail[i];
            unsigned r=(prev&255)*retain>>8,g=((prev>>8)&255)*retain>>8,b=((prev>>16)&255)*retain>>8;
            for(int k=0;k<4;k++){
                unsigned c=a[(k>>1)*AVATAR_CAT_W+(k&1)];
                unsigned rr=(c>>11)<<3,gg=((c>>5)&63)<<2,bb=(c&31)<<3;
                if(rr>r)r=rr;
                if(gg>g)g=gg;
                if(bb>b)b=bb;
            }
            avatar_cat.trail[i]=r|(g<<8)|(b<<16)|0xff000000u;
            avatar_cat.near[i]=(r*r>>8)|((g*g>>8)<<8)|((b*b>>8)<<16);
        }
        return;
    }
    int pair=unit-1;
    float scale=avatar_cat.scale;
    const u16 *lines=job->lines;
    float *u=avatar_cat.uniforms;
    memset(u+28+pair*6,0,6*sizeof(float));
    for(int j=2*pair;j<2*pair+2;j++){
        const u16 *q=lines+4*avatar_cat.sources[j];
        avatar_cat_point a=avatar_cat.points[q[0]],b=avatar_cat.points[q[1]];
        float dx=b.x-a.x,dy=a.y-b.y,dz=(b.z-a.z)*scale;
        float *wire=u+6*j;
        wire[0]=a.x-206+.5f*dx;
        wire[1]=54-a.y+.5f*dy;
        wire[2]=a.z*scale+.5f*dz;
        wire[3]=dx;wire[4]=dy;wire[5]=dz;
        u[24+j]=sqrtf(dx*dx+dy*dy+dz*dz);
    }
    avatar_cat_radiance(u+28,lines,job->count,scale,pair);
    for(int k=28+pair*6;k<34+pair*6;k++)u[k]*=1+job->pulse;
}

static void avatar_cat_halo(void *opaque,int unit,int core)
{
    avatar_cat_frame_t *job=opaque;
    int lo=job->lo>AVATAR_CAT_MARGIN?job->lo-AVATAR_CAT_MARGIN:0;
    int hi=job->hi+AVATAR_CAT_MARGIN+1<ROOM_W?job->hi+AVATAR_CAT_MARGIN+1:ROOM_W;
    int left=lo+(hi-lo)*unit/AVATAR_CAT_STRIPS,right=lo+(hi-lo)*(unit+1)/AVATAR_CAT_STRIPS;
    /* A private halo of 1+3+3 columns on either side removes all
     * cross-worker dependencies. Only the interior is published. */
    int start=left>lo+AVATAR_CAT_MARGIN?left-AVATAR_CAT_MARGIN:lo;
    int end=right+AVATAR_CAT_MARGIN<hi?right+AVATAR_CAT_MARGIN:hi;
    int width=end-start;
    u32 strip[AVATAR_CAT_PITCH*ROOM_H];
    u32 *tmp=avatar_cat.scratch+unit*AVATAR_CAT_PITCH*ROOM_H;
    avatar_cat_blur(avatar_cat.near+start,strip,tmp,1,width,ROOM_W);
    for(int y=0;y<ROOM_H;y++)
        memcpy(avatar_cat.wide+y*ROOM_W+left,strip+y*AVATAR_CAT_PITCH+left-start,(right-left)*sizeof(u32));
    avatar_cat_blur(strip,strip,tmp,3,width,AVATAR_CAT_PITCH);
    avatar_cat_blur(strip,strip,tmp,3,width,AVATAR_CAT_PITCH);
    unsigned power=(unsigned)(185+100*job->pulse)*240;
    for(int y=0;y<ROOM_H;y++)for(int x=left;x<right;x++){
        int i=y*ROOM_W+x;
        unsigned narrow=avatar_cat.wide[i],wide=strip[y*AVATAR_CAT_PITCH+x-start];
        if(!(narrow|wide))continue;
        unsigned energy=(wide&255)+((wide>>8)&255)+(wide>>16);
        unsigned gain=power/(240+energy);
        unsigned gr=((narrow&255)*gain+(wide&255)*(gain>>1))>>8;
        unsigned gg=(((narrow>>8)&255)*gain+((wide>>8)&255)*(gain>>1))>>8;
        unsigned gb=((narrow>>16)*gain+(wide>>16)*(gain>>1))>>8;
        /* 10 bits each, with a flag for the tone curve even at zero gain. */
        avatar_cat.wide[i]=0x80000000u|gr|(gg<<10)|(gb<<20);
    }
}

/* 10:11:10 lanes hold RGB565 times the interpolation weight sum of 32. */
static inline u32 avatar_cat_expand(u32 c)
{
    return ((c&0xf800)<<10)|((c&0x07e0)<<5)|(c&31);
}

/* Read-only lighting and halos, independent whole output rows. */
enum { AVATAR_CAT_BANDS=12 };
static void avatar_cat_compose(void *opaque,int band,int core)
{
    u16 *dst=opaque;
    int first=AVATAR_CAT_H*band/AVATAR_CAT_BANDS,end=AVATAR_CAT_H*(band+1)/AVATAR_CAT_BANDS;
    for(int y=first;y<end;y++){
        u32 row[LIGHT_W+2];
        const u16 *in=avatar_cat.light+(y>>1)*LIGHT_W;
        int dy=y==0||y==AVATAR_CAT_H-1?0:((y&1)?LIGHT_W:-LIGHT_W);
        for(int j=0;j<LIGHT_W;j++)
            row[j+1]=3*avatar_cat_expand(in[j])+avatar_cat_expand(in[j+dy]);
        row[0]=row[1];row[LIGHT_W+1]=row[LIGHT_W];
        for(int x=0;x<AVATAR_CAT_W;x++){
            u16 *pixel=dst+y*AVATAR_CAT_W+x;
            int pos=(y>>1)*ROOM_W+(x>>1);
            int col=1+(x<96?x>>2:(x>>1)-24);
            int dx=x<96?((x&2)?1:-1):((x&1)?1:-1);
            unsigned w=x<96?((x&1)==((x>>1)&1)?3:1):2;
            unsigned sum=row[col]*(8-w)+row[col+dx]*w+avatar_cat_expand(0x0821)*16;
            unsigned c=((sum>>15)&0xf800)|((sum>>10)&0x7e0)|((sum>>5)&31);
            unsigned face=*pixel,base=face?face:c;
            unsigned glow=avatar_cat.wide[pos];
            if(!glow){*pixel=(u16)base;continue;}
            unsigned r=(base>>11)<<3,g=((base>>5)&63)<<2,bv=(base&31)<<3;
            unsigned peak=face?(r>g?(r>bv?r:bv):(g>bv?g:bv)):0;
            *pixel=cz_v3d_565_of8(avatar_cat_channel(r,peak,glow&1023),
                    avatar_cat_channel(g,peak,(glow>>10)&1023),avatar_cat_channel(bv,peak,(glow>>20)&1023));
        }
    }
}

static void avatar_cat_illuminate(u16 *dst,const u16 *lines,int count,bool changed,float t,
                          float scale,int state,float age,float yaw)
{
    if(avatar_cat.disabled || !count)return;
    if(!avatar_cat_room_open())goto fail;
    if(avatar_cat.skin==2 && !avatar_cat.steam){
        avatar_cat.steam=avatar_cat_shader("/sd/zclaw/steam.glsl");
        if(!avatar_cat.steam)goto fail;
        for(int i=0;i<2;i++){
            avatar_cat.gas[i]=cz_v3d_target_create(96,32);
            if(avatar_cat.gas[i]<=0)goto fail;
        }
    }
    if(changed || !avatar_cat.lit){
        avatar_cat_emitters(lines,count);
        avatar_cat.changed=avatar_cat.lit && t>avatar_cat.previous && t-avatar_cat.previous<.8f?t:t-2;
        avatar_cat.lit=true;
    }
    float elapsed=fmaxf(0,t-avatar_cat.previous);
    avatar_cat.previous=t;
    float pulse=fmaxf(0,1-(t-avatar_cat.changed)*1.24f);
    if(state==2)pulse=fmaxf(pulse,fmaxf(0,1-fabsf(age-1.1f)*3));
    int retain=(int)(pulse>0 && elapsed>0?255*expf(-elapsed*9):0);
    /* Submit flow before building the emissive texture. The QPU reads
     * only the previous flow target here. Always release ready, even on
     * upload failure, so teardown can never strand the worker. */
    avatar_cat.time=t;avatar_cat.yaw=yaw;avatar_cat.scale=scale;
    cz_sem_post(&avatar_cat.work);

    avatar_cat_frame_t job={.dst=dst,.lines=lines,.count=count,.retain=retain,.pulse=pulse,
                    .lo=ROOM_W/2,.hi=ROOM_W/2};
    cz_parallel_for(AVATAR_CAT_STRIPS,avatar_cat_prepare,&job);
    avatar_cat.uploaded=!cz_v3d_tex_write(avatar_cat.texture,0,0,0,ROOM_W,ROOM_H,avatar_cat.trail,ROOM_W);
    cz_sem_post(&avatar_cat.ready);
#ifdef CZ_AVATAR_CAT_PROFILE
    u64 before=cz_time_us();
#endif
    cz_parallel_for(AVATAR_CAT_STRIPS,avatar_cat_halo,&job);
#ifdef CZ_AVATAR_CAT_PROFILE
    u64 wait=cz_time_us();
    avatar_cat.cost[2]=(u32)(wait-before);
#endif
    cz_sem_wait(&avatar_cat.done,-1);
#ifdef CZ_AVATAR_CAT_PROFILE
    u64 compose=cz_time_us();
    avatar_cat.cost[3]=(u32)(compose-wait);
#endif
    if(!avatar_cat.ok)goto fail;
    cz_parallel_for(AVATAR_CAT_BANDS,avatar_cat_compose,dst);
#ifdef CZ_AVATAR_CAT_PROFILE
    avatar_cat.cost[4]=(u32)(cz_time_us()-compose);
#endif
    return;
fail:
    CZ_LOGI("zclaw","avatar_cat lighting unavailable");
    avatar_cat.disabled=true;
}
