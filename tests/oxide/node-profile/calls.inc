/* Single test VM only. Store labels, never retain bytecode/atom pointers. */
typedef struct { char label[180]; unsigned ops, calls, resumes; } ProfileNode;
typedef struct { unsigned from,to,count; } ProfileEdge;
static ProfileNode nodes_cz[1024];
static ProfileEdge edges_cz[4096];
static unsigned nnode_cz, nedge_cz, parent_cz;
static JSRuntime *owner_cz;
static int overflow_cz;

static void restore_cz(unsigned *old) { parent_cz=*old; }
static ProfileNode *enter_cz(JSContext *ctx, JSFunctionBytecode *b, int resumed) {
    if(owner_cz!=ctx->rt) return NULL;
    char f[96],n[72],label[180];
    const char *file=b->filename?JS_AtomGetStr(ctx,f,sizeof f,b->filename):"?";
    const char *name=b->func_name?JS_AtomGetStr(ctx,n,sizeof n,b->func_name):"-";
    snprintf(label,sizeof label,"%s:%d:%d|%s",file,b->line_num,b->col_num,name);
    unsigned id=1;
    while(id<=nnode_cz && strcmp(nodes_cz[id].label,label)) ++id;
    if(id>=1024){overflow_cz=1;return NULL;}
    if(id>nnode_cz){nnode_cz=id; strcpy(nodes_cz[id].label,label);}
    unsigned j=0;
    while(j<nedge_cz && (edges_cz[j].from!=parent_cz || edges_cz[j].to!=id)) ++j;
    if(j>=4096){overflow_cz=1;return NULL;}
    if(j==nedge_cz) edges_cz[nedge_cz++]=(ProfileEdge){parent_cz,id,0};
    ++edges_cz[j].count;
    parent_cz=id;
    ProfileNode *node=&nodes_cz[id];
    ++node->calls;
    node->resumes+=resumed;
    return node;
}
JSValue cz_profile(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    int k;
    if(argc!=1 || JS_ToInt32(ctx,&k,argv[0]))return JS_EXCEPTION;
    if(k==-1){
        memset(nodes_cz,0,sizeof nodes_cz);
        nnode_cz=nedge_cz=parent_cz=overflow_cz=0;
        owner_cz=ctx->rt;
        return JS_UNDEFINED;
    }
    owner_cz=NULL;
    if(overflow_cz)return JS_ThrowInternalError(ctx,"profile overflow");
    char line[256];
    if(k<0)return JS_EXCEPTION;
    if((unsigned)k<nnode_cz){
        ProfileNode *p=&nodes_cz[k+1];
        snprintf(line,sizeof line,"N %d %u %u %u %s",k+1,p->calls,p->resumes,p->ops,p->label);
    }else if((unsigned)k<nnode_cz+nedge_cz){
        ProfileEdge *e=&edges_cz[k-nnode_cz];
        snprintf(line,sizeof line,"E %u %u %u",e->from,e->to,e->count);
    }else return JS_NULL;
    return JS_NewString(ctx,line);
}
