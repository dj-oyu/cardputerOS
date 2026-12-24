/* Opt-in, single preview only. Replay a captured mesh while solving the
 * following pose. No VM memory, allocation or logging on pool workers. */
#ifndef CZ_FRAME_STATS
#error CZ_RIG_BENCH requires CZ_FRAME_STATS
#endif
#include <cz/pool.h>
enum { RB_N=31, RB_W=304, RB_H=108, RB_MAX=4096 };
typedef struct {
    int w,h,cols,rows,offset,len;
    bool mirror;
    int16_t src[256],xy[256];
} rb_mesh_t;
typedef struct {
    float pose[24*12], field[RB_MAX];
    u16 pix[RB_W*RB_H];
} rb_result_t;
enum { RB_MODES=8 };
typedef struct {
    _Alignas(64) u64 start,end;
    int core;
    bool ok;
} rb_report_t;
static struct {
    int count,frame,n,used,bones,nodes,bands,lo,hi;
    bool active,invalid;
    float input[24*12],phase,tmp[RB_MAX],seed[RB_MAX];
    cz_shapo_rig_t *rig;
    rb_mesh_t mesh[8];
    u32 tex[32000];
    rb_result_t out,gold;
    int paint[RB_N],cuts[RB_MODES][5],mode;
    rb_report_t report[4];
} rb;

static void rb_pose(const float *rows,int count,float phase)
{
    if (count!=19 && count!=4) return;
    if (rb.count!=count) {
        rb.count=count;
        rb.frame=rb.n=rb.used=0;
        rb.invalid=false;
    }
    rb.active=rb.frame<10+RB_N;
    if (rb.frame!=9+RB_N) return;
    memcpy(rb.input,rows,count*48);
    rb.phase=phase;
    for (int i=count;i<24;i++) {
        memcpy(rb.input+i*12,rows+(count-1)*12,48);
        rb.input[i*12]=0;
    }
}

static void rb_mesh(const void *tex,int w,int h,const int16_t *xy,int cols,int rows,bool mirror)
{
    if (!rb.active || rb.frame!=9+RB_N) return;
    int len=2*(cols+1)*(rows+1);
    if (rb.n>=8 || len>256 || rb.used+1+w*h>32000) { rb.invalid=true; return; }
    rb_mesh_t *m=&rb.mesh[rb.n++];
    *m=(rb_mesh_t){.w=w,.h=h,.cols=cols,.rows=rows,.offset=rb.used,.len=len,.mirror=mirror};
    memcpy(rb.tex+rb.used,tex,(1+w*h)*4);
    memcpy(m->src,xy,len*2);
    rb.used+=1+w*h;
}

static bool rb_solve(void)
{
    int n=rb.nodes;
    float *a=rb.out.field,*b=rb.tmp;
    // Four equal diffusion substeps on a ring, independent of mesh size.
    for (int k=0;k<4 && n;k++) {
        for (int i=0;i<n;i++)
            b[i]=a[i]+.18f*(a[i?i-1:n-1]+a[i+1<n?i+1:0]-2*a[i]);
        float *swap=a; a=b; b=swap;
    }
    if (n) for (int i=0;i<rb.bones;i++) rb.out.pose[12*i+3]+=a[i%n]*.05f;
    return cz_shapo_rig_pose(&rb.rig,rb.out.pose,rb.bones,rb.phase);
}

static bool rb_draw(int band)
{
    int y=rb.cuts[rb.mode][band],end=rb.cuts[rb.mode][band+1];
    layer_t dst={.w=RB_W,.h=end-y,.pixels=rb.out.pix+y*RB_W};
    for (int j=0;j<rb.n;j++) {
        rb_mesh_t *m=&rb.mesh[j];
        if (!mesh_draw(&dst,rb.tex+m->offset,m->w,m->h,m->xy,m->cols,m->rows,true,m->mirror,y))
            return false;
    }
    return true;
}

static void rb_unit(void *ctx,int i)
{
    (void)ctx;
    rb_report_t *p=&rb.report[i];
    p->start=cz_time_us();
    p->core=cz_pool_core();
    bool fused=rb.mode>=4 && rb.mode<=6;
    p->ok=!rb.bands || (i==rb.bands ? rb_solve() :
          ((!fused || i || rb_solve()) && rb_draw(i)));
    p->end=cz_time_us();
}

// Move work from the later finishing band to its neighbour. Update only
// after the join. Bound the feedback to limit the effect of host preemption.
static void rb_balance(void)
{
    int *cut=rb.cuts[rb.mode];
    int move[5]={0};
    for (int i=1;i<rb.bands;i++) {
        const rb_report_t *a=&rb.report[i-1],*b=&rb.report[i];
        int span=(int)(a->end-a->start+b->end-b->start);
        int skew=(int)((i64)b->end-(i64)a->end);
        if (span<=0 || span>5000) continue;
        int step=(cut[i+1]-cut[i-1])*skew/(3*span);
        move[i]=CZ_MAX(-3,CZ_MIN(3,step));
    }
    for (int i=1;i<rb.bands;i++)
        cut[i]=CZ_MAX(cut[i-1]+1,CZ_MIN(cut[i]+move[i],cut[i+1]-1));
}

static void rb_sort(int *v)
{
    for (int i=1;i<RB_N;i++) {
        int x=v[i],j=i;
        while (j && v[j-1]>x) { v[j]=v[j-1]; j--; }
        v[j]=x;
    }
}

