/* One owner VM on core 0. The resident may only use its stack, private
 * allocator, two SPSC queues, received shared buffers and the local timer. */
#include <cz/resident.h>
#include <cz/shapo.h>
#include "../../kernel/arch/arch.h"

// Only the VM wait coordinator uses this lock. Keep it independent of the
// kernel's resident lock: the coordinator can signal a resident.
static u32 ow_order_lock;
u64 ow_lock(void)
{
    u64 f=cz_irq_save();
    while (__atomic_exchange_n(&ow_order_lock,1,__ATOMIC_ACQUIRE)) {}
    return f;
}
void ow_unlock(u64 f)
{
    __atomic_store_n(&ow_order_lock,0,__ATOMIC_RELEASE);
    cz_irq_restore(f);
}
int ow_core(void) { return (int)(cz_read_mpidr()&3); }

enum { OW_Q=8, OW_MSG=4096, OW_STACK=1024*1024, OW_HEAP=4*1024*1024 };
typedef struct {
    unsigned rd,wr;
    char data[OW_Q][OW_MSG];
} ow_port_t;
// Only the parent changes refs. Children borrow the immutable bytes until exit.
typedef struct {
    unsigned refs;
    u8 *czc,*image;
    size_t len,image_len;
} ow_program_t;
static void retire_code(code_list_t *r);
typedef struct oxide_worker {
    code_list_t jit;
    cz_resident_t res;
    int id,core;
    void *heap,*shared;
    size_t floor,source_len,init_len,error_len;
    u64 started,ready,entry_us;
    size_t image_bytes;
    ow_program_t *program;
    ow_port_t up,down;
    char error[512];
    cz_shapo_rig_t *rig;
    u32 *pixels;
    int width,height;
    u8 data[];
} ow_t;

extern void *cz_private_heap_init(void *,size_t);
extern void *cz_private_resize(void *,void *,size_t);
extern size_t cz_private_peak(void *);
extern void ow_drop_shared(void *);
extern int ow_execute(void *,const u8 *,size_t,const u8 *,size_t,bool,const u8 *,size_t);
static ow_t *ow_cores[4];
// Of all programs together. One core is left to pages and the compiler; who is late waits for one.
static cz_group_t ow_group = { .quota=2, .queue=true, .grace_ms=100 };
static ow_t *ow_self(void) { return ow_cores[ow_core()]; }
static void ow_error(ow_t *w,const u8 *p,size_t n)
{
    n=CZ_MIN(n,sizeof(w->error)-1-w->error_len);
    memcpy(w->error+w->error_len,p,n);
    w->error_len+=n;
}

static ow_t **ow_slot(int id)
{
    launch_t *r=current_vm();
    for (int i=0;i<2;i++)
        if ((!id && !r->workers[i]) || (r->workers[i] && r->workers[i]->id==id)) return &r->workers[i];
    return NULL;
}

// Preserve the pool's small stack and the ABI's 16-byte alignment.
extern int ow_stack(void *,int (*)(ow_t *),ow_t *);
__asm__(".text\n.align 4\now_stack:\n"
        "stp x19,x30,[sp,#-16]!\nmov x19,sp\nmov sp,x0\nmov x0,x2\n"
        "blr x1\nmov sp,x19\nldp x19,x30,[sp],#16\nret\n");
static int ow_enter(ow_t *w)
{
    const ow_program_t *p=w->program;
    return ow_execute(w->shared,p?p->czc:w->data,p?p->len:w->source_len,
                      w->data+w->source_len,w->init_len,p!=NULL,
                      p?p->image:NULL,p?p->image_len:0);
}
static int ow_run(void *arg)
{
    ow_t *w=arg;
    int c=ow_core();
    w->core=c;
    ow_cores[c]=w;
    int result=ow_stack((u8 *)w->heap+OW_HEAP+OW_STACK,ow_enter,w);
    retire_code(&w->jit);
    ow_cores[c]=NULL;
    return result;
}

