/* avatar_cat: the same orthographic, flat-colour triangle stream drives the V3D
 * and the emulator's LCD preview. Owned under view.c's sketch lock. */
#include <cz/gl.h>
#include <cz/smp.h>
#include <cz/v3d_tex.h>
#include <math.h>

enum { AVATAR_CAT_W=304, AVATAR_CAT_H=108 };
typedef struct { float x,y,z; } avatar_cat_point;
static struct {
    cz_gl_ctx_t *gl;
    u16 *data, *z, *face;
    avatar_cat_point ink[13];
    avatar_cat_point *points;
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
#ifdef CZ_AVATAR_CAT_PROFILE
    u32 cost[5];
#endif
} avatar_cat;

static void avatar_cat_close(void)
{
    if(avatar_cat.worker){
        avatar_cat.stop=true;
        cz_sem_post(&avatar_cat.work);
        cz_thread_join(avatar_cat.worker);
    }
    for(int i=0;i<2;i++)if(avatar_cat.gas[i]>0)cz_v3d_tex_free(avatar_cat.gas[i]);
    tgl_filter_close(avatar_cat.steam);
    tgl_filter_close(avatar_cat.room);
    if(avatar_cat.texture>0)cz_v3d_tex_free(avatar_cat.texture);
    if(avatar_cat.light)cz_dma_free(avatar_cat.light);
    cz_free(avatar_cat.trail);
    if(avatar_cat.face)cz_dma_free(avatar_cat.face);
    cz_gl_destroy(avatar_cat.gl);
    cz_free(avatar_cat.data);
    cz_free(avatar_cat.points);
    cz_free(avatar_cat.front);
    cz_free(avatar_cat.z);
    memset(&avatar_cat,0,sizeof(avatar_cat));
}

static bool avatar_cat_load(int skin)
{
    if (avatar_cat.data && avatar_cat.skin==skin) return true;
    char path[]="/sd/layers/avatar_cat-0.mesh";
    path[sizeof("/sd/layers/avatar_cat-")-1]=(char)('0'+skin);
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
    if(!avatar_cat.points){
        avatar_cat.gpu=cz_v3d_init()==0;
        if(avatar_cat.gpu){
            /* Only the GL accessor provisions the shared V3D buffer
             * before the first submission on a cold boot. */
            if(!cz_v3d_gl_vertex_buffer(NULL))goto fail;
#if !defined(CZ_AVATAR_CAT_GL) || defined(CAT_MEASURE)
            avatar_cat.face=cz_dma_alloc(AVATAR_CAT_W*AVATAR_CAT_H*sizeof(u16),64);
            if(!avatar_cat.face)goto fail;
#endif
        }else{
            avatar_cat.gl=cz_gl_create_recorder(AVATAR_CAT_W,AVATAR_CAT_H);
            avatar_cat.z=cz_malloc(AVATAR_CAT_W*AVATAR_CAT_H*sizeof(u16));
            if(!avatar_cat.gl || !avatar_cat.z)goto fail;
        }
        avatar_cat.points=cz_malloc(4096*sizeof(avatar_cat_point));
        avatar_cat.front=cz_malloc(4096);
        if(!avatar_cat.points || !avatar_cat.front)goto fail;
    }
    cz_free(avatar_cat.data);
    avatar_cat.data=p;
    for(int i=0;i<13;i++){
        const u16 *color=p+6+2*i;
        avatar_cat.ink[i]=(avatar_cat_point){color[1]/255.f,(color[0]>>8)/255.f,(color[0]&255)/255.f};
    }
    avatar_cat.valid=false;
    avatar_cat.skin=skin;
    return true;
fail:
    cz_free(bytes);
    return false;
}

/* QEMU only. Sample the recorded avatar_cat vertices at LCD pixel centres. Unlike
 * the generic wire preview we need hidden lines removed, including the ears.
 * The vertex positions here are already in LCD coordinates, +Z toward us. */
