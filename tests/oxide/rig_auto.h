/* Autonomous idle animation experiment. Two independent producers use the
 * same immutable flow field and epoch. Only the foreground takes both bands. */
#include <math.h>
enum { AR_W=128, AR_ROWS=54, AR_SLOTS=3 };
typedef struct {
    unsigned busy,gen;
    float face[7];
    u32 pixels[AR_W*AR_ROWS];
} ar_slot_t;
typedef struct {
    cz_resident_t resident;
    cz_shapo_rig_t *rig;
    struct auto_rig *scene;
    int id,frames,skips,overruns,errors;
    unsigned latest;
    ar_slot_t slots[AR_SLOTS];
} ar_worker_t;
typedef struct auto_rig {
    int hz,bones,left,started,held,frames,repeats,miss,skipped,mismatch;
    unsigned displayed;
    bool drawn;
    u64 epoch,first,last;
    float time,tape[256];
    u32 body[10881],strand[1401];
    ar_worker_t worker[2];
    int paints[SR_SAMPLES],ages[SR_SAMPLES],reads[SR_SAMPLES],read_us;
} auto_rig_t;

static float ar_flow(const auto_rig_t *s,float t,int channel)
{
    int i=(int)floorf(t),j=(i+37*channel)&255;
    float f=t-i;
    return s->tape[j]+(s->tape[(j+1)&255]-s->tape[j])*f*f*(3-2*f);
}
static float ar_pulse(const auto_rig_t *s,float t)
{
    float p=t*2.35f+.43f*ar_flow(s,t*.59f,0);
    return .5f-.5f*cosf(p-.43f*sinf(p));
}
static float ar_rim(const auto_rig_t *s,float u,float t)
{
    return 2.2f*sinf(5*u-3*t)+2.1f*ar_flow(s,t*1.23f+u,1)+3*u*ar_flow(s,t*.84f,2);
}
static void ar_key(float *r,int i,int parent,float x,float y,float angle)
{
    float *p=r+i*12;
    p[0]=(float)parent;
    p[1]=p[4]=x; p[2]=p[5]=y; p[3]=p[6]=angle;
}
static int ar_q(float x) { return (int)floorf(x*16+.5f); }