static void ow_unpin(ow_program_t *p)
{
    if (!p || --p->refs) return;
    give(p->image); cz_free(p->czc); cz_free(p);
}
static ow_program_t *ow_load(const u8 *src,size_t len,char error[256])
{
    char name[CZ_PATH_MAX],path[CZ_PATH_MAX];
    launch_t *r=current_vm();
    if (len>=sizeof(name) || memchr(src,0,len)) return NULL;
    memcpy(name,src,len); name[len]=0;
    if (cz_shell_path(r->tty,name,path,sizeof(path)) || strncmp(path,"/sd/",4)) {
        strlcpy(error,"Expected a worker file on /sd",256);
        return NULL;
    }
    bool hit=true;
    u64 start=cz_time_us();
    // Revalidate dependencies even when a sibling runs the same entry.
    ow_program_t *p=NULL;
    for (int i=0;i<2;i++) {
        ow_program_t *other=r->workers[i]?r->workers[i]->program:NULL;
        if (other && cz_czc_sources_match(other->czc,other->len,path)) {
            p=other; p->refs++; break;
        }
    }
    if (!p) {
        u8 *bytes;
        size_t n;
        if (load_czc_file(r,path,false,&bytes,&n,&hit,error)) {
            if (*error) cz_tty_printf(r->tty,"Worker %s: %s\n",path,error);
            return NULL;
        }
        // Preserve the existing 128 KiB worker source limit after bundling.
        u32 body_size;
        memcpy(&body_size,bytes+12,sizeof(body_size));
        if (body_size>131072) {
            strlcpy(error,"Worker bundle exceeds 128 KiB",256);
            cz_free(bytes);
            return NULL;
        }
        p=cz_calloc(1,sizeof(*p));
        if (!p) { cz_free(bytes); return NULL; }
        p->refs=1; p->czc=bytes; p->len=n;
        p->image=image_read_path(path,bytes+32,&p->image_len);
        if (!p->image) p->image_len=0;
    }
#ifdef CZ_OXIDE_METRICS
    CZ_LOGI("owload","hit=%d refs=%u czc=%zu image=%zu us=%lu",hit,p->refs,p->len,p->image_len,
            (unsigned long)(cz_time_us()-start));
#else
    (void)start;
#endif
    if (cz_proc_stopping()) { ow_unpin(p); return NULL; }
    return p;
}
int ow_spawn(const u8 *src,size_t len,const u8 *data,size_t size,void *shared,bool file,char error[256])
{
    if (ow_self() || !len || len>131072 || size>131072) return -1;
    ow_t **slot=ow_slot(0);
    if (!slot) return -1;
    size_t literal=file?0:len;
    ow_t *w=cz_calloc(1,sizeof(*w)+literal+size);
    if (!w) return -1;
    if (file && !(w->program=ow_load(src,len,error))) { cz_free(w); return -1; }
    w->heap=cz_malloc(OW_HEAP+OW_STACK);
    if (!w->heap) { ow_unpin(w->program); cz_free(w); return -1; }
    cz_private_heap_init(w->heap,OW_HEAP);
    w->id=++current_vm()->next_worker;
    w->source_len=literal; w->init_len=size; w->shared=shared;
    memcpy(w->data,src,literal); memcpy(w->data+literal,data,size);
    w->started=cz_time_us();
    float key[12]={-1};
    if (!cz_shapo_rig_pose(&w->rig,key,1,0) || cz_res_start_in(&ow_group,&w->res,ow_run,w)) {
        cz_shapo_rig_free(w->rig);
        ow_unpin(w->program); cz_free(w->heap); cz_free(w); return -1;
    }
    *slot=w;
    if (w->res.status.state==CZ_RES_QUEUED) CZ_LOGI("worker","id=%d waits for a core",w->id);
    return w->id;
}
static bool ow_done(ow_t *w,cz_res_status_t *s)
{
    cz_res_wait(&w->res,s,0);
    return s->state==CZ_RES_EXITED;
}
static void ow_release(ow_t **slot,cz_res_status_t *st)
{
    ow_t *w=*slot;
#ifdef CZ_OXIDE_METRICS
    CZ_LOGI("owentry","id=%d image=%zu us=%lu",w->id,w->image_bytes,(unsigned long)w->entry_us);
#endif
    CZ_LOGI("worker","id=%d core=%d rc=%d peak=%lu init=%lu busy=%lu idle=%lu wakes=%u",
            w->id,w->core,st->result,(unsigned long)cz_private_peak(w->heap),
            (unsigned long)(w->ready?w->ready-w->started:0),
            (unsigned long)st->run_us,(unsigned long)st->wait_us,st->wake_requests);
    ow_drop_shared(w->shared);
    ow_unpin(w->program);
    if (w->rig) cz_shapo_rig_free(w->rig);
    cz_free(w->heap); cz_free(w); *slot=NULL;
}
static void ow_shutdown(launch_t *r)
{
    for (int i=0;i<2;i++) if (r->workers[i]) cz_res_signal(&r->workers[i]->res,CZ_RES_CANCEL);
    for (int i=0;i<2;i++) if (r->workers[i]) {
        cz_res_status_t st={0};
        while (st.state!=CZ_RES_EXITED) cz_res_wait(&r->workers[i]->res,&st,-1);
        ow_release(&r->workers[i],&st);
    }
}

