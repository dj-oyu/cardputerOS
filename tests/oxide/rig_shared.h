/* Live Sora experiment. Only full redraws of the avatar_jelly/avatar_bon chat canvas.
 * The VM owns the background and foreground. Residents own disjoint rows
 * in between. No VM pointers or Shapo contexts cross the worker boundary. */
#if !defined(CZ_POOL_RESIDENT) || !defined(CZ_FRAME_STATS) || !defined(CZ_ZCLAW) || defined(CZ_RIG_BENCH)
#error Enable CZ_POOL_RESIDENT CZ_FRAME_STATS CZ_ZCLAW without CZ_RIG_BENCH
#endif
#include <cz/resident.h>
enum { SR_W=304, SR_H=108, SR_SAMPLES=31 };
typedef struct {
    int w,h,cols,rows,off;
    bool mirror;
    int16_t xy[200];
} sr_mesh_t;
typedef struct {
    cz_resident_t resident;
    struct shared_rig *owner;
    int id;
    unsigned done;
    bool ok;
    u64 start,end;
} sr_band_t;
typedef struct {
    int p[9],argc,offset;
    unsigned size;
} sr_cmd_t;
typedef struct shared_rig {
    sr_band_t band[2];
    int started,count,expected,used,commands,chars,split;
    unsigned generation;
    bool collecting,active,pending,swap,verify;
    u16 *dst;
    u64 submitted;
    int frame,late,miss,checks,errors,peak,flips;
    u64 first_flip,last_flip;
    unsigned held_polls;
    int serial[SR_SAMPLES],paint[SR_SAMPLES],cost[SR_SAMPLES],latency[SR_SAMPLES];
    u32 tex[13000];
    sr_mesh_t meshes[7];
    sr_cmd_t cmd[384];
    char text[2048];
    u16 reference[SR_W*SR_H];
} shared_rig_t;

static const char *surface(animation_t *,int,const oxide_arg_t *);

static bool sr_draw(const shared_rig_t *s,u16 *dst,int top,int bottom)
{
    layer_t l={.w=SR_W,.h=bottom-top,.pixels=dst+top*SR_W};
    for (int i=0;i<s->count;i++) {
        const sr_mesh_t *m=&s->meshes[i];
        if (!mesh_draw(&l,s->tex+m->off,m->w,m->h,m->xy,m->cols,m->rows,true,m->mirror,top))
            return false;
    }
    return true;
}

static int sr_worker(void *arg)
{
    sr_band_t *b=arg;
    shared_rig_t *s=b->owner;
    while (cz_res_park(&b->resident,0)) {
        unsigned gen=__atomic_load_n(&s->generation,__ATOMIC_ACQUIRE);
        b->start=cz_time_us();
        b->ok=sr_draw(s,s->dst,b->id?s->split:0,b->id?SR_H:s->split);
        b->end=cz_time_us();
        __atomic_store_n(&b->done,gen,__ATOMIC_RELEASE);
    }
    return 0;
}

static void sr_close(shared_rig_t *s)
{
    for (int i=0;i<s->started;i++) cz_res_signal(&s->band[i].resident,CZ_RES_CANCEL);
    for (int i=0;i<s->started;i++) {
        cz_res_status_t st={0};
        while (st.state!=CZ_RES_EXITED) cz_res_wait(&s->band[i].resident,&st,-1);
        CZ_LOGI("shared","core=%d run=%lu idle=%lu",st.core,(unsigned long)st.run_us,(unsigned long)st.wait_us);
#ifdef CZ_RIG_AUTO
        CZ_LOGI("shared","core=%d wakes=%u",st.core,st.wake_requests);
#endif
    }
    s->started=0;
}

static bool sr_complete(shared_rig_t *s)
{
    unsigned gen=__atomic_load_n(&s->generation,__ATOMIC_RELAXED);
#ifdef CZ_RIG_SHARED_DELAY
    // Force one missed 15 Hz deadline before the timing window. Hold the
    // consumer only, without burning a core on a simulated slow raster.
    if (gen==3 && cz_time_us()-s->submitted<90000) {
        if (s->pending) s->held_polls++;
        return false;
    }
#endif
    for (int i=0;i<2;i++)
        if (__atomic_load_n(&s->band[i].done,__ATOMIC_ACQUIRE)!=gen) return false;
    return true;
}

