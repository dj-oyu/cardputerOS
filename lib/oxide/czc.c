/* CZC1. The caller owns the buffer while the compiler or query borrows it. */
#include <cz/crypto.h>
#ifdef CZ_OXIDE_SHELL
#include "oxide_policy.h"
#endif
#include <cz/czc.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/proc.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>

typedef struct { const u8 *p; size_t n; } Slice;
static u32 le(const u8 *p) {
    return p[0]|((u32)p[1]<<8)|((u32)p[2]<<16)|((u32)p[3]<<24);
}
static const u8 *pop(Slice *s,size_t n) {
    if(n>s->n)return NULL;
    const u8 *p=s->p; s->p+=n;s->n-=n;return p;
}
static bool string_part(Slice *s,Slice *out) {
    const u8 *p=pop(s,2);
    if(!p)return false;
    out->n=p[0]+256u*p[1];
    out->p=pop(s,out->n);
    return out->p && !memchr(out->p,0,out->n);
}
static bool filename(const char *path,char *out) {
    size_t n=strlen(path);
    if(strncmp(path,"/sd/",4)||n+5>CZ_PATH_MAX)return false;
    memcpy(out,path,n);
#ifdef CZ_OXIDE_SHELL
    /* The standalone compiler includes Promise and console declarations. */
    memcpy(out+n,".oxc",5);
#else
    memcpy(out+n,".czc",5);
#endif
    return true;
}
static bool read_exact(cz_file_t *f,u8 *p,size_t n,cz_sha256_ctx *ctx){
    while(n){
        if(cz_proc_stopping())return false;
        ssize_t got=cz_read(f,p,n>4096?4096:n);
        if(got<=0)return false;
        if(ctx)cz_sha256_update(ctx,p,got);else p+=got;
        n-=got;
        if(cz_should_yield())cz_yield();
    }
    return true;
}
static bool dependencies(Slice s,const char *path,const char *draft,size_t len){
    char file[CZ_PATH_MAX];bool first=true,ok=true;
    u8 *scratch=cz_malloc(4096);
    if(!scratch)return false;
    while(ok&&s.n){
        Slice name;
        if(!string_part(&s,&name)||name.n>=sizeof file||s.n<36){ok=false;break;}
        memcpy(file,name.p,name.n);file[name.n]=0;
        const u8 *record=pop(&s,36);
        u32 n=le(record);
        if(strncmp(file,"/sd/",4)||strstr(file,"/../")||n>128*1024||
           (first&&strcmp(file,path))){ok=false;break;}
        u8 hash[32];
        if(first&&draft){
            if(n!=len){ok=false;break;}
            cz_sha256(draft,len,hash);
            if(memcmp(hash,record+4,32)){ok=false;break;}
        }
        cz_file_t *f;
        if(cz_open(file,CZ_O_RDONLY,&f)){ok=false;break;}
        cz_sha256_ctx ctx;cz_sha256_init(&ctx);
        ok=cz_fsize(f)==n&&read_exact(f,scratch,n,&ctx);
        if(cz_close(f))ok=false;
        cz_sha256_final(&ctx,hash);
        if(memcmp(hash,record+4,32))ok=false;
        first=false;
    }
    cz_free(scratch);
    return ok&&!first;
}
static bool validate(const u8 *p,size_t n,const char *path,const char *draft,size_t len,Slice *index){
    if(n<64||n>1048576||memcmp(p,"CZC1",4)||le(p+4)!=1||le(p+28)!=0||!le(p+12))return false;
    Slice body={p+64,n-64},parts[5];
    for(unsigned i=0;i<5;i++){
        size_t size=le(p+8+i*4);
        parts[i]=(Slice){pop(&body,size),size};
        if(!parts[i].p)return false;
    }
    if(body.n||parts[4].n%12)return false;
    /* Apply the compiler policy to publication, queries and execution too. */
    static const char revision[]=
#ifdef CZ_OXIDE_SHELL
        "\x01\0\0\0\xff\x03\0sdk\x40\0" OXIDE_POLICY
#endif
        "\x01\0\0\0\xff\x03\0" "czc" "\x08\0graph-v4";
    size_t tag=sizeof(revision)-1;
    if(parts[2].n<tag||memcmp(parts[2].p+parts[2].n-tag,revision,tag))return false;
    cz_sha256_ctx ctx;u8 hash[32];cz_sha256_init(&ctx);
    cz_sha256_update(&ctx,p,32);cz_sha256_update(&ctx,p+64,n-64);cz_sha256_final(&ctx,hash);
    if(memcmp(hash,p+32,32)||!dependencies(parts[0],path,draft,len))return false;
    if(index)*index=parts[3];
    return true;
}
static u8 *load(const char *path,const char *draft,size_t len,Slice *index,size_t *size){
    char name[CZ_PATH_MAX];cz_file_t *f;
    if(!filename(path,name)||cz_open(name,CZ_O_RDONLY,&f))return NULL;
    i64 n=cz_fsize(f);
    u8 *buf=n>=64&&n<=1048576?cz_malloc((size_t)n):NULL;
    bool ok=buf&&read_exact(f,buf,n,NULL);
    if(cz_close(f)||!ok||!validate(buf,n,path,draft,len,index)){cz_free(buf);return NULL;}
    *size=n;return buf;
}
#ifdef CZ_OXIDE_SHELL
u8 *cz_czc_read(const char *path, size_t *size) {
    return load(path, NULL, 0, NULL, size);
}
#ifdef CZ_OXIDE_WORKERS
bool cz_czc_sources_match(const u8 *snapshot,size_t size,const char *path) {
    if (size<64 || le(snapshot+8)>size-64) return false;
    // Code and compiler policy were checked when this immutable snapshot
    // was pinned. Only the source graph can change between sibling launches.
    return dependencies((Slice){snapshot+64,le(snapshot+8)},path,NULL,0);
}
#endif
#endif

