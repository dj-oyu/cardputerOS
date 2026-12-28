#include <cz/board.h>
#include <stdio.h>
#define READSYS(r) ({u64 v_; __asm__ volatile("mrs %0," #r : "=r"(v_)::"memory"); v_;})
#define WRITESYS(r,x) __asm__ volatile("msr " #r ",%0"::"r"((u64)(x)):"memory")
#define SYNC_PMU() __asm__ volatile("isb":::"memory")
#define MASK ((1u<<31)|3u)

typedef struct {u64 control,filter,evt0,evt1,val0,val1,cycles,before;} SavedPMU;
static int counters_on(SavedPMU *s){
    if((READSYS(mpidr_el1)&255)!=0 || !(READSYS(id_aa64dfr0_el1)&0xf00))return 1;
    s->control=READSYS(pmcr_el0);
    if(((s->control>>11)&31)<2)return 2;
    if(READSYS(pmcntenset_el0) || (READSYS(pmintenset_el1)&MASK))return 3;
    s->before=READSYS(pmovsclr_el0);
    s->filter=READSYS(pmccfiltr_el0);
    s->evt0=READSYS(pmevtyper0_el0);s->evt1=READSYS(pmevtyper1_el0);
    s->val0=READSYS(pmevcntr0_el0);s->val1=READSYS(pmevcntr1_el0);
    s->cycles=READSYS(pmccntr_el0);
    WRITESYS(pmccfiltr_el0,0);
    WRITESYS(pmevtyper0_el0,8); // INST_RETIRED
    WRITESYS(pmevtyper1_el0,9); // EXC_TAKEN
    WRITESYS(pmcr_el0,(s->control&~(u64)14)|1);
    SYNC_PMU();
    WRITESYS(pmcntenset_el0,MASK);
    SYNC_PMU();
    return 0;
}
static void counters_off(const SavedPMU *s){
    WRITESYS(pmcntenclr_el0,MASK);
    SYNC_PMU();
    WRITESYS(pmevcntr0_el0,s->val0);WRITESYS(pmevcntr1_el0,s->val1);
    WRITESYS(pmccntr_el0,s->cycles);
    WRITESYS(pmevtyper0_el0,s->evt0);WRITESYS(pmevtyper1_el0,s->evt1);
    WRITESYS(pmccfiltr_el0,s->filter);
    WRITESYS(pmovsclr_el0,MASK&~s->before);
    WRITESYS(pmcr_el0,s->control&~(u64)6);
    SYNC_PMU();
}
typedef struct {u32 i,c,e,t;} Snap;
static inline Snap snap(bool hw){
    SYNC_PMU();
    Snap s={0,0,0,0};
    s.t=(u32)READSYS(cntpct_el0);
    if(hw){
        s.e=(u32)READSYS(pmevcntr1_el0);
        s.c=(u32)READSYS(pmccntr_el0);
        s.i=(u32)READSYS(pmevcntr0_el0);
    }
    SYNC_PMU();
    return s;
}
static JSValue measure(JSContext *c,JSValueConst self,int argc,JSValueConst *v){
    int k;
    if(c!=owner||!app||argc!=1||JS_ToInt32(c,&k,v[0])||k<0||k>3)
        return JS_ThrowInternalError(c,"arguments");
    static const char *paths[]={"/ping","/method","/field"};
    static const unsigned lens[]={5,7,6};
    const bool hw=cz_platform()==CZ_PLATFORM_HW;
    SavedPMU saved={0};
    int rc=hw?counters_on(&saved):0;
    if(rc)return JS_ThrowInternalError(c,"PMU unavailable %d",rc);
    bool ok=true;
    Snap a=snap(hw);
    if(k==3){
        unsigned n=4096,x=0;
        __asm__ volatile("1: add %w0,%w0,#1\n subs %w1,%w1,#1\n b.ne 1b"
           :"+&r"(x),"+r"(n)::"cc","memory");
        ok=x==4096;
    }else{
        for(int h=0;h<64;h++){
            int x;
            if(!invoke_app(app,paths[k],lens[k],42,&x)||x!=(k?1664:42)){ok=false;break;}
        }
    }
    Snap b=snap(hw);
    if(hw)counters_off(&saved);
    if(!ok)return JS_ThrowInternalError(c,"wrong result");
    char buf[112];
    snprintf(buf,sizeof buf,"%u,%u,%u,%u,%u",b.i-a.i,b.c-a.c,b.e-a.e,b.t-a.t,(u32)READSYS(cntfrq_el0));
    return JS_NewString(c,buf);
}
