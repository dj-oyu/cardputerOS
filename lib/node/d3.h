/* D3: the same orthographic, flat-colour triangle stream drives the V3D
 * and the emulator's LCD preview. Owned under view.c's sketch lock. */
#include <cz/gl.h>
#include <cz/pool.h>
#include <cz/v3d_tex.h>
#include <math.h>

enum { D3_W=304, D3_H=108 };
typedef struct { float x,y,z; } d3_point;
static struct {
    cz_gl_ctx_t *gl;
    u16 *data, *z, *face;
    d3_point ink[13];
    d3_point *points;
    u8 *front;
    int skin;
    bool gpu;
    tgl_filter_t *room;
    tgl_filter_t *steam;
    int gas[2],read,tick;
    bool valid,stop,ok,uploaded;
    cz_thread_t *worker;
    cz_sem_t work,ready,done;
    float uniforms[41],time,yaw,scale;
    u16 *light;
    u32 *trail, *near, *wide, *scratch;
    int texture;
    float changed,previous;
    bool lit,disabled;
    u16 sources[4];
#ifdef CZ_D3_PROFILE
    u32 cost[5];
#endif
} d3;

static void d3_close(void)
{
    if(d3.worker){
        d3.stop=true;
        cz_sem_post(&d3.work);
        cz_thread_join(d3.worker);
    }
    for(int i=0;i<2;i++)if(d3.gas[i]>0)cz_v3d_tex_free(d3.gas[i]);
    tgl_filter_close(d3.steam);
    tgl_filter_close(d3.room);
    if(d3.texture>0)cz_v3d_tex_free(d3.texture);
    if(d3.light)cz_dma_free(d3.light);
    cz_free(d3.trail);
    if(d3.face)cz_dma_free(d3.face);
    cz_gl_destroy(d3.gl);
    cz_free(d3.data);
    cz_free(d3.points);
    cz_free(d3.front);
    cz_free(d3.z);
    memset(&d3,0,sizeof(d3));
}

static bool d3_load(int skin)
{
    if (d3.data && d3.skin==skin) return true;
    char path[]="/sd/layers/d3-0.mesh";
    path[14]=(char)('0'+skin);
    char *bytes=NULL;
    size_t len=0;
    if (cz_read_file(path,&bytes,&len)) return false;
    u16 *p=(u16 *)bytes;
    if (len<64 || p[0]!=0xd302 || !p[1] || p[1]>4096 || !p[2] || p[2]>4096 ||
        p[3]>4096 || p[4]!=(skin==1?6:0) || p[5]>6144 ||
        len!=2u*(32+4*p[1]+3*p[2]+4*p[3]+p[4]+4*p[5])) goto fail;
    const u16 *q=p+32+4*p[1];
    for(int i=0;i<p[2];i++,q+=3)
        if((q[0]&4095)>=p[1] || (q[0]>>12)>13 || q[1]>=p[1] || q[2]>=p[1]) goto fail;
    for(int i=0;i<p[3];i++,q+=4)
        if(q[0]>=p[1] || q[1]>=p[1] || q[2]>2048 || q[3]>=13) goto fail;
    for(int i=0;i<p[4];i++) if(*q++>=p[1]) goto fail;
    for(int i=0;i<p[5];i++,q+=4)
        if(q[0]>=p[1] || q[1]>=p[1] || q[2]>=p[2] || q[3]>=p[2]) goto fail;
    if(!d3.points){
        d3.gpu=cz_v3d_init()==0;
        if(d3.gpu){
            /* Only the GL accessor provisions the shared V3D buffer
             * before the first submission on a cold boot. */
            if(!cz_v3d_gl_vertex_buffer(NULL))goto fail;
            d3.face=cz_dma_alloc(D3_W*D3_H*sizeof(u16),64);
            if(!d3.face)goto fail;
        }else{
            d3.gl=cz_gl_create_recorder(D3_W,D3_H);
            d3.z=cz_malloc(D3_W*D3_H*sizeof(u16));
            if(!d3.gl || !d3.z)goto fail;
        }
        d3.points=cz_malloc(4096*sizeof(d3_point));
        d3.front=cz_malloc(4096);
        if(!d3.points || !d3.front)goto fail;
    }
    cz_free(d3.data);
    d3.data=p;
    for(int i=0;i<13;i++){
        const u16 *color=p+6+2*i;
        d3.ink[i]=(d3_point){color[1]/255.f,(color[0]>>8)/255.f,(color[0]&255)/255.f};
    }
    d3.valid=false;
    d3.skin=skin;
    return true;
fail:
    cz_free(bytes);
    return false;
}