static bool ar_render(ar_worker_t *w,ar_slot_t *out,unsigned gen)
{
    const auto_rig_t *s=w->scene;
    int top=w->id*AR_ROWS;
    layer_t dst={.w=AR_W,.h=AR_ROWS,.rgba=out->pixels};
    memset(out->pixels,0,sizeof(out->pixels));
    float t=s->time+(float)(gen-1)/s->hz;
    float r[19*12]={0},fw,fh;
    int16_t xy[198];
    const float scale=108.f/154,offset=(304-304*scale)/2;
    bool jelly=s->bones==19;
    if (jelly) {
        float drift=ar_flow(s,t*.56f,3),pulse=ar_pulse(s,t);
        fw=1.07f-.16f*pulse; fh=.94f+.13f*pulse;
        ar_key(r,0,-1,232+4*sinf(t*1.48f)+3*drift,82-10*ar_pulse(s,t-.24f),.09f*drift);
        for (int i=0;i<6;i++) {
            float u=(i-2.5f)*13,len=(41+4*cosf(i*2))/3,prev=0;
            for (int j=0;j<3;j++) {
                float lag=t-j*.2f-i*.024f;
                float angle=-u*.008f*(1.18f-.89f*ar_pulse(s,lag))+.16f*sinf(3.1f*lag+i*.76f)
                    +(.06f+.045f*j)*ar_flow(s,lag*1.22f,i+4)+.21f*ar_flow(s,lag*.9f+u*.006f,3);
                int id=1+3*i+j;
                ar_key(r,id,j?id-1:0,j?0:u*fw,j?len:(11+ar_rim(s,u/51.5f,t))*fh,angle-prev);
                prev=angle;
            }
        }
    } else {
        float glow=ar_flow(s,t*3.4f,6);
        fw=142.f/108*(1-.055f*glow); fh=142.f/108*(1+.05f*glow);
        ar_key(r,0,-1,158,102,.055f*ar_flow(s,t*1.7f,0));
        for (int i=0;i<3;i++) {
            float g=ar_flow(s,t*2.1f-.18f*i,1),f=ar_flow(s,t*3.8f+i*.23f,2+i);
            ar_key(r,i+1,0,6*g+2*f,(i==1?10:14)*f+3*g,0);
        }
    }
    if (!cz_shapo_rig_pose(&w->rig,r,s->bones,0)) return false;
    float x=jelly?r[7]:(r[7]-offset)/scale,y=jelly?r[8]:r[8]*142.f/108;
    float angle=atan2f(r[10],r[9]),ca=cosf(angle),sa=sinf(angle);
    float *face=out->face;
    face[0]=1; face[1]=x; face[2]=y; face[3]=angle; face[4]=fw; face[5]=fh; face[6]=t;
    if (jelly) for (int i=0;i<6;i++) {
        float len=(41+4*cosf(i*2))/3;
        for (int j=0;j<=3;j++) {
            const float *p=r+19+i*36+12*CZ_MIN(2,j);
            for (int side=0;side<2;side++) {
                float d=(side?1:-1)*(i%2?7:8)*(1-.045f*j);
                int k=4*j+2*side;
                xy[k]=ar_q(offset-s->left+scale*(p[0]-(j==3?len*p[3]:0)+d*p[2]));
                xy[k+1]=ar_q(scale*(p[1]+(j==3?len*p[2]:0)+d*p[3]));
            }
        }
        if (!mesh_draw(&dst,s->strand,25,56,xy,1,3,true,!(i%2),top)) return false;
    }
    int rows=jelly?6:10;
    for (int i=0;i<=8;i++) {
        float u=i/4.f-1,crown=ar_flow(s,t*.92f+u,2);
        for (int j=0;j<=rows;j++) {
            float tx,ty;
            if (jelly) {
                float v=j/3.f-1;
                tx=51.5f*u+v*v*(3*crown+4*u*ar_pulse(s,t));
                ty=31.5f*v+v*v*(v>0?ar_rim(s,u,t):3*crown);
            } else {
                float base=61*(j/10.f-.94f),rise=CZ_MAX(0.f,(-base-16)/41);
                float f=CZ_MIN(1.f,fabsf(i-4.f)/2.5f);
                int p=i<4?19:43;
                float dx=r[31]-r[7]+(r[p]-r[31])*f,dy=r[32]-r[8]+(r[p+1]-r[32])*f;
                tx=6.75f*(i-4)+ar_flow(s,t*3.7f+j*.21f,5)*3*rise+rise*(.65f+.35f*rise)*(dx*r[9]+dy*r[10]);
                ty=base+rise*(dy*r[9]-dx*r[10]);
            }
            int k=2*(9*j+i);
            xy[k]=ar_q(offset-s->left+scale*(x+ca*fw*tx-sa*fh*ty));
            xy[k+1]=ar_q(scale*(y+sa*fw*tx+ca*fh*ty));
        }
    }
    return mesh_draw(&dst,s->body,jelly?128:83,jelly?85:87,xy,8,rows,true,false,top);
}

static bool ar_take(ar_slot_t *slot)
{
    unsigned free=0;
    return __atomic_compare_exchange_n(&slot->busy,&free,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED);
}
static void ar_release(ar_slot_t *slot) { __atomic_store_n(&slot->busy,0,__ATOMIC_RELEASE); }
static int ar_run(void *arg)
{
    ar_worker_t *w=arg;
    const auto_rig_t *s=w->scene;
    unsigned prev=0;
    for (;;) {
        u64 now=cz_time_us();
        unsigned gen=1+(unsigned)((now-s->epoch)*s->hz/1000000);
        if (gen>prev+1) w->overruns+=(int)(gen-prev-1);
        prev=gen;
        ar_slot_t *slot=&w->slots[gen%AR_SLOTS];
        if (ar_take(slot)) {
            if (!ar_render(w,slot,gen)) {
                slot->gen=0;
                ar_release(slot);
                w->errors++;
                return 1;
            }
            slot->gen=gen;
            ar_release(slot);
            __atomic_store_n(&w->latest,gen,__ATOMIC_RELEASE);
            w->frames++;
        } else w->skips++;
        u64 next=s->epoch+((u64)gen*1000000+s->hz-1)/s->hz;
#ifdef CZ_RIG_AUTO_LAG
        // Hold only the lower band for two periods, outside the timing window.
        if (w->id && gen==48) next+=135000;
#endif
        if (!cz_res_sleep_until(&w->resident,next)) return 0;
    }
}