static bool rb_case(int scale,int bones,int nodes)
{
    rb.bones=bones;
    rb.nodes=nodes;
    rb.lo=RB_H; rb.hi=0;
    for (int j=0;j<rb.n;j++) {
        rb_mesh_t *m=&rb.mesh[j];
        for (int k=0;k<m->len;k++) {
            int center=(k%2 ? RB_H : RB_W)*8;
            int x=center+(m->src[k]-center)*scale/100;
            m->xy[k]=x;
            if (k%2) {
                rb.lo=CZ_MIN(rb.lo,x/16);
                rb.hi=CZ_MAX(rb.hi,(x+15)/16);
            }
        }
    }
    rb.lo=CZ_MAX(0,rb.lo); rb.hi=CZ_MIN(RB_H,rb.hi);
    if (rb.lo>=rb.hi) return false;
    int times[RB_MODES][RB_N],solve[RB_N],draw[RB_N],full[RB_MODES]={0};
    int skew[RB_MODES][RB_N],lag[RB_MODES][RB_N],tail[RB_MODES][RB_N];
    // 4..6 fold the pose into band zero. 7 keeps the pose on a separate unit.
    const int units[]={0,2,2,4,2,3,4,4},bands[]={1,1,2,3,2,3,4,3};
    for (int m=0;m<RB_MODES;m++) for (int i=0;i<=bands[m];i++)
        rb.cuts[m][i]=rb.lo+(rb.hi-rb.lo)*i/bands[m];
    for (int r=-10;r<RB_N;r++) for (int j=0;j<RB_MODES;j++) {
        int mode=r<0 ? j : (r+j)%RB_MODES;
        rb.mode=mode;
        int n=units[mode];
        rb.bands=bands[mode];
        memset(rb.out.pix,0,sizeof(rb.out.pix));
        memcpy(rb.out.pose,rb.input,sizeof(rb.input));
        memcpy(rb.out.field,rb.seed,nodes*sizeof(float));
        cz_pool_spec_t spec={.unit=rb_unit,.n=n,.cores=n};
        u64 start=cz_time_us();
        if ((!mode || mode==2) && !rb_solve()) return false;
        u64 dispatch=cz_time_us();
        if (!mode) {
            if (!rb_draw(0)) return false;
            if (r>=0) solve[r]=(int)(dispatch-start);
        } else if (cz_pool_run(&spec)) return false;
        u64 joined=cz_time_us();
        if (mode>=4) rb_balance();
        int elapsed=(int)(cz_time_us()-start);
        int mask=0;
        u64 first=joined,last=0,latest=start;
        for (int i=0;i<n;i++) {
            const rb_report_t *p=&rb.report[i];
            if (!p->ok) return false;
            mask|=1<<p->core;
            latest=CZ_MAX(latest,p->start);
            first=CZ_MIN(first,p->end);
            last=CZ_MAX(last,p->end);
        }
        if (r==-10 && !mode) memcpy(&rb.gold,&rb.out,sizeof(rb.gold));
        if (memcmp(&rb.gold,&rb.out,sizeof(rb.gold))) return false;
        if (r<0) continue;
        times[mode][r]=elapsed;
        if (n) {
            skew[mode][r]=(int)(last-first);
            lag[mode][r]=(int)(latest-dispatch);
            tail[mode][r]=(int)(joined-last);
        }
        if (!mode) draw[r]=elapsed-solve[r];
        if (n && __builtin_popcount((unsigned)mask)==n) full[mode]++;
    }
    rb_sort(solve); rb_sort(draw);
    for (int m=0;m<RB_MODES;m++) {
        rb_sort(times[m]);
        if (!m) continue;
        rb_sort(lag[m]); rb_sort(skew[m]); rb_sort(tail[m]);
        CZ_LOGI("rigbench","BAL %d %d %d %d %d %d %d %d %d %d %d",
            rb.count,scale,bones,nodes,m,times[m][15],times[m][29],
            lag[m][15],skew[m][15],tail[m][15],full[m]);
    }
    CZ_LOGI("rigbench","RB %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d",
        rb.count,scale,bones,nodes,solve[15],draw[15],
        times[0][15],times[1][15],times[2][15],times[3][15],
        times[0][29],times[1][29],times[2][29],times[3][29],full[1],full[2],full[3]);
    return true;
}

static bool rb_run(void)
{
    if (rb.invalid || rb.n!=(rb.count==19?7:1)) return false;
    for (int n=2;n<=4;n*=2) {
        int t[RB_N];
        rb.bands=0;
        cz_pool_spec_t spec={.unit=rb_unit,.n=n,.cores=n};
        for (int i=-2;i<RB_N;i++) {
            u64 start=cz_time_us();
            if (cz_pool_run(&spec)) return false;
            if (i>=0) t[i]=(int)(cz_time_us()-start);
        }
        rb_sort(t);
        CZ_LOGI("rigbench","dispatch %d %d %d",n,t[15],t[29]);
    }
    for (int i=0;i<RB_MAX;i++) rb.seed[i]=(i*73%101)/100.f;
    const int scales[]={10,25,50,75,100};
    for (int i=0;i<5;i++) if (!rb_case(scales[i],rb.count,0)) return false;
    if (!rb_case(100,24,0)) return false;
    for (int n=16;n<=RB_MAX;n*=4) if (!rb_case(100,24,n)) return false;
    return true;
}

static void rb_frame(int us)
{
    if (!rb.active) return;
    rb.active=false;
    if (rb.frame>=10) rb.paint[rb.frame-10]=us;
    if (++rb.frame!=10+RB_N) return;
    rb_sort(rb.paint);
    CZ_LOGI("rigbench","paint %d %d %d meshes=%d",rb.count,rb.paint[15],rb.paint[29],rb.n);
    bool ok=rb_run();
    if (rb.rig) cz_shapo_rig_free(rb.rig);
    rb.rig=NULL;
    CZ_LOGI("rigbench","RB_DONE ok=%d",ok);
}