/* QEMU only. Sample the recorded D3 vertices at LCD pixel centres. Unlike
 * the generic wire preview we need hidden lines removed, including the ears.
 * The vertex positions here are already in LCD coordinates, +Z toward us. */
static void d3_preview(const cz_gl_frame_info_t *f,u16 *dst)
{
    memset(d3.z,0,D3_W*D3_H*sizeof(u16));
    for(int i=0;i<D3_W*D3_H;i++)dst[i]=0;
    for(u32 i=0;i+2<f->num_verts;i+=3){
        const cz_v3d_gl_vertex_t *a=f->verts+i,*b=a+1,*c=a+2;
        float x=b->x-a->x,y=b->y-a->y,u=c->x-a->x,v=c->y-a->y,det=x*v-y*u;
        if(fabsf(det)<.00001f)continue;
        int l=(int)fminf(a->x,fminf(b->x,c->x)),r=(int)fmaxf(a->x,fmaxf(b->x,c->x));
        int t=(int)fminf(a->y,fminf(b->y,c->y)),h=(int)fmaxf(a->y,fmaxf(b->y,c->y));
        u16 color=cz_v3d_565(a->r,a->g,a->b);
        float inv=1/det;
        for(int j=t<0?0:t;j<=h && j<D3_H;j++){
            float dy=j+.5f-a->y;
            for(int k=l<0?0:l;k<=r && k<D3_W;k++){
                float dx=k+.5f-a->x,m=(dx*v-dy*u)*inv,n=(dy*x-dx*y)*inv;
                if(m<0 || n<0 || m+n>1)continue;
                int p=j*D3_W+k;
                int z=(int)(32768+4096*(a->z+m*(b->z-a->z)+n*(c->z-a->z)));
                if(z>=d3.z[p]){d3.z[p]=(u16)z;dst[p]=color;}
            }
        }
    }
}

/* The rig already projects every shared point. Emit the V3D screen
 * format once, with the same centre-relative truncation as the GL VS.
 * A NULL stream records triangles for the QEMU reference instead. */
typedef struct { cz_v3d_nv_vertex_t *next; } d3_stream;

static inline cz_v3d_nv_vertex_t d3_vertex(d3_point v,d3_point rgb)
{
    int x=(int)((v.x*(2.f/D3_W)-1)*(D3_W*8))+D3_W*8;
    int y=(int)((v.y*(2.f/D3_H)-1)*(D3_H*8))+D3_H*8;
    return (cz_v3d_nv_vertex_t){(i16)x,(i16)y,.5f-v.z*.0625f,1,rgb.x,rgb.y,rgb.z};
}

static inline void d3_triangle(d3_stream *s,d3_point a,d3_point b,d3_point c,int ink)
{
    d3_point rgb=d3.ink[ink];
    if(s->next){
        s->next[0]=d3_vertex(a,rgb);
        s->next[1]=d3_vertex(b,rgb);
        s->next[2]=d3_vertex(c,rgb);
        s->next+=3;
    }else{
        glColor3f(rgb.x,rgb.y,rgb.z);
        cz_gl_vertex(d3.gl,a.x,a.y,a.z);
        cz_gl_vertex(d3.gl,b.x,b.y,b.z);
        cz_gl_vertex(d3.gl,c.x,c.y,c.z);
    }
}

static void d3_wire(d3_stream *stream,d3_point a,d3_point b,float r,int ink)
{
    float dx=b.x-a.x,dy=b.y-a.y,len=sqrtf(dx*dx+dy*dy);
    if(len<.05f){dx=1;dy=0;len=1;}
    float x=r*dx/len,y=r*dy/len;
    a.x-=x*.62f;a.y-=y*.62f;b.x+=x*.62f;b.y+=y*.62f;
    float bias=d3.skin==2?.007f:.022f;
    a.z+=bias;b.z+=bias;
    d3_point l={a.x-y,a.y+x,a.z},m={b.x-y,b.y+x,b.z};
    d3_point n={a.x+y,a.y-x,a.z},o={b.x+y,b.y-x,b.z};
    d3_triangle(stream,l,m,n,ink);
    d3_triangle(stream,n,m,o,ink);
}

enum { D3_PARTS=8 };
typedef struct {
    cz_v3d_nv_vertex_t *base;
    const u16 *faces,*wires;
    float scale;
} d3_mesh_job;

