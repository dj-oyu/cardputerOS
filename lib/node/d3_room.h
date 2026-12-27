/* The face stays at LCD resolution. The light transport pass reads a half
 * size emissive image and four segments of the actual moving wire model. */
#include <cz/pool.h>

enum { ROOM_W=D3_W/2, ROOM_H=D3_H/2, LIGHT_W=128,
       D3_STRIPS=3, D3_MARGIN=1+3+3,
       D3_PITCH=(ROOM_W+D3_STRIPS-1)/D3_STRIPS+2*D3_MARGIN };

static void d3_lighting_worker(void *unused);

static tgl_filter_t *d3_shader(const char *path)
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

static bool d3_room_open(void)
{
    if(d3.room)return true;
    d3.room=d3_shader("/sd/zclaw/d3.glsl");
    if(!d3.room)return false;
    cz_sem_init(&d3.work,0);
    cz_sem_init(&d3.ready,0);
    cz_sem_init(&d3.done,0);
    d3.worker=cz_thread_create("cat-light",d3_lighting_worker,NULL,32u<<10,cz_thread_get_prio(cz_thread_self()));
    if(!d3.worker)return false;
    d3.light=cz_dma_alloc(LIGHT_W*ROOM_H*2,64);
    d3.trail=cz_calloc((3*ROOM_W+D3_STRIPS*D3_PITCH)*ROOM_H,sizeof(u32));
    if(!d3.trail)return false;
    d3.near=d3.trail+ROOM_W*ROOM_H;
    d3.wide=d3.near+ROOM_W*ROOM_H;
    d3.scratch=d3.wide+ROOM_W*ROOM_H;
    d3.texture=cz_v3d_tex_create(ROOM_W,ROOM_H);
    return d3.light && d3.trail && d3.texture>0;
}

/* Find luminous wire segments near the temples and lower cheeks once per
 * mask. Score in model space: the sources must not jump as the head turns. */
static void d3_emitters(const u16 *lines,int count)
{
    float best[4]={0};
    memset(d3.sources,0,sizeof(d3.sources));
    const u16 *xyz=d3.data+32;
    for(int i=0;i<count;i++){
        const u16 *q=lines+4*i;
        const short *a=(const short *)(xyz+4*q[0]),*b=(const short *)(xyz+4*q[1]);
        if(q[0]==q[1] || q[3]==1 || q[3]==2 || q[3]==5 || q[3]==6 || q[3]==11)continue;
        float x=(a[0]+b[0])/16384.f,y=(a[1]+b[1])/16384.f;
        int k=(x>0)+2*(y>.19f);
        float dx=(a[0]-b[0])/8192.f,dy=(a[1]-b[1])/8192.f;
        float u=fabsf(x)-.62f,v=y-(k<2?-.35f:.56f);
        float score=fminf(.036f,dx*dx+dy*dy)*q[2]/(.09f+u*u+v*v);
        if(score>best[k]){best[k]=score;d3.sources[k]=(u16)i;}
    }
}

/* Accumulate actual wire power at four receiver patches in the room.
 * Use a midpoint quadrature per segment, with its projected length and
 * diameter as emitting area. Specular rays still use the four long edges. */