static void sr_end(shared_rig_t *s)
{
    s->pending=false;
    sr_close(s);
    if (s->flips>1) CZ_LOGI("shared","elapsed_us=%lu flips_after_first=%d held_polls=%u",
        (unsigned long)(s->last_flip-s->first_flip),s->flips-1,s->held_polls);
    CZ_LOGI("shared","flips=%d late=%d fallback=%d checks=%d errors=%d peakCmd=%d split=%d",
        s->flips,s->late,s->miss,s->checks,s->errors,s->peak,s->split);
}

static void sr_begin(animation_t *a,int count)
{
    if (!a->shared) {
        a->shared=cz_calloc(1,sizeof(shared_rig_t));
        if (!a->shared) { a->shared_enabled=false; return; }
        a->shared->split=SR_H/2;
    }
    shared_rig_t *s=a->shared;
    s->frame++;
    s->expected=count;
    if (s->frame<=SR_SAMPLES+5) return;
    if (!s->started) {
        for (int i=0;i<2;i++) {
            sr_band_t *b=&s->band[i];
            b->owner=s; b->id=i;
            if (cz_res_start(&b->resident,sr_worker,b)) {
                sr_close(s);
                a->shared_enabled=false;
                CZ_LOGI("shared","no resident slots, serial fallback");
                return;
            }
            s->started++;
        }
    }
    // A wake sent just before park would be lost. Fall back for this frame
    // unless both residents have already published WAITING.
    for (int i=0;i<2;i++) {
        cz_res_status_t st={0};
        cz_res_wait(&s->band[i].resident,&st,0);
        if (st.state!=CZ_RES_WAITING) { s->miss++; return; }
    }
    s->count=s->used=s->commands=s->chars=0;
    s->collecting=true;
    s->dst=a->layer[0].pixels;
}

static const char *sr_mesh(animation_t *a,const void *tex,int w,int h,const int16_t *xy,int cols,int rows,bool mirror)
{
    shared_rig_t *s=a->shared;
    int len=2*(cols+1)*(rows+1);
    if (s->count>=7 || len>200) return "Shared mesh capacity";
    sr_mesh_t *m=&s->meshes[s->count++];
    // The six avatar_jelly strands use the same immutable sprite. Both chat skins
    // load the texture set once, before the first pose in this preview.
    bool strand=s->expected==7 && s->count<=6;
    int off=strand?0:s->used;
    int words=w*h+1;
    if (off+words>13000) return "Shared texture capacity";
    if (!s->flips) memcpy(s->tex+off,tex,words*4);
    else if (s->flips>=36 && s->flips%20==0 && memcmp(s->tex+off,tex,words*4))
        return "Shared texture changed";
    m->w=w; m->h=h; m->cols=cols; m->rows=rows; m->mirror=mirror; m->off=off;
    memcpy(m->xy,xy,len*2);
    s->used=off+words;
    if (s->count<s->expected) return NULL;
    s->collecting=false;
    s->active=s->swap=true;
    a->dirty=cz_rect_xywh(0,0,SR_W,SR_H);
    s->verify=s->flips<5 || (s->flips>=36 && !(s->flips%20));
    if (s->verify) memcpy(s->reference,s->dst,sizeof(s->reference));
    s->submitted=cz_time_us();
    __atomic_add_fetch(&s->generation,1,__ATOMIC_RELEASE);
    for (int i=0;i<2;i++)
        if (cz_res_signal(&s->band[i].resident,CZ_RES_WAKE)) return "Shared worker stopped";
    return NULL;
}