static void ar_close(auto_rig_t *s)
{
    if (!s) return;
    for (int i=0;i<s->started;i++) cz_res_signal(&s->worker[i].resident,CZ_RES_CANCEL);
    for (int i=0;i<2;i++) {
        ar_worker_t *w=&s->worker[i];
        if (i<s->started) {
            cz_res_status_t st={0};
            while (st.state!=CZ_RES_EXITED) cz_res_wait(&w->resident,&st,-1);
            CZ_LOGI("auto","core=%d frames=%d busy=%lu idle=%lu skips=%d missed=%d errors=%d irq=%u wakes=%u",
                st.core,w->frames,(unsigned long)st.run_us,(unsigned long)st.wait_us,
                w->skips,w->overruns,w->errors,st.irqs,st.wake_requests);
        }
        if (w->rig) cz_shapo_rig_free(w->rig);
        w->rig=NULL;
    }
    s->started=0;
    CZ_LOGI("auto","frames=%d repeats=%d fallback=%d skips=%d mismatch=%d elapsed=%lu",
        s->frames,s->repeats,s->miss,s->skipped,s->mismatch,(unsigned long)(s->last-s->first));
}

// Pin the newest common generation. A producer never waits for a reader,
// even if the UI has been preempted for an entire turn of the ring.
static void ar_acquire(auto_rig_t *s)
{
    unsigned a=__atomic_load_n(&s->worker[0].latest,__ATOMIC_ACQUIRE);
    unsigned b=__atomic_load_n(&s->worker[1].latest,__ATOMIC_ACQUIRE);
    unsigned gen=CZ_MIN(a,b);
    if (gen<=s->displayed) return;
    int k=gen%AR_SLOTS;
    ar_slot_t *top=&s->worker[0].slots[k],*bottom=&s->worker[1].slots[k];
    if (!ar_take(top)) return;
    if (!ar_take(bottom)) { ar_release(top); return; }
    if (top->gen!=gen || bottom->gen!=gen || memcmp(top->face,bottom->face,sizeof(top->face))) {
        s->mismatch++;
        ar_release(top); ar_release(bottom);
        return;
    }
    if (s->held>=0) {
        for (int i=0;i<2;i++) ar_release(&s->worker[i].slots[s->held]);
        s->skipped+=(int)(gen-s->displayed-1);
    }
    s->held=k;
    s->displayed=gen;
}

static void ar_blend(auto_rig_t *s,u16 *canvas)
{
    for (int i=0;i<2;i++) {
        const u32 *src=s->worker[i].slots[s->held].pixels;
        for (int j=0;j<AR_ROWS;j++) {
            u16 *dst=canvas+(i*AR_ROWS+j)*SR_W+s->left;
            for (int x=0;x<AR_W;x++) {
                unsigned rgba=*src++,inv=255-(rgba>>24);
                if (inv==255) continue;
                // sprite_expand lanes in increasing order: blue, red, green, alpha.
                unsigned r=rgba>>8&255,g=rgba>>16&255,b=rgba&255;
                if (inv) {
                    r=CZ_MIN(255u,r+((dst[x]>>11)*inv+15)/31);
                    g=CZ_MIN(255u,g+(((dst[x]>>5)&63)*inv+31)/63);
                    b=CZ_MIN(255u,b+((dst[x]&31)*inv+15)/31);
                }
                dst[x]=CZ_RGB(r,g,b);
            }
        }
    }
}