static void d3_mesh_unit(void *opaque,int part)
{
    const d3_mesh_job *job=opaque;
    int parts=job->base?D3_PARTS:1;
    int nf=d3.data[2],nw=d3.data[3];
    int first=nf*part/parts,end=nf*(part+1)/parts;
    d3_stream stream={job->base?job->base+3*first:NULL};
    const u16 *q=job->faces+3*first;
    for(int i=first;i<end;i++,q+=3){
        int color=q[0]>>12;
        d3_point a=d3.points[q[0]&4095],b=d3.points[q[1]],c=d3.points[q[2]];
        d3.front[i]=(b.x-a.x)*(c.y-a.y)>(c.x-a.x)*(b.y-a.y);
        d3_triangle(&stream,a,b,c,color?color-1:6);
    }
    first=nw*part/parts;
    end=nw*(part+1)/parts;
    if(job->base)stream.next=job->base+3*nf+6*first;
    q=job->wires+4*first;
    for(int i=first;i<end;i++,q+=4){
        float r=q[2]*(job->scale/4096.f);
        d3_wire(&stream,d3.points[q[0]],d3.points[q[1]],fmaxf(r,.51f),q[3]);
    }
}

static void d3_stars(d3_stream *stream,const u16 *s,int state,float age)
{
    float head=age*5;
    for(int i=0;i<6;i++){
        d3_point a=d3.points[s[i]];
        if(state==2 && i<5 && head>i){
            d3_point b=d3.points[s[i+1]];
            float f=fminf(1,head-i);
            b.x=a.x+f*(b.x-a.x);b.y=a.y+f*(b.y-a.y);b.z=a.z+f*(b.z-a.z);
            d3_wire(stream,a,b,.55f,4);
        }
        float d=state==1?fmodf(age/.3f+9-i,6)-3:head-i;
        float flash=state?fmaxf(0,1-1.55f*fabsf(d)):0;
        if(state==2)flash=fmaxf(flash,1-fabsf(head-5.6f));
        a.z+=.025f;
        d3_wire(stream,a,a,.94f+flash,flash>.3f?9:4);
        if(flash>.3f){
            d3_point b=a,c=a;
            b.y-=3*flash;c.y+=3*flash;
            d3_wire(stream,b,c,.56f,9);
        }
    }
}

/* Five-slot Geneva. Star and snail were exported at t=.44. */
static float d3_geneva(float phase)
{
    const float pi=3.14159265f,step=2*pi/5;
    float drive=phase*2+.2f,cycle=floorf((drive+pi)/(2*pi)),a=drive-cycle*2*pi;
    float r=sinf(step*.5f);
    return pi*.5f-cycle*step-(fabsf(a)<(pi-step)*.5f?
        atan2f(r*sinf(a),1-r*cosf(a)):(a>0?step:-step)*.5f);
}

#include "d3_room.h"

