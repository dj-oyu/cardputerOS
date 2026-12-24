#include <cz/proc.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include "quickjs.h"
static size_t live,peak;
static JSContext *owner;
static void *app;
extern void *start_app(const char*,size_t,int);
extern bool invoke_app(void*,const char*,size_t,int,int*);
extern void stop_app(void*);
extern JSValue node_ws(JSContext*,JSValueConst,JSValueConst);
void report(const char *s){cz_printk("oxide %s\n",s);}
void panic_report(void){cz_printk("oxide panic\n");}
void *take(size_t n){
 void *p=cz_malloc(n);
 if(p){live+=cz_malloc_usable_size(p)+32;if(live>peak)peak=live;}
 return p;
}
void give(void *p){if(p)live-=cz_malloc_usable_size(p)+32;cz_free(p);}
// GlobalAlloc::realloc supplies a live block and a nonzero new size.
void *oxide_resize(void *p, size_t size) {
    uintptr_t address = (uintptr_t)p;
    size_t old = cz_malloc_usable_size(p) + 32;
    void *q = cz_realloc(p, size);
    if (!q) return NULL;
    size_t next = cz_malloc_usable_size(q) + 32;
    // A moving cz_realloc allocates before freeing the old block.
    size_t high = live + next - ((uintptr_t)q == address ? old : 0);
    if (high > peak) peak = high;
    live = live - old + next;
    return q;
}
extern void native_probe(void);
void publish_code(const void *p,size_t size){
 cz_dcache_clean(p,size);
 __asm__ volatile("ic iallu\n dsb sy\n isb" ::: "memory");
}
static int remaining;
void set_budget(int n){remaining=n;}
int native_poll(void){
 if(cz_proc_stopping() || (remaining>0 && --remaining==0))return 1;
 if(cz_should_yield())cz_yield();
 return cz_proc_stopping();
}

static void close_app(void){
 cz_printk("oxide resident=%lu\n",(unsigned long)live);
 if(app)stop_app(app);
 app=NULL;owner=NULL;
 cz_printk("oxide end peak=%lu live=%lu\n",(unsigned long)peak,(unsigned long)live);
}
#ifdef CZ_OXIDE_PMU
#include "pmu.c"
static unsigned variant;
size_t board_mode(void) { return variant; }
static const u8 sample[] = {
#include "sample.inc"
};
static JSValue toggle(JSContext *c, JSValueConst self, int argc, JSValueConst *v) {
    if (owner && c != owner) return JS_ThrowInternalError(c,"busy");
    if (!argc) {
        if (owner) close_app();
        return JS_UNDEFINED;
    }
    int n;
    if (JS_ToInt32(c,&n,v[0]) || n < 0 || n >= 3)
        return JS_ThrowInternalError(c,"variant");
    variant = n;
    if (!app) {
        owner = c;
        peak = 0;
        app = start_app((const char*)sample,sizeof sample,15);
        if (!app) { close_app(); return JS_ThrowInternalError(c,"open"); }
    }
    return JS_UNDEFINED;
}
#else
extern int oxide_build_memory(const char*,int,void**);
static JSValue toggle(JSContext *c,JSValueConst self,int argc,JSValueConst *v){
 if(owner && c!=owner)return JS_ThrowInternalError(c,"busy");
 if(owner)close_app();
 if(argc<2)return JS_UNDEFINED;
 size_t len;
 const char *s=JS_ToCStringLen(c,&len,v[0]);
 if(!s)return JS_EXCEPTION;
 int mode;
 if(JS_ToInt32(c,&mode,v[1])){JS_FreeCString(c,s);return JS_EXCEPTION;}
 owner=c;peak=0;
 int rc=oxide_build_memory(s,mode,&app);
 JS_FreeCString(c,s);
 if(rc||!app){close_app();return JS_ThrowInternalError(c,"open");}
 return JS_UNDEFINED;
}
#endif
static JSValue route(JSContext *c,JSValueConst self,int argc,JSValueConst *v){

 if(owner!=c||!app||argc!=2)return JS_ThrowInternalError(c,"oxide startup");
 int n,x;size_t len;
 if(JS_ToInt32(c,&n,v[1]))return JS_EXCEPTION;
 const char *s=JS_ToCStringLen(c,&len,v[0]);
 if(!s)return JS_EXCEPTION;
 bool ok=invoke_app(app,s,len,n,&x);
 JS_FreeCString(c,s);
 return ok?JS_NewInt32(c,x):JS_ThrowInternalError(c,"oxide route");
}

#ifndef CZ_OXIDE_PMU
extern int cz_ts_query(const char*,size_t,char*,size_t,const char*,u32,const char*,const char*);
static JSValue query_index(JSContext *c,JSValueConst self,int argc,JSValueConst *v){
 u32 pos;size_t n;
 if(argc!=3||JS_ToUint32(c,&pos,v[1]))return JS_EXCEPTION;
 const char *src=JS_ToCStringLen(c,&n,v[0]);
 if(!src)return JS_EXCEPTION;
 char result[2048]={0};
 int rc=cz_ts_query(src,n,result,sizeof result,JS_ToBool(c,v[2])?"definition":"hover",pos,"","/sd/typed.ts");
 JS_FreeCString(c,src);
 return rc?JS_NULL:JS_NewString(c,result);
}
#endif
extern JSContext *__real_JS_NewContext(JSRuntime*);
extern void __real_JS_FreeContext(JSContext*);
JSContext *__wrap_JS_NewContext(JSRuntime *r){
 JSContext *c=__real_JS_NewContext(r);
 if(c){
 JSValue g=JS_GetGlobalObject(c);
#ifdef CZ_OXIDE_PMU
 JS_SetPropertyStr(c,g,"measure",JS_NewCFunction(c,measure,"measure",1));
#else
 JS_SetPropertyStr(c,g,"indexQuery",JS_NewCFunction(c,query_index,"indexQuery",3));
#endif
 JS_SetPropertyStr(c,g,"oxideRoute",JS_NewCFunction(c,route,"oxideRoute",2));
 JS_SetPropertyStr(c,g,"toggle",JS_NewCFunction(c,toggle,"toggle",2));JS_FreeValue(c,g);}
 return c;
}
void __wrap_JS_FreeContext(JSContext *c){
 if(c==owner)close_app();
 __real_JS_FreeContext(c);
}