static const char *ar_surface(animation_t *a,int n,const oxide_arg_t *args)
{
    if (!a->painting || a->layer[0].w!=SR_W || a->layer[0].h!=SR_H ||
        (n!=4 && n!=7) || args[2].kind!=OX_NUM || args[3].kind!=OX_BUF ||
        args[3].len!=7*sizeof(float) || !args[3].data) return "Auto rig arguments";
    if (n==7) {
        if (a->autonomous || !a->shared_enabled || !a->shared) return NULL;
        if (a->shared->active || a->shared->pending || a->shared->collecting)
            return "Auto rig transition";
        bool jelly=args[2].value==19;
        if (!jelly && args[2].value!=4) return "Auto rig scene";
        for (int i=4;i<7;i++) if (args[i].kind!=OX_BUF || !args[i].data) return "Auto rig buffer";
        if (args[4].len!=256*sizeof(float) || args[5].len!=(jelly?43524u:28888u) ||
            (jelly && args[6].len!=5604)) return "Auto rig dimensions";
        float t;
        memcpy(&t,args[3].data,sizeof(t));
        if (!(t>=0 && t<1000000)) return "Auto rig time";
        shared_rig_t *previous=a->shared;
        a->shared=NULL;
        sr_end(previous);
        cz_free(previous);
        a->shared_enabled=false;
        auto_rig_t *s=cz_calloc(1,sizeof(*s));
        if (!s) return NULL;
        a->autonomous=s;
        s->bones=jelly?19:4; s->left=jelly?144:94; s->held=-1;
        memcpy(s->body,args[5].data,args[5].len);
        if (jelly) memcpy(s->strand,args[6].data,args[6].len);
        memcpy(s->tape,args[4].data,sizeof(s->tape));
        for (int i=0;i<256;i++) if (!(s->tape[i]>=-1 && s->tape[i]<=1)) return "Auto rig field";
        s->hz=a->fps==30?30:15;
        s->time=t-.010f;
        for (int i=0;i<2;i++) {
            ar_worker_t *w=&s->worker[i];
            w->id=i; w->scene=s;
            // Allocate and bind on core 0, before entering worker-only code.
            if (!ar_render(w,&w->slots[0],1)) return "Auto rig init";
        }
        s->epoch=cz_time_us()-10000;
        for (int i=0;i<2;i++) {
            ar_worker_t *w=&s->worker[i];
            if (cz_res_start(&w->resident,ar_run,w)) { ar_close(s); return NULL; }
            s->started++;
        }
        return NULL;
    }
    auto_rig_t *s=a->autonomous;
    if (!s || s->started!=2) return NULL;
    u64 start=cz_time_us();
    unsigned old=s->displayed;
    ar_acquire(s);
    if (s->held<0) { s->miss++; return NULL; }
    if (old==s->displayed) s->repeats++;
    ar_blend(s,a->layer[0].pixels);
    memcpy((void *)args[3].data,s->worker[0].slots[s->held].face,7*sizeof(float));
    s->read_us=(int)(cz_time_us()-start);
    a->dirty=cz_rect_xywh(0,0,SR_W,SR_H);
    s->drawn=true;
    return NULL;
}

static void ar_commit(animation_t *a)
{
    auto_rig_t *s=a->autonomous;
    s->drawn=false;
    layer_t *l=&a->layer[0];
    cz_shapo_unwrap(l->ctx);
    u16 *old=a->front;
    a->front=l->pixels;
    l->pixels=old;
    l->ctx=cz_shapo_wrap(old,l->w,l->h);
    s->last=cz_time_us();
    if (!s->frames) s->first=s->last;
    int n=s->frames++-5;
    if (n>=0 && n<SR_SAMPLES) {
        s->paints[n]=(int)(s->last-a->paint_start);
        s->reads[n]=s->read_us;
        s->ages[n]=(int)(s->last-s->epoch-(u64)(s->displayed-1)*1000000/s->hz);
        if (n==SR_SAMPLES-1) {
            sr_sort(s->paints); sr_sort(s->reads); sr_sort(s->ages);
            CZ_LOGI("auto","bones=%d paint=%d/%d blend=%d age=%d/%d bytes=%u",
                s->bones,s->paints[15],s->paints[29],s->reads[15],s->ages[15],s->ages[29],(unsigned)sizeof(*s));
        }
    }
}