static bool d3_draw(u16 *pixels,int skin,float t,float yaw,int state,float age)
{
#ifdef CZ_D3_PROFILE
    static u32 sample;
    if(skin==2){
        t=sample++/30.f;
        yaw=.48f*sinf(t*1.32f);
    }
    u64 begin=cz_time_us();
#endif
    bool changed=!d3.data || d3.skin!=skin;
    if(!d3_load(skin))return false;
    const u16 *p=d3.data,*q=p+32;
    float scale=skin==2?30:skin==9?35:skin==5?37:38;
    float cs=cosf(yaw),sn=sinf(yaw),pitch=.04f*cosf(2*t),cy=54+1.2f*sinf(2*t);
    float twitch[3]={0};
    for(int i=1;i<=2;i++){
        float a=fmaxf(0,cosf(4*t+(i==1?-1.6f:1.6f)));
        a*=a;a*=a;a*=a;twitch[i]=.14f*a*a;
    }
    float blink=fmaxf(0,1-8*fabsf(fmodf(t,3.17f)-1.32f));
    float turn[5]={0},snr[5]={0},csr[5]={0};
    if(skin==2){
        float phase=t*3.35f-.51f*sinf(t*3.35f),rest=.44f*3.35f-.51f*sinf(.44f*3.35f);
        turn[0]=1.73f*sinf(22.619467f*t);
        turn[1]=1.80327f*cosf(t*3.35f);
        turn[2]=d3_geneva(phase)-d3_geneva(rest);
        turn[3]=-2*(phase-rest);
        turn[4]=3*(phase-rest);
        for(int k=0;k<5;k++){snr[k]=sinf(turn[k]);csr[k]=cosf(turn[k]);}
    }
    for(int i=0;i<p[1];i++,q+=4){
        float x=(short)q[0]/8192.f,y=(short)q[1]/8192.f,z=(short)q[2]/8192.f;
        if(q[3]==1||q[3]==2){
            float a=twitch[q[3]],s=q[3]==1?-1:1;
            y-=a*(s*x-.64f);x+=s*a*(y-.52f);
        }
        if(q[3]==3 && skin!=0){
            float center=skin==1?-.015f:skin==5?.048f:.083f;
            y+=(center-y)*blink;
        }else if(q[3]>=4 && q[3]<=8){
            static const float px[]={-.452f,0,-1.138f,1.138f,1.138f};
            static const float py[]={.154f,.73f,-.205f,-.089f,.266f};
            int k=q[3]-4;
            float u=x-px[k],v=y-py[k];
            float dx=u*(csr[k]-1)-v*snr[k];
            x+=dx;y+=u*snr[k]+v*(csr[k]-1);
            if(k>=2)z+=(k==2?.405f:-.405f)*dx;
        }
        float h=z+y*pitch;
        d3.points[i]=(d3_point){206+scale*(cs*x+sn*h),cy-scale*(y-pitch*z),cs*h-sn*x};
    }
    const u16 *wires=q+3*p[2];
    bool direct=d3.gpu;
    u32 capacity=0;
    cz_v3d_nv_vertex_t *base=direct?cz_v3d_vertex_buffer(&capacity):NULL;
    /* Up to five links and twelve star strokes. Reserve before workers
     * write their disjoint ranges, including the worst silhouette. */
    if(direct && (!base || 3u*p[2]+6u*(p[3]+p[5]+17u)>capacity))return false;
    if(!direct){
        cz_gl_begin_frame(d3.gl);
        glDisable(GL_CULL_FACE);glEnable(GL_DEPTH_TEST);
        glMatrixMode(GL_PROJECTION);glLoadIdentity();glOrtho(0,D3_W,D3_H,0,-8,8);
        glMatrixMode(GL_MODELVIEW);glLoadIdentity();
        glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        glBegin(GL_TRIANGLES);
    }
    d3_mesh_job mesh={base,q,wires,scale};
    if(direct){
        cz_pool_spec_t spec={.unit=d3_mesh_unit,.ctx=&mesh,.n=D3_PARTS};
        if(cz_pool_run(&spec))return false;
    }else d3_mesh_unit(&mesh,0);
    d3_stream stream={base?base+3*p[2]+6*p[3]:NULL};
    q=wires+4*p[3];
    if(p[4])d3_stars(&stream,q,state,age);
    q+=p[4];
    for(int i=0;i<p[5];i++,q+=4)
        if(d3.front[q[2]]!=d3.front[q[3]])
            d3_wire(&stream,d3.points[q[0]],d3.points[q[1]],.61f,skin==0||skin==9?4:0);
    if(direct){
        cz_v3d_frame_t frame={.verts=base,.count=(u32)(stream.next-base),
            .mode=CZ_V3D_PRIM_TRIANGLES,.w=D3_W,.h=D3_H,.out_rgb565=d3.face,
            .depth_test=true,.store_ms=true};
        if(cz_v3d_submit_frame(&frame,NULL)<0)return false;
        memcpy(pixels,d3.face,D3_W*D3_H*sizeof(u16));
    }else{
        glEnd();
        if(cz_gl_end_frame(d3.gl,NULL)<0)return false;
        cz_gl_frame_info_t f;
        cz_gl_frame_info(d3.gl,&f);
        if(f.dropped||!f.num_verts)return false;
        d3_preview(&f,pixels);
    }
#ifdef CZ_D3_PROFILE
    u64 model=cz_time_us();
#endif
    d3_illuminate(pixels,wires,p[3],changed,t,scale,state,age,yaw);
#ifdef CZ_D3_PROFILE
    if(skin==2 && sample<=210){
        u64 end=cz_time_us();
        CZ_LOGI("d3bench","%u %u %u %u %u %u %u %u",sample,(u32)(model-begin),
                d3.cost[0],d3.cost[1],d3.cost[2],d3.cost[3],d3.cost[4],(u32)(end-begin));
    }
#endif
    return true;
}