static void avatar_cat_preview(const cz_gl_frame_info_t *f,u16 *dst)
{
    memset(avatar_cat.z,0,AVATAR_CAT_W*AVATAR_CAT_H*sizeof(u16));
    for(int i=0;i<AVATAR_CAT_W*AVATAR_CAT_H;i++)dst[i]=0;
    for(u32 i=0;i+2<f->num_verts;i+=3){
        const cz_v3d_gl_vertex_t *a=f->verts+i,*b=a+1,*c=a+2;
        float x=b->x-a->x,y=b->y-a->y,u=c->x-a->x,v=c->y-a->y,det=x*v-y*u;
        if(fabsf(det)<.00001f)continue;
        int l=(int)fminf(a->x,fminf(b->x,c->x)),r=(int)fmaxf(a->x,fmaxf(b->x,c->x));
        int t=(int)fminf(a->y,fminf(b->y,c->y)),h=(int)fmaxf(a->y,fmaxf(b->y,c->y));
        u16 color=cz_v3d_565(a->r,a->g,a->b);
        float inv=1/det;
        for(int j=t<0?0:t;j<=h && j<AVATAR_CAT_H;j++){
            float dy=j+.5f-a->y;
            for(int k=l<0?0:l;k<=r && k<AVATAR_CAT_W;k++){
                float dx=k+.5f-a->x,m=(dx*v-dy*u)*inv,n=(dy*x-dx*y)*inv;
                if(m<0 || n<0 || m+n>1)continue;
                int p=j*AVATAR_CAT_W+k;
                int z=(int)(32768+4096*(a->z+m*(b->z-a->z)+n*(c->z-a->z)));
                if(z>=avatar_cat.z[p]){avatar_cat.z[p]=(u16)z;dst[p]=color;}
            }
        }
    }
}

/* The rig already projects every shared point. Emit the V3D screen
 * format once, with the same centre-relative truncation as the GL VS.
 * A NULL stream records triangles for the QEMU reference instead. */
#include "avatar_cat_gl.h"
typedef struct { cz_v3d_nv_vertex_t *next; cat_vertex *mapped; } avatar_cat_stream;

static inline cz_v3d_nv_vertex_t avatar_cat_vertex(avatar_cat_point v,avatar_cat_point rgb)
{
    int x=(int)((v.x*(2.f/AVATAR_CAT_W)-1)*(AVATAR_CAT_W*8))+AVATAR_CAT_W*8;
    int y=(int)((v.y*(2.f/AVATAR_CAT_H)-1)*(AVATAR_CAT_H*8))+AVATAR_CAT_H*8;
    return (cz_v3d_nv_vertex_t){(i16)x,(i16)y,.5f-v.z*.0625f,1,rgb.x,rgb.y,rgb.z};
}

static inline void avatar_cat_triangle(avatar_cat_stream *s,avatar_cat_point a,avatar_cat_point b,avatar_cat_point c,int ink)
{
    avatar_cat_point rgb=avatar_cat.ink[ink];
    if(s->mapped){
        s->mapped[0]=(cat_vertex){.pos=a,.rgb=rgb};
        s->mapped[1]=(cat_vertex){.pos=b,.rgb=rgb};
        s->mapped[2]=(cat_vertex){.pos=c,.rgb=rgb};
        s->mapped+=3;
    }else if(s->next){
        s->next[0]=avatar_cat_vertex(a,rgb);
        s->next[1]=avatar_cat_vertex(b,rgb);
        s->next[2]=avatar_cat_vertex(c,rgb);
        s->next+=3;
    }else{
        glColor3f(rgb.x,rgb.y,rgb.z);
        cz_gl_vertex(avatar_cat.gl,a.x,a.y,a.z);
        cz_gl_vertex(avatar_cat.gl,b.x,b.y,b.z);
        cz_gl_vertex(avatar_cat.gl,c.x,c.y,c.z);
    }
}

static void avatar_cat_wire(avatar_cat_stream *stream,avatar_cat_point a,avatar_cat_point b,float r,int ink)
{
    float dx=b.x-a.x,dy=b.y-a.y,len=sqrtf(dx*dx+dy*dy);
    if(len<.05f){dx=1;dy=0;len=1;}
    float x=r*dx/len,y=r*dy/len;
    a.x-=x*.62f;a.y-=y*.62f;b.x+=x*.62f;b.y+=y*.62f;
    float bias=avatar_cat.skin==2?.007f:.022f;
    a.z+=bias;b.z+=bias;
    avatar_cat_point l={a.x-y,a.y+x,a.z},m={b.x-y,b.y+x,b.z};
    avatar_cat_point n={a.x+y,a.y-x,a.z},o={b.x+y,b.y-x,b.z};
    avatar_cat_triangle(stream,l,m,n,ink);
    avatar_cat_triangle(stream,n,m,o,ink);
}