static void d3_radiance(float *out,const u16 *lines,int count,float scale,int pair)
{
    for(int i=0;i<count;i++){
        const u16 *q=lines+4*i;
        d3_point rgb=d3.ink[q[3]];
        d3_point a=d3.points[q[0]],b=d3.points[q[1]];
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
static void d3_blur(const u32 *src,u32 *dst,u32 *temp,int radius,int width,int pitch)
{
    for(int pass=0;pass<2;pass++){
        int n=pass?ROOM_H:width,step=pass?D3_PITCH:1,rows=pass?width:ROOM_H;
        const u32 *in=pass?temp:src;
        u32 *out=pass?dst:temp;

        for(int j=0;j<rows;j++){
            unsigned r=0,g=0,b=0;
            int base=j*(pass?1:D3_PITCH);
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

static inline unsigned d3_channel(unsigned value,unsigned peak,unsigned glow)
{
    /* Screen blend: lift the filament core but keep coloured fringes. */
    unsigned sum=value+(value*value>>9)+((255-value)*glow>>8);
    if(peak>215)sum+=(peak-215)/2;
    return sum>255?255:sum;
}

static float d3_valve(float t)
{
    const float r=.58778525f; /* sin(pi/5), Geneva pin radius / shaft distance */
    float a=3.35f*t,c=cosf(2*(a-.51f*sinf(a))+.2f);
    if(c<=r)return 0;
    return sqrtf((c-r)*(1-r)/(1+r*r-2*r*c)*(1-.51f*cosf(a))/1.51f);
}

/* A single writer owns both tiled targets. The next pass consumes the
 * previous one through the TMU, never by CPU readback. Bound catch-up
 * after a missed frame, and clear the feedback after pauses or mask swaps. */
static bool d3_flow(void)
{
    int tick=(int)floorf(d3.time*30);
    if(!d3.valid || tick<d3.tick || tick-d3.tick>15){
        d3.valid=false;
        d3.tick=tick-1;
    }
    if(tick-d3.tick>3)d3.tick=tick-3;
    while(d3.tick<tick){
        float t=++d3.tick/30.f;
        /* The same joint(.012) as the brass mouth in export.mjs. Move the
         * source with the head, never the steam already in the room. */
        float cs=cosf(d3.yaw),sn=sinf(d3.yaw),pitch=.04f*cosf(2*t);
        float center=48+.5f*d3.scale*sn*(-.04f+.56703f*pitch);
        float lift=.5f*(58+1.2f*sinf(2*t)-d3.scale*(.56703f+.04f*pitch));
        float args[]={fabsf(cs)*d3.scale*1.28972f*.5f,lift,d3_valve(t-.14f),d3.valid?1.f:0,
                      .07f*sinf(14*t-2),.07f*sinf(14*t+2),
                      center,fmaxf(.1f,fabsf(cs)),d3_valve(t),d3_valve(t-.085f)};
        if(!tgl_filter_draw(d3.steam,d3.gpu,d3.gas[d3.read],0,d3.gas[d3.read^1],
                            args,10,t,NULL,0,0))return false;
        d3.read^=1;
        d3.valid=true;
    }
    return true;
}

/* One in-flight job under river_lock. All V3D work stays serial, while
 * the owner can blur wires concurrently. */
static void d3_lighting_worker(void *unused)
{
    (void)unused;
    for(;;){
        cz_sem_wait(&d3.work,-1);
        if(d3.stop)return;
#ifdef CZ_D3_PROFILE
        u64 start=cz_time_us();
#endif
        bool gas=d3.skin==2 && d3.steam && d3.gas[0]>0 && d3.gas[1]>0 && d3_flow();
#ifdef CZ_D3_PROFILE
        d3.cost[0]=(u32)(cz_time_us()-start);
#endif
        cz_sem_wait(&d3.ready,-1);
#ifdef CZ_D3_PROFILE
        start=cz_time_us();
#endif
        d3.uniforms[40]=gas?1:0;
        d3.ok=d3.uploaded && tgl_filter_draw(d3.room,d3.gpu,d3.texture,gas?d3.gas[d3.read]:d3.texture,0,
                              d3.uniforms,41,d3.time,d3.light,LIGHT_W,ROOM_H);
        if(d3.skin==2 && !gas)CZ_LOGI("zclaw","D3 steam unavailable");
#ifdef CZ_D3_PROFILE
        d3.cost[1]=(u32)(cz_time_us()-start);
#endif
        cz_sem_post(&d3.done);
    }
}

typedef struct {
    const u16 *dst,*lines;
    int count,retain,lo,hi;
    float pulse;
} d3_frame_t;

/* The V3D calls stay on core 0. Start CPU units on the workers before
 * yielding to the submitter. Even a short polling pass can now overlap
 * useful work. No buffers are written by both sides. */
static void d3_parallel(d3_frame_t *job,void (*unit)(void *,int))
{
    cz_pool_spec_t spec={.unit=unit,.ctx=job,.n=D3_STRIPS,.quiet=true};
    if(cz_pool_run(&spec))for(int i=0;i<D3_STRIPS;i++)unit(job,i);
}

/* The image and each pair of receivers have separate output ranges.
 * Preserve the wire summation order within a receiver. */
static void d3_prepare(void *opaque,int unit)
{
    d3_frame_t *job=opaque;
    if(!unit){
        const u16 *dst=job->dst;
        int retain=job->retain;
        for(int y=0;y<ROOM_H;y++)for(int x=0;x<ROOM_W;x++){
            int i=y*ROOM_W+x;
            d3.wide[i]=0;
            const u16 *a=dst+2*y*D3_W+2*x;
            if(!retain && !(a[0]|a[1]|a[D3_W]|a[D3_W+1])){
                d3.trail[i]=0xff000000u;
                d3.near[i]=0;
                continue;
            }
            if(x<job->lo)job->lo=x;
            if(x>job->hi)job->hi=x;
            u32 prev=d3.trail[i];
            unsigned r=(prev&255)*retain>>8,g=((prev>>8)&255)*retain>>8,b=((prev>>16)&255)*retain>>8;
            for(int k=0;k<4;k++){
                unsigned c=a[(k>>1)*D3_W+(k&1)];
                unsigned rr=(c>>11)<<3,gg=((c>>5)&63)<<2,bb=(c&31)<<3;
                if(rr>r)r=rr;
                if(gg>g)g=gg;
                if(bb>b)b=bb;
            }
            d3.trail[i]=r|(g<<8)|(b<<16)|0xff000000u;
            d3.near[i]=(r*r>>8)|((g*g>>8)<<8)|((b*b>>8)<<16);
        }
        return;
    }
    int pair=unit-1;
    float scale=d3.scale;
    const u16 *lines=job->lines;
    float *u=d3.uniforms;
    memset(u+28+pair*6,0,6*sizeof(float));
    for(int j=2*pair;j<2*pair+2;j++){
        const u16 *q=lines+4*d3.sources[j];
        d3_point a=d3.points[q[0]],b=d3.points[q[1]];
        float dx=b.x-a.x,dy=a.y-b.y,dz=(b.z-a.z)*scale;
        float *wire=u+6*j;
        wire[0]=a.x-206+.5f*dx;
        wire[1]=54-a.y+.5f*dy;
        wire[2]=a.z*scale+.5f*dz;
        wire[3]=dx;wire[4]=dy;wire[5]=dz;
        u[24+j]=sqrtf(dx*dx+dy*dy+dz*dz);
    }
    d3_radiance(u+28,lines,job->count,scale,pair);
    for(int k=28+pair*6;k<34+pair*6;k++)u[k]*=1+job->pulse;
}

static void d3_halo(void *opaque,int unit)
{
    d3_frame_t *job=opaque;
    int lo=job->lo>D3_MARGIN?job->lo-D3_MARGIN:0;
    int hi=job->hi+D3_MARGIN+1<ROOM_W?job->hi+D3_MARGIN+1:ROOM_W;
    int left=lo+(hi-lo)*unit/D3_STRIPS,right=lo+(hi-lo)*(unit+1)/D3_STRIPS;
    /* A private halo of 1+3+3 columns on either side removes all
     * cross-worker dependencies. Only the interior is published. */
    int start=left>lo+D3_MARGIN?left-D3_MARGIN:lo;
    int end=right+D3_MARGIN<hi?right+D3_MARGIN:hi;
    int width=end-start;
    u32 strip[D3_PITCH*ROOM_H];
    u32 *tmp=d3.scratch+unit*D3_PITCH*ROOM_H;
    d3_blur(d3.near+start,strip,tmp,1,width,ROOM_W);
    for(int y=0;y<ROOM_H;y++)
        memcpy(d3.wide+y*ROOM_W+left,strip+y*D3_PITCH+left-start,(right-left)*sizeof(u32));
    d3_blur(strip,strip,tmp,3,width,D3_PITCH);
    d3_blur(strip,strip,tmp,3,width,D3_PITCH);
    unsigned power=(unsigned)(185+100*job->pulse)*240;
    for(int y=0;y<ROOM_H;y++)for(int x=left;x<right;x++){
        int i=y*ROOM_W+x;
        unsigned narrow=d3.wide[i],wide=strip[y*D3_PITCH+x-start];
        if(!(narrow|wide))continue;
        unsigned energy=(wide&255)+((wide>>8)&255)+(wide>>16);
        unsigned gain=power/(240+energy);
        unsigned gr=((narrow&255)*gain+(wide&255)*(gain>>1))>>8;
        unsigned gg=(((narrow>>8)&255)*gain+((wide>>8)&255)*(gain>>1))>>8;
        unsigned gb=((narrow>>16)*gain+(wide>>16)*(gain>>1))>>8;
        /* 10 bits each, with a flag for the tone curve even at zero gain. */
        d3.wide[i]=0x80000000u|gr|(gg<<10)|(gb<<20);
    }
}

/* 10:11:10 lanes hold RGB565 times the interpolation weight sum of 32. */
static inline u32 d3_expand(u32 c)
{
    return ((c&0xf800)<<10)|((c&0x07e0)<<5)|(c&31);
}

/* Read-only lighting and halos, independent whole output rows. */
enum { D3_BANDS=12 };
static void d3_compose(void *opaque,int band)
{
    u16 *dst=opaque;
    int first=D3_H*band/D3_BANDS,end=D3_H*(band+1)/D3_BANDS;
    for(int y=first;y<end;y++){
        u32 row[LIGHT_W+2];
        const u16 *in=d3.light+(y>>1)*LIGHT_W;
        int dy=y==0||y==D3_H-1?0:((y&1)?LIGHT_W:-LIGHT_W);
        for(int j=0;j<LIGHT_W;j++)
            row[j+1]=3*d3_expand(in[j])+d3_expand(in[j+dy]);
        row[0]=row[1];row[LIGHT_W+1]=row[LIGHT_W];
        for(int x=0;x<D3_W;x++){
            u16 *pixel=dst+y*D3_W+x;
            int pos=(y>>1)*ROOM_W+(x>>1);
            int col=1+(x<96?x>>2:(x>>1)-24);
            int dx=x<96?((x&2)?1:-1):((x&1)?1:-1);
            unsigned w=x<96?((x&1)==((x>>1)&1)?3:1):2;
            unsigned sum=row[col]*(8-w)+row[col+dx]*w+d3_expand(0x0821)*16;
            unsigned c=((sum>>15)&0xf800)|((sum>>10)&0x7e0)|((sum>>5)&31);
            unsigned face=*pixel,base=face?face:c;
            unsigned glow=d3.wide[pos];
            if(!glow){*pixel=(u16)base;continue;}
            unsigned r=(base>>11)<<3,g=((base>>5)&63)<<2,bv=(base&31)<<3;
            unsigned peak=face?(r>g?(r>bv?r:bv):(g>bv?g:bv)):0;
            *pixel=cz_v3d_565_of8(d3_channel(r,peak,glow&1023),
                    d3_channel(g,peak,(glow>>10)&1023),d3_channel(bv,peak,(glow>>20)&1023));
        }
    }
}

static void d3_illuminate(u16 *dst,const u16 *lines,int count,bool changed,float t,
                          float scale,int state,float age,float yaw)
{
    if(d3.disabled || !count)return;
    if(!d3_room_open())goto fail;
    if(d3.skin==2 && !d3.steam){
        d3.steam=d3_shader("/sd/zclaw/steam.glsl");
        if(!d3.steam)goto fail;
        for(int i=0;i<2;i++){
            d3.gas[i]=cz_v3d_target_create(96,32);
            if(d3.gas[i]<=0)goto fail;
        }
    }
    if(changed || !d3.lit){
        d3_emitters(lines,count);
        d3.changed=d3.lit && t>d3.previous && t-d3.previous<.8f?t:t-2;
        d3.lit=true;
    }
    float elapsed=fmaxf(0,t-d3.previous);
    d3.previous=t;
    float pulse=fmaxf(0,1-(t-d3.changed)*1.24f);
    if(state==2)pulse=fmaxf(pulse,fmaxf(0,1-fabsf(age-1.1f)*3));
    int retain=(int)(pulse>0 && elapsed>0?255*expf(-elapsed*9):0);
    /* Submit flow before building the emissive texture. The QPU reads
     * only the previous flow target here. Always release ready, even on
     * upload failure, so teardown can never strand the worker. */
    d3.time=t;d3.yaw=yaw;d3.scale=scale;
    cz_sem_post(&d3.work);

    d3_frame_t job={.dst=dst,.lines=lines,.count=count,.retain=retain,.pulse=pulse,
                    .lo=ROOM_W/2,.hi=ROOM_W/2};
    d3_parallel(&job,d3_prepare);
    d3.uploaded=!cz_v3d_tex_write(d3.texture,0,0,0,ROOM_W,ROOM_H,d3.trail,ROOM_W);
    cz_sem_post(&d3.ready);
#ifdef CZ_D3_PROFILE
    u64 before=cz_time_us();
#endif
    d3_parallel(&job,d3_halo);
#ifdef CZ_D3_PROFILE
    u64 wait=cz_time_us();
    d3.cost[2]=(u32)(wait-before);
#endif
    cz_sem_wait(&d3.done,-1);
#ifdef CZ_D3_PROFILE
    u64 compose=cz_time_us();
    d3.cost[3]=(u32)(compose-wait);
#endif
    if(!d3.ok)goto fail;
    cz_pool_spec_t blend={.unit=d3_compose,.ctx=dst,.n=D3_BANDS};
    if(cz_pool_run(&blend)){
        for(int i=0;i<D3_BANDS;i++)d3_compose(dst,i);
    }
#ifdef CZ_D3_PROFILE
    d3.cost[4]=(u32)(cz_time_us()-compose);
#endif
    return;
fail:
    CZ_LOGI("zclaw","D3 lighting unavailable");
    d3.disabled=true;
}