bool ow_pose(float *rows,int count,float phase)
{
    ow_t *w=ow_self();
    return w && cz_shapo_rig_pose(&w->rig,rows,count,phase);
}
u32 *ow_pixels(int width,int height,size_t *len)
{
    ow_t *w=ow_self();
    if (!w) return NULL;
    if (width || height) {
        if (width<1 || width>320 || height<1 || height>170) return NULL;
        if (!w->pixels) {
            w->pixels=cz_private_resize(w->heap,NULL,width*height*4);
            w->width=width; w->height=height;
        }
        if (!w->pixels || width!=w->width || height!=w->height) return NULL;
        memset(w->pixels,0,width*height*4);
    }
    *len=(size_t)w->width*w->height*4;
    return w->pixels;
}
extern bool node_worker_mesh(u32 *,int,int,const void *,size_t,const void *,size_t,int,int,bool);
bool ow_mesh(const void *tex,size_t tn,const void *xy,size_t xn,int cols,int rows,bool mirror)
{
    ow_t *w=ow_self();
    return w && w->pixels && node_worker_mesh(w->pixels,w->width,w->height,tex,tn,xy,xn,cols,rows,mirror);
}

int ow_control(int op,int id,u8 *data,size_t len,u64 deadline)
{
    ow_t *w=ow_self();
    bool child=w!=NULL;
    if (op==0) return child?w->id:0;
    if (op==1) return ow_core();
    if (op==2) return child && cz_res_sleep_until(&w->res,deadline);
    if (op==3 && child) { w->ready=cz_time_us(); return 0; }
    ow_t **slot=child?NULL:ow_slot(id);
    if (!child) w=slot?*slot:NULL;
    if (!w) return -1;
    if (op==4) {
        ow_port_t *q=child?&w->up:&w->down;
        unsigned wr=__atomic_load_n(&q->wr,__ATOMIC_RELAXED);
        if (len>=OW_MSG || wr-__atomic_load_n(&q->rd,__ATOMIC_ACQUIRE)>=OW_Q) return -1;
        memcpy(q->data[wr%OW_Q],data,len); q->data[wr%OW_Q][len]=0;
        __atomic_store_n(&q->wr,wr+1,__ATOMIC_RELEASE);
        return 0;
    }
    if (op==5) {
        ow_port_t *q=child?&w->down:&w->up;
        unsigned rd=__atomic_load_n(&q->rd,__ATOMIC_RELAXED);
        if (rd==__atomic_load_n(&q->wr,__ATOMIC_ACQUIRE)) return 0;
        size_t n=strlen(q->data[rd%OW_Q]);
        if (n>len) return -1;
        memcpy(data,q->data[rd%OW_Q],n);
        __atomic_store_n(&q->rd,rd+1,__ATOMIC_RELEASE);
        return (int)n;
    }
    if (child) return -1;
    if (op==6) return cz_res_signal(&w->res,CZ_RES_CANCEL);
    cz_res_status_t st={0};
    if (!ow_done(w,&st)) return 0;
    if (op==7) {
        size_t n=CZ_MIN(len,w->error_len);
        memcpy(data,w->error,n);
        return (int)n;
    }
    if (op==8) {
        if (__atomic_load_n(&w->up.rd,__ATOMIC_RELAXED)!=__atomic_load_n(&w->up.wr,__ATOMIC_ACQUIRE)) return 0;
        return st.result?2:1;
    }
    if (op==9) {
        ow_release(slot,&st);
        return 0;
    }
    return -1;
}