enum { AVATAR_CAT_PARTS=8 };
typedef struct {
    cz_v3d_nv_vertex_t *base;
    const u16 *faces,*wires;
    float scale;
    cat_vertex *mapped;
} avatar_cat_mesh_job;

static void avatar_cat_mesh_unit(void *opaque,int part,int core)
{
    const avatar_cat_mesh_job *job=opaque;
    int parts=(job->base || job->mapped)?AVATAR_CAT_PARTS:1;
    int nf=avatar_cat.data[2],nw=avatar_cat.data[3];
    int first=nf*part/parts,end=nf*(part+1)/parts;
    avatar_cat_stream stream={job->base?job->base+3*first:NULL,
                              job->mapped?job->mapped+3*first:NULL};
    const u16 *q=job->faces+3*first;
    for(int i=first;i<end;i++,q+=3){
        int color=q[0]>>12;
        avatar_cat_point a=avatar_cat.points[q[0]&4095],b=avatar_cat.points[q[1]],c=avatar_cat.points[q[2]];
        avatar_cat.front[i]=(b.x-a.x)*(c.y-a.y)>(c.x-a.x)*(b.y-a.y);
        avatar_cat_triangle(&stream,a,b,c,color?color-1:6);
    }
    first=nw*part/parts;
    end=nw*(part+1)/parts;
    if(job->mapped)stream.mapped=job->mapped+3*nf+6*first;
    if(job->base)stream.next=job->base+3*nf+6*first;
    q=job->wires+4*first;
    for(int i=first;i<end;i++,q+=4){
        float r=q[2]*(job->scale/4096.f);
        avatar_cat_wire(&stream,avatar_cat.points[q[0]],avatar_cat.points[q[1]],fmaxf(r,.51f),q[3]);
    }
}

static void avatar_cat_stars(avatar_cat_stream *stream,const u16 *s,int state,float age)
{
    float head=age*5;
    for(int i=0;i<6;i++){
        avatar_cat_point a=avatar_cat.points[s[i]];
        if(state==2 && i<5 && head>i){
            avatar_cat_point b=avatar_cat.points[s[i+1]];
            float f=fminf(1,head-i);
            b.x=a.x+f*(b.x-a.x);b.y=a.y+f*(b.y-a.y);b.z=a.z+f*(b.z-a.z);
            avatar_cat_wire(stream,a,b,.55f,4);
        }
        float d=state==1?fmodf(age/.3f+9-i,6)-3:head-i;
        float flash=state?fmaxf(0,1-1.55f*fabsf(d)):0;
        if(state==2)flash=fmaxf(flash,1-fabsf(head-5.6f));
        a.z+=.025f;
        avatar_cat_wire(stream,a,a,.94f+flash,flash>.3f?9:4);
        if(flash>.3f){
            avatar_cat_point b=a,c=a;
            b.y-=3*flash;c.y+=3*flash;
            avatar_cat_wire(stream,b,c,.56f,9);
        }
    }
}

/* Five-slot Geneva. Star and snail were exported at t=.44. */
static float avatar_cat_geneva(float phase)
{
    const float pi=3.14159265f,step=2*pi/5;
    float drive=phase*2+.2f,cycle=floorf((drive+pi)/(2*pi)),a=drive-cycle*2*pi;
    float r=sinf(step*.5f);
    return pi*.5f-cycle*step-(fabsf(a)<(pi-step)*.5f?
        atan2f(r*sinf(a),1-r*cosf(a)):(a>0?step:-step)*.5f);
}

#include "avatar_cat_room.h"