static void describe(const u8 *p,size_t n,bool cached,cz_czc_info_t *info){
    *info=(cz_czc_info_t){.bytes=n,.js=le(p+12),.hints=le(p+16),.index=le(p+20),.cached=cached};
}

bool cz_czc_cached(const char *path,const char *draft,size_t len,cz_czc_info_t *info){
    size_t n;
    u8 *data=load(path,draft,len,NULL,&n);
    if(!data)return false;
    describe(data,n,true,info);
    cz_free(data);
    return true;
}

bool cz_czc_publish(const char *path,const char *draft,size_t len,
                    const void *p,size_t n,cz_czc_info_t *info){
    char name[CZ_PATH_MAX];cz_stage_t *stage;
    if(!filename(path,name)||!validate(p,n,path,draft,len,NULL)||cz_stage_begin(name,&stage))return false;
    bool ok=true;
    for(size_t at=0;at<n&&ok;){
        size_t k=n-at>16384?16384:n-at;
        ok=!cz_proc_stopping()&&!cz_stage_write(stage,(const u8*)p+at,k);
        at+=k;if(cz_should_yield())cz_yield();
    }
    ok=ok&&!cz_proc_stopping();
    if(cz_stage_finish(stage,ok,NULL)||!ok)return false;
    if(info)describe(p,n,false,info);
    return true;
}
#ifndef CZ_OXIDE_CZC
/* The standalone Oxide harness still links its own VM and query wrapper. */
bool czc_store(const char *path,const void *p,size_t n){
    return cz_czc_publish(path,NULL,0,p,n,NULL);
}
extern void *start_app(const char*,size_t,int);
void *czc_open(const char *path,int mode){
    size_t n;u8 *data=load(path,NULL,0,NULL,&n);
    if(!data)return NULL;
    void *app=start_app((const char*)data,n,mode);
    cz_free(data);return app;
}
#endif

// Same UTF-16 coordinates and tab-separated rows as zcode/check.rs.
typedef struct {u32 start,len,def,span;Slice name,type;} Symbol;
static bool next_symbol(Slice *s,Symbol *v){
    const u8 *p=pop(s,16);if(!p)return false;
    v->start=le(p);v->len=le(p+4);v->def=le(p+8);v->span=le(p+12);
    if(!string_part(s,&v->name)||!string_part(s,&v->type))return false;
    return v->name.n&&v->name.n<=512&&v->type.n<=1024&&v->len&&v->start<=131072&&v->len<=131072-v->start;
}
bool cz_czc_declarations(const char *path, const char *src, size_t len,
                         cz_czc_decl_fn visit, void *arg) {
    Slice index;
    size_t n;
    u8 *buf = load(path,src,len,&index,&n);
    if (!buf) return false;
    Symbol v;
    while (index.n) {
        if (!next_symbol(&index,&v)) {
            cz_free(buf);
            return false;
        }
        if (v.start == v.def && v.len == v.span && v.type.n)
            visit(arg,v.start,v.len,v.type.p,v.type.n);
    }
    cz_free(buf);
    return true;
}
static bool lookup(Slice index,u32 pos,bool jump,char *msg,size_t cap){
    Symbol v;
    while(index.n){
        if(!next_symbol(&index,&v))return false;
        if(pos<v.start||pos>=v.start+v.len)continue;
        if(jump&&(!v.span||v.def>131072||v.span>131072-v.def))return false;
        char name[513],type[1025];
        memcpy(name,v.name.p,v.name.n);name[v.name.n]=0;
        memcpy(type,v.type.p,v.type.n);type[v.type.n]=0;
        if(strchr(type,'\t')||strchr(type,'\n')||strchr(name,'\t')||strchr(name,'\n'))return false;
        int n=snprintf(msg,cap,"%u\t%u\t%s: %s\n",jump?v.def:v.start,jump?v.span:v.len,name,type);
        return n>0&&(size_t)n<cap;
    }
    return false;
}
bool cz_czc_query(const char *src,size_t len,char *msg,size_t cap,const char *kind,
                  u32 pos,const char *path){
    if(src&&path&&kind&&cap&&(!strcmp(kind,"hover")||!strcmp(kind,"definition"))){
        Slice index;size_t n;
        u8 *buf=load(path,src,len,&index,&n);
        if(buf){
            bool hit=lookup(index,pos,!strcmp(kind,"definition"),msg,cap);
            cz_free(buf);
#ifdef CZ_OXIDE_CZC
            if(hit)CZ_LOGI("zcode","CZC query %s offset=%u",kind,pos);
#endif
            if(hit)return true;
        }
        msg[0]=0;
    }
    return false;
}
#ifndef CZ_OXIDE_CZC
typedef int query_fn(const char*,size_t,char*,size_t,const char*,u32,const char*,const char*);
extern query_fn __real_cz_ts_query __attribute__((weak));
int __wrap_cz_ts_query(const char *src,size_t len,char *msg,size_t cap,const char *kind,
                       u32 pos,const char *q,const char *path){
    if(cz_czc_query(src,len,msg,cap,kind,pos,path))return 0;
    if(__real_cz_ts_query)return __real_cz_ts_query(src,len,msg,cap,kind,pos,q,path);
    return -1;
}
#endif