// Keep only the short prefix of face/UI calls that overlaps rasterization.
static const char *sr_record(shared_rig_t *s,const int *p,int argc,const oxide_arg_t *argv)
{
    if (s->commands>=384 || argc>(p[0]==9?10:9)) return "Shared overlay capacity";
    switch (p[0]) {
    case 4: case 5: case 6: case 9: case 12: case 13: case 14: case 16: break;
    default: return "Shared overlay operation";
    }
    sr_cmd_t *c=&s->cmd[s->commands];
    memcpy(c->p,p,sizeof(c->p));
    c->argc=argc;
    if (p[0]==9) {
        const oxide_arg_t *arg=&argv[argc-1];
        if (argc<9 || arg->kind!=OX_BUF || !arg->data || arg->len<4 ||
            arg->len%4 || arg->len/4>(size_t)(13000-s->used)) return "Shared sprite";
        c->size=(unsigned)arg->len;
        c->offset=s->used;
        memcpy(s->tex+s->used,arg->data,c->size);
        s->used+=(int)(c->size/4);
    }
    if (p[0]==12) {
        if (argc!=8 || argv[7].kind!=OX_STR || !argv[7].data ||
            argv[7].len>=sizeof(s->text)-s->chars) return "Shared label";
        c->offset=s->chars;
        memcpy(s->text+s->chars,argv[7].data,argv[7].len);
        s->chars+=(int)argv[7].len;
        s->text[s->chars++]=0;
    }
    s->commands++;
    return NULL;
}

static bool sr_flush(animation_t *a)
{
    shared_rig_t *s=a->shared;
    s->active=false;
    if (!s->band[0].ok || !s->band[1].ok) return false;
    if (s->verify) {
        s->checks++;
        if (!sr_draw(s,s->reference,0,SR_H) || memcmp(s->reference,s->dst,sizeof(s->reference))) {
            s->errors++;
            return false;
        }
    }
    int skew=(int)((i64)s->band[1].end-(i64)s->band[0].end);
    s->split=CZ_CLAMP(s->split+CZ_CLAMP(skew/24,-3,3),8,SR_H-8);
    s->peak=CZ_MAX(s->peak,s->commands);
    for (int i=0;i<s->commands;i++) {
        sr_cmd_t *c=&s->cmd[i];
        oxide_arg_t args[10]={0};
        for (int j=0;j<c->argc && j<9;j++) {
            args[j].kind=OX_NUM;
            args[j].value=c->p[j];
        }
        if (c->p[0]==12) { args[7].kind=OX_STR; args[7].data=s->text+c->offset; }
        if (c->p[0]==9) args[c->argc-1]=(oxide_arg_t){
            .kind=OX_BUF,.data=s->tex+c->offset,.len=c->size};
        if (surface(a,c->argc,args)) return false;
    }
    return true;
}

static void sr_sort(int *v)
{
    for (int i=1;i<SR_SAMPLES;i++) {
        int j=i,x=v[i];
        while (j && v[j-1]>x) { v[j]=v[j-1]; j--; }
        v[j]=x;
    }
}

static void sr_publish(animation_t *a)
{
    shared_rig_t *s=a->shared;
    layer_t *l=&a->layer[0];
    // Only the two full-repaint scenes may exchange front/back. A partial
    // painter would require the old pixels to persist in the next back.
    cz_shapo_unwrap(l->ctx);
    u16 *old=a->front;
    a->front=l->pixels;
    l->pixels=old;
    l->ctx=cz_shapo_wrap(old,l->w,l->h);
    s->swap=false;
    s->flips++;
    s->last_flip=cz_time_us();
    if (s->flips==1) s->first_flip=s->last_flip;
    int n=s->flips-6;
    if (n>=0 && n<SR_SAMPLES) {
        s->paint[n]=(int)(cz_time_us()-a->paint_start);
        s->latency[n]=(int)(CZ_MAX(s->band[0].end,s->band[1].end)-s->submitted);
        s->cost[n]=(int)(CZ_MAX(s->band[0].start,s->band[1].start)-s->submitted);
        if (n==SR_SAMPLES-1) {
            sr_sort(s->serial); sr_sort(s->paint); sr_sort(s->cost); sr_sort(s->latency);
            CZ_LOGI("shared","meshes=%d serial=%d/%d async=%d/%d wake=%d mesh=%d bytes=%u",
                s->count,s->serial[15],s->serial[29],s->paint[15],s->paint[29],s->cost[15],
                s->latency[15],(unsigned)sizeof(*s));
        }
    }
}