static bool avatar_cat_draw(u16 *pixels,int skin,float t,float yaw,int state,float age)
{
#ifdef CZ_AVATAR_CAT_PROFILE
    static u32 sample;
    if(skin==2){
        t=sample++/30.f;
        yaw=.48f*sinf(t*1.32f);
    }
    u64 begin=cz_time_us();
#endif
    bool changed=!avatar_cat.data || avatar_cat.skin!=skin;
    if(!avatar_cat_load(skin))return false;
    const u16 *p=avatar_cat.data,*q=p+32;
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
        turn[2]=avatar_cat_geneva(phase)-avatar_cat_geneva(rest);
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
        avatar_cat.points[i]=(avatar_cat_point){206+scale*(cs*x+sn*h),cy-scale*(y-pitch*z),cs*h-sn*x};
    }
    const u16 *wires=q+3*p[2];
    bool use_gl=avatar_cat.gpu && cat_use_gl;
    bool direct=avatar_cat.gpu && !use_gl;
    unsigned limit=3u*p[2]+6u*(p[3]+p[5]+17u);
    cat_vertex *mapped=use_gl?cat_map(limit):NULL;
    if(use_gl && !mapped)return false;
    u32 capacity=0;
    cz_v3d_nv_vertex_t *base=direct?cz_v3d_vertex_buffer(&capacity):NULL;
    /* Up to five links and twelve star strokes. Reserve before workers
     * write their disjoint ranges, including the worst silhouette. */
    if(direct && (!base || limit>capacity))return false;
    if(!avatar_cat.gpu){
        cz_gl_begin_frame(avatar_cat.gl);
        glDisable(GL_CULL_FACE);glEnable(GL_DEPTH_TEST);
        glMatrixMode(GL_PROJECTION);glLoadIdentity();glOrtho(0,AVATAR_CAT_W,AVATAR_CAT_H,0,-8,8);
        glMatrixMode(GL_MODELVIEW);glLoadIdentity();
        glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        glBegin(GL_TRIANGLES);
    }
    avatar_cat_mesh_job mesh={base,q,wires,scale,mapped};
    if(avatar_cat.gpu){
        cz_parallel_for(AVATAR_CAT_PARTS,avatar_cat_mesh_unit,&mesh);
    }else avatar_cat_mesh_unit(&mesh,0,0);
    unsigned tail=3*p[2]+6*p[3];
    avatar_cat_stream stream={base?base+tail:NULL,mapped?mapped+tail:NULL};
    q=wires+4*p[3];
    if(p[4])avatar_cat_stars(&stream,q,state,age);
    q+=p[4];
    for(int i=0;i<p[5];i++,q+=4)
        if(avatar_cat.front[q[2]]!=avatar_cat.front[q[3]])
            avatar_cat_wire(&stream,avatar_cat.points[q[0]],avatar_cat.points[q[1]],.61f,skin==0||skin==9?4:0);
#ifdef CAT_MEASURE
    cat_prepared=cz_time_us();
    cat_vertices=mapped?(unsigned)(stream.mapped-mapped):(unsigned)(stream.next-base);
#endif
    if(mapped){
        if(!cat_present(pixels,(unsigned)(stream.mapped-mapped)))return false;
    }else if(direct){
        cz_v3d_frame_t frame={.verts=base,.count=(u32)(stream.next-base),
            .mode=CZ_V3D_PRIM_TRIANGLES,.w=AVATAR_CAT_W,.h=AVATAR_CAT_H,.out_rgb565=avatar_cat.face,
            .depth_test=true,.store_ms=true};
        if(cz_v3d_submit_frame(&frame,NULL)<0)return false;
        memcpy(pixels,avatar_cat.face,AVATAR_CAT_W*AVATAR_CAT_H*sizeof(u16));
    }else{
        glEnd();
        if(cz_gl_end_frame(avatar_cat.gl,NULL)<0)return false;
        cz_gl_frame_info_t f;
        cz_gl_frame_info(avatar_cat.gl,&f);
        if(f.dropped||!f.num_verts)return false;
        avatar_cat_preview(&f,pixels);
    }
#ifdef CZ_AVATAR_CAT_PROFILE
    u64 model=cz_time_us();
#endif
    avatar_cat_illuminate(pixels,wires,p[3],changed,t,scale,state,age,yaw);
#ifdef CZ_AVATAR_CAT_PROFILE
    if(skin==2 && sample<=210){
        u64 end=cz_time_us();
        CZ_LOGI("avatar_cat_bench","%u %u %u %u %u %u %u %u",sample,(u32)(model-begin),
                avatar_cat.cost[0],avatar_cat.cost[1],avatar_cat.cost[2],avatar_cat.cost[3],avatar_cat.cost[4],(u32)(end-begin));
    }
#endif
    return true;
}
