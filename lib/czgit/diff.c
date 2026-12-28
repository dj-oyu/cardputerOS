#ifdef CZ_CZGIT
#include "store.h"
#include <cz/utf8.h>
#include <cz/kernel.h>
#include <cz/vfs.h>
#include <cz/mem.h>
#include <stdio.h>
#include <string.h>

/* Page a unified patch without retaining it or writing it to the SD. */
typedef struct {
    size_t skip, used;
    bool rows, approximate;
    int format, files, added, removed;
    czgit_reply_t *out;
} writer_t;

static void emit(writer_t *w, const char *s, size_t len)
{
    if (w->out->more) return;
    if (w->skip>=len) {
        w->skip-=len;
        return;
    }
    s+=w->skip;
    len-=w->skip;
    w->skip=0;
    size_t n=cz_utf8_truncate(s,len,CZGIT_PAGE-w->used);
    memcpy(w->out->text+w->used,s,n);
    w->used+=n;
    w->out->more=n<len;
}

static void put(writer_t *w, const char *s) { emit(w,s,strlen(s)); }

static const char *next_line(const char *p, const char *end)
{
    const char *nl=memchr(p,'\n',end-p);
    return nl ? nl+1 : end;
}

static int count(const char *p, const char *end)
{
    int n=0;
    for (;p<end;p=next_line(p,end)) n++;
    return n;
}

static void lines(writer_t *w, const char *prefix, const char *p, const char *end)
{
    while (p<end && !w->out->more) {
        const char *next=next_line(p,end);
        put(w,prefix);
        emit(w,p,next-p);
        if (next[-1]!='\n') put(w,"\n\\ No newline at end of file\n");
        p=next;
    }
}

static const char *last_line(const char *p, const char *end)
{
    const char *q=end-1;
    while (q>p && q[-1]!='\n') q--;
    return q;
}

/* One hunk per file. Trim shared prefix and suffix down to three context
 * lines. Distant edits share a replacement region, using constant workspace. */
static void hunk(writer_t *w, const char *a, const char *ae, const char *b, const char *be)
{
    const char *left=a,*right=b;
    int prefix=0;
    while (left<ae && right<be) {
        const char *x=next_line(left,ae), *y=next_line(right,be);
        if (x-left!=y-right || memcmp(left,right,x-left)) break;
        left=x;
        right=y;
        prefix++;
    }
    const char *x=ae,*y=be;
    while (x>left && y>right) {
        const char *u=last_line(left,x), *v=last_line(right,y);
        if (x-u!=y-v || memcmp(u,v,x-u)) break;
        x=u;
        y=v;
    }
    if (w->format==CZ_STAT) {
        int minus=count(left,x),plus=count(right,y);
        if (minus && plus) {
            int common=czgit_matching_lines(left,x-left,right,y-right);
            if (common<0) w->approximate=true;
            else { minus-=common; plus-=common; }
        }
        w->removed+=minus;
        w->added+=plus;
        char buf[64];
        snprintf(buf,sizeof buf," | %d ",minus+plus);
        put(w,buf);
        int total=minus+plus;
        int np=total>40 ? (40*plus+total/2)/total : plus;
        for (int i=0;i<total && i<40;i++) put(w,i<np?"+":"-");
        put(w,"\n");
        return;
    }
    const char *start=left,*end=x;
    for (int i=0;i<3 && start>a;i++) start=last_line(a,start);
    for (int i=0;i<3 && end<ae;i++) end=next_line(end,ae);
    int before=count(start,left), context=before+count(x,end);
    int removed=context+count(left,x), added=context+count(right,y);
    int line=prefix-before;
    char header[80];
    snprintf(header,sizeof header,"@@ -%d,%d +%d,%d @@\n",
             line+(removed!=0),removed,line+(added!=0),added);
    put(w,header);
    lines(w," ",start,left);
    lines(w,"-",left,x);
    lines(w,"+",right,y);
    lines(w," ",x,end);
}

static int render(writer_t *w, const char *path, const char *a, int na, const char *b, int nb)
{
    if (!path) return -1;
    if (w->format==CZ_NAMES) { put(w,path); put(w,"\n"); return 0; }
    const char *data[2]={na ? a : "",nb ? b : ""};
    int len[2]={na,nb};
    bool binary=false;
    for (int i=0;i<2;i++) {
        if (!data[i] || !path) return -1;
        if (memchr(data[i],0,len[i]) || !cz_utf8_validate(data[i],len[i])) binary=true;
    }
    if (w->format==CZ_STAT) {
        w->files++;
        put(w," ");
        put(w,path);
        if (binary) {
            char buf[64];
            snprintf(buf,sizeof buf," | Bin %d -> %d bytes\n",na,nb);
            put(w,buf);
        } else hunk(w,data[0],data[0]+na,data[1],data[1]+nb);
        return 0;
    }
    bool created=!a, deleted=!b;
    if (w->format!=CZ_FILE_PATCH) {
        put(w,"diff --git a/"); put(w,path); put(w," b/"); put(w,path); put(w,"\n");
    }
    if (created) put(w,"new file mode 100644\n");
    if (deleted) put(w,"deleted file mode 100644\n");
    if (binary) {
        put(w,"Binary files differ\n");
        return 0;
    }
    if (!len[0] && !len[1]) return 0;
    if (w->format!=CZ_FILE_PATCH) {
        put(w,created?"--- /dev/null":"--- a/");
        if (!created) put(w,path);
        put(w,deleted?"\n+++ /dev/null":"\n+++ b/");
        if (!deleted) put(w,path);
        put(w,"\n");
    }
    hunk(w,data[0],data[0]+len[0],data[1],data[1]+len[1]);
    return 0;
}

static void totals(writer_t *w)
{
    if (!w->files || w->out->more) return;
    if (w->approximate) put(w," approximate counts (line comparison limit)\n");
    char buf[120];
    snprintf(buf,sizeof buf," %d file%s changed, %d insertion%s(+), %d deletion%s(-)\n",
             w->files,w->files==1?"":"s",w->added,w->added==1?"":"s",w->removed,w->removed==1?"":"s");
    put(w,buf);
}

static void status_line(writer_t *w,const char *xy,const char *path,bool untracked,
                        const char *head,const char *idx)
{
    if (xy[0]!=' ' || xy[1]!=' ') {
        if (w->format==CZ_V2) {
            static const char zero[]="0000000000000000000000000000000000000000000000000000000000000000";
            char buf[196];
            snprintf(buf,sizeof buf,"1 %c%c N... %s %s %s %s %s ",
                     xy[0]==' '?'.':xy[0],xy[1]==' '?'.':xy[1],
                     head?"100644":"000000",idx?"100644":"000000",idx && xy[1]!='D'?"100644":"000000",
                     head?head:zero,idx?idx:zero);
            put(w,buf);
        } else put(w,xy);
        put(w,path); put(w,"\n");
    }
    if (untracked) { put(w,w->format==CZ_V2?"? ":"?? "); put(w,path); put(w,"\n"); }
}

/* SQLite returns a null pointer for both missing and zero-byte blobs. */
static const char *body(sqlite3_stmt *s, int col)
{
    if (sqlite3_column_type(s,col)==SQLITE_NULL) return NULL;
    return sqlite3_column_bytes(s,col) ? sqlite3_column_blob(s,col) : "";
}

/* One action per snapshot. MM has two distinct targets and a path
 * must never be reconstructed from a clipped label or a status string. */
static int file_row(writer_t *w,const char *path,char state,bool staged)
{
    czgit_reply_t *out=w->out;
    if (staged) out->staged_count++;
    int i=out->total++-out->first;
    if (i<0 || i>=CZ_FILE_ROWS) return 0;
    czgit_file_row_t *f=&out->files[i];
    f->state=state;
    f->staged=staged;
    return strpbrk(path,"\r\n") || strlcpy(f->path,path,sizeof f->path)>=sizeof f->path ? -1 : 0;
}

static int pending_status(sqlite3 *db,const czgit_request_t *q,czgit_reply_t *out)
{
    if (out->staged_count && czgit_index_token(db,q->branch,out->token)!=out->staged_count) return -1;
    sqlite3_stmt *s;
    if (!sqlite3_table_column_metadata(db,"main","pending","tree",NULL,NULL,NULL,NULL,NULL)) {
        if (sqlite3_prepare_v2(db,"SELECT op,slot FROM pending WHERE tree=? AND branch=?",-1,&s,NULL)) return -1;
        sqlite3_bind_text(s,1,q->other,-1,SQLITE_STATIC);
        sqlite3_bind_text(s,2,q->branch,-1,SQLITE_STATIC);
        int status=sqlite3_step(s);
        if (status==SQLITE_ROW) {
            int mode=sqlite3_column_int(s,1);
            out->pending=true;
            out->planning=sqlite3_column_int(s,0)==CZGIT_REBASE &&
                (mode==CZ_PLANNING || mode==CZ_EDIT_MERGES || mode==CZ_EDIT_COUSINS);
        }
        sqlite3_finalize(s);
        if (status!=SQLITE_ROW && status!=SQLITE_DONE) return -1;
    }
    return 0;
}

#ifdef CZ_CZGITFS
/* An editor request addresses one absolute path. Return a snapshot of
 * HEAD, index and visible file, also used as an optimistic write guard. */
int czgit_file_state(sqlite3 *db,const czgit_request_t *q,char state[200])
{
    char root[64];
    snprintf(root,sizeof root,CZGIT_ROOT "%s/",q->other);
    if (strncmp(q->path,root,strlen(root)) || strpbrk(q->path,"\r\n")) return -1;
    sqlite3_stmt *s;
    if (czgit_prepare(db,"WITH base AS (SELECT cz_head(?1,?3) h) "
        "SELECT h,CASE WHEN i.path IS NULL THEN h ELSE i.hash END,"
        "CASE WHEN o.path IS NULL THEN h ELSE nullif(o.hash,'') END "
        "FROM base LEFT JOIN staged i ON i.branch=?1 AND i.path=?3 "
        "LEFT JOIN overlay o ON o.tree=?2 AND o.path=?3 "
        "WHERE EXISTS(SELECT 1 FROM tips JOIN revisions ON rev=id WHERE name=?1 AND oid=?4)",&s))
        return -1;
    sqlite3_bind_text(s,1,q->branch,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,q->other,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,3,q->path+strlen(root),-1,SQLITE_STATIC);
    sqlite3_bind_text(s,4,q->oid,-1,SQLITE_STATIC);
    int rc=-1;
    if (sqlite3_step(s)==SQLITE_ROW) {
        const char *a=(const char *)sqlite3_column_text(s,0);
        const char *b=(const char *)sqlite3_column_text(s,1);
        const char *c=(const char *)sqlite3_column_text(s,2);
        if (c && strlen(c)==64 && (!a || strlen(a)==64) && (!b || strlen(b)==64)) {
            snprintf(state,200,"%c%c%s:%s:%s",strcmp(a?a:"",b?b:"")?'S':'-',
                     !b || strcmp(b,c)?(b?'M':'?'):'-',a?a:"",b?b:"",c);
            rc=0;
        }
    }
    czgit_done(s);
    return rc;
}

/* Only changed paths can differ. No directory scan or blob lookup. */
static int virtual_status(sqlite3 *db,const czgit_request_t *q,czgit_reply_t *out)
{
    sqlite3_stmt *s;
    const char *sql=
        "WITH changed(path) AS (SELECT path FROM overlay WHERE tree=?2 UNION "
        "SELECT path FROM staged WHERE branch=?1),"
        " base AS MATERIALIZED (SELECT path,cz_head(?1,path) h FROM changed),"
        " state AS (SELECT c.path,c.h,CASE WHEN i.path IS NULL THEN c.h ELSE i.hash END idx,"
        " CASE WHEN o.path IS NULL THEN c.h ELSE nullif(o.hash,'') END work"
        " FROM base c"
        " LEFT JOIN staged i ON i.branch=?1 AND i.path=c.path"
        " LEFT JOIN overlay o ON o.tree=?2 AND o.path=c.path)"
        " SELECT path,h IS NOT NULL,idx IS NOT NULL,work IS NOT NULL,h IS NOT idx,idx IS NOT work,h,idx"
        " FROM state ORDER BY path";
    if (czgit_prepare(db,sql,&s)) return -1;
    sqlite3_bind_text(s,1,q->branch,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,q->other,-1,SQLITE_STATIC);
    writer_t w={.skip=q->offset,.format=q->slot,.out=out,.rows=q->slot>0};
    if (w.rows) out->first=q->offset;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *path=(const char *)sqlite3_column_text(s,0);
        bool head=sqlite3_column_int(s,1),idx=sqlite3_column_int(s,2),work=sqlite3_column_int(s,3);
        char xy[]="   ";
        if (sqlite3_column_int(s,4)) xy[0]=head ? (idx?'M':'D') : 'A';
        if (idx && sqlite3_column_int(s,5)) xy[1]=work?'M':'D';
        if (!path) break;
        if (w.rows) {
            if ((xy[0]!=' ' && file_row(&w,path,xy[0],true)) ||
                (xy[1]!=' ' && file_row(&w,path,xy[1],false)) ||
                (!idx && work && file_row(&w,path,'?',false))) break;
        } else {
            status_line(&w,xy,path,!idx && work,(const char *)sqlite3_column_text(s,6),
                        (const char *)sqlite3_column_text(s,7));
        }
    }
    czgit_done(s);
    return rc==SQLITE_DONE ? (w.rows ? pending_status(db,q,out) : 0) : -1;
}
#endif

static int inspect(writer_t *w, sqlite3_stmt *s, enum czgit_op op, const char *root)
{
    const char *path=(const char *)sqlite3_column_text(s,0);
    if (!path) return -1;
    bool head=sqlite3_column_type(s,1)!=SQLITE_NULL;
    bool indexed=sqlite3_column_type(s,2)!=SQLITE_NULL;
    if (op==CZGIT_LS) {
        if (indexed) { put(w,path); put(w,"\n"); }
        return 0;
    }
    const char *base=body(s,2);
    int n=sqlite3_column_bytes(s,2);
    if (indexed && !base) return -1;
    if (op==CZGIT_CACHED) {
        if (sqlite3_column_int(s,3))
            return render(w,path,body(s,1),sqlite3_column_bytes(s,1),base,n);
        return 0;
    }
    char xy[]="   ";
    if (sqlite3_column_int(s,3)) xy[0]=head ? (indexed ? 'M':'D') : 'A';
    bool disk=sqlite3_column_int(s,4);
    if (indexed) {
        char *buf=NULL;
        size_t size=0;
        if (disk) {
            char full[CZ_PATH_MAX];
            cz_stat_t st;
            if (*path=='/' || strpbrk(path,"\\:") || cz_path_join(full,sizeof full,root,path) ||
                strncmp(full,root,strlen(root)) || full[strlen(root)]!='/' ||
                strcmp(full+strlen(root)+1,path) || cz_stat(full,&st) || st.is_dir) return -1;
            if (op==CZGIT_STATUS && st.size!=(u64)n) xy[1]='M';
            else if (st.size>CZGIT_FILE_LIMIT || cz_read_file(full,&buf,&size)) return -1;
            else if (size!=(size_t)n || (n && memcmp(base,buf,n))) xy[1]='M';
        } else xy[1]='D';
        int rc=0;
        if (op==CZGIT_PENDING && xy[1]!=' ') rc=render(w,path,base,n,buf,(int)size);
        cz_free(buf);
        if (rc) return rc;
    }
    if (op==CZGIT_STATUS && w->rows) {
        if (xy[0]!=' ' && file_row(w,path,xy[0],true)) return -1;
        if (xy[1]!=' ' && file_row(w,path,xy[1],false)) return -1;
        if (disk && !indexed && file_row(w,path,'?',false)) return -1;
        return 0;
    }
    if (op==CZGIT_STATUS) {
        status_line(w,xy,path,disk && !indexed,(const char *)sqlite3_column_text(s,5),
                    (const char *)sqlite3_column_text(s,6));
    }
    return 0;
}

#ifdef CZ_CZGITFS
/* The overlay and index are the complete set of possible dirty paths.
 * Resolve only those paths. Delay both bodies until after ordering. */
static int virtual_changes(sqlite3 *db,const czgit_request_t *q,czgit_reply_t *out)
{
    static const char pending[]=
        "WITH paths(path) AS (SELECT path FROM overlay WHERE tree=?2 UNION "
        "SELECT path FROM staged WHERE branch=?1),"
        "base AS MATERIALIZED (SELECT path,cz_head(?1,path) h FROM paths),"
        "pairs AS MATERIALIZED (SELECT b.path,CASE WHEN i.path IS NULL THEN b.h ELSE i.hash END old,"
        "CASE WHEN o.path IS NULL THEN b.h ELSE nullif(o.hash,'') END new FROM base b "
        "LEFT JOIN staged i ON i.branch=?1 AND i.path=b.path "
        "LEFT JOIN overlay o ON o.tree=?2 AND o.path=b.path ORDER BY b.path) "
        "SELECT path,CASE WHEN ?3 THEN (SELECT data FROM blobs WHERE hash=old) END,"
        "CASE WHEN ?3 THEN (SELECT data FROM blobs WHERE hash=new) END "
        "FROM pairs WHERE old IS NOT NULL AND old IS NOT new AND (?4 IS NULL OR path=?4)";
    static const char cached[]=
        "SELECT path,CASE WHEN ?2 THEN (SELECT data FROM blobs WHERE hash=cz_head(?1,i.path)) END,"
        "CASE WHEN ?2 THEN (SELECT data FROM blobs WHERE hash=i.hash) END FROM staged i WHERE branch=?1 AND (?3 IS NULL OR path=?3) ORDER BY path";
    static const char listing[]=
        "WITH RECURSIVE walk(id) AS (SELECT dir FROM snapshots JOIN tips USING(rev) WHERE name=?1 "
        "UNION ALL SELECT child FROM walk w JOIN edges e ON e.dir=w.id WHERE child IS NOT NULL),"
        "base(path) AS (SELECT prefix||name FROM walk w JOIN dirs d ON w.id=d.id "
        "JOIN edges e ON e.dir=w.id WHERE obj IS NOT NULL) "
        "SELECT path FROM base b WHERE NOT EXISTS(SELECT 1 FROM staged WHERE branch=?1 AND path=b.path) "
        "UNION ALL SELECT path FROM staged WHERE branch=?1 AND hash IS NOT NULL ORDER BY path";
    sqlite3_stmt *s;
    bool list=q->op==CZGIT_LS;
    if (czgit_prepare(db,list ? listing : q->op==CZGIT_CACHED ? cached : pending,&s)) return -1;
    int rc=sqlite3_bind_text(s,1,q->branch,-1,SQLITE_STATIC);
    if (!rc && q->op==CZGIT_PENDING) rc=sqlite3_bind_text(s,2,q->other,-1,SQLITE_STATIC);
    if (!rc && !list) {
        int col=q->op==CZGIT_PENDING?4:3;
        if (q->slot==CZ_FILE_PATCH)
            rc=sqlite3_bind_text(s,col,q->path+strlen(CZGIT_ROOT)+strlen(q->other)+1,-1,SQLITE_STATIC);
        else rc=sqlite3_bind_null(s,col);
    }
    if (!rc && !list) rc=sqlite3_bind_int(s,q->op==CZGIT_PENDING?3:2,q->slot!=CZ_NAMES);
    writer_t w={.skip=q->offset,.format=q->slot,.out=out};
    if (!rc) while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *path=(const char *)sqlite3_column_text(s,0);
        if (!path) break;
        if (list) { put(&w,path); put(&w,"\n"); }
        else if (render(&w,path,body(s,1),sqlite3_column_bytes(s,1),
                        body(s,2),sqlite3_column_bytes(s,2))) break;
        if (out->more) break;
    }
    czgit_done(s);
    if (rc==SQLITE_DONE) totals(&w);
    return rc==SQLITE_DONE || (out->more && w.used) ? 0 : -1;
}
#endif

int czgit_changes(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    char tree[48], root[CZ_PATH_MAX];
    if (czgit_tree(db,q->branch,tree) || !*tree || strcmp(tree,q->other)) return -1;
#ifdef CZ_CZGITFS
    if (q->slot==CZ_FILE_PATCH) {
        char state[200];
        if (czgit_file_state(db,q,state)) return -1;
        if (q->op==CZGIT_STATUS) {
            strcpy(out->text,state);
            /* text and staged_count share a union. Use total for file requests. */
            if (state[0]=='S' && (out->total=czgit_index_token(db,q->branch,out->token))<1) return -1;
            return 0;
        }
        if (strcmp(state,q->message)) return -1;
    }
    if (q->op==CZGIT_STATUS) return virtual_status(db,q,out);
    /* Bind a complete staged review to the index it actually read. */
    if (q->op==CZGIT_CACHED && czgit_index_token(db,q->branch,out->token)<0) return -1;
    if (q->op!=CZGIT_LS || czgit_packed(db)) return virtual_changes(db,q,out);
#endif
    snprintf(root,sizeof root,CZGIT_ROOT "%s",tree);
    if (sqlite3_exec(db,"CREATE TEMP TABLE IF NOT EXISTS disk(path TEXT PRIMARY KEY);DELETE FROM disk",NULL,NULL,NULL)) return -1;
    sqlite3_stmt *s;
    if (q->op==CZGIT_STATUS || q->op==CZGIT_PENDING) {
        if (sqlite3_prepare_v2(db,"INSERT INTO disk VALUES(?)",-1,&s,NULL)) return -1;
        int count=czgit_inventory(root,0,s,strlen(root)+1);
        sqlite3_finalize(s);
        if (count<0) return -1;
    }
    static const char sql[]=
        "WITH h AS (SELECT path,hash FROM files JOIN tips USING(rev) WHERE name=?1),"
        " i AS (SELECT path,hash FROM staged WHERE branch=?1),"
        " paths AS (SELECT path FROM h UNION SELECT path FROM i UNION SELECT path FROM disk),"
        " entries AS MATERIALIZED (SELECT paths.path,h.hash old,"
        " CASE WHEN i.path IS NULL THEN h.hash ELSE i.hash END new,"
        " i.path IS NOT NULL changed,disk.path IS NOT NULL present FROM paths"
        " LEFT JOIN h USING(path) LEFT JOIN i USING(path) LEFT JOIN disk USING(path) ORDER BY paths.path)"
        " SELECT path,CASE WHEN ?2 THEN (SELECT data FROM blobs WHERE hash=old) ELSE old END,"
        " CASE WHEN ?3 THEN new ELSE (SELECT data FROM blobs WHERE hash=new) END,changed,present,old,new FROM entries";
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->branch,-1,SQLITE_STATIC);
    sqlite3_bind_int(s,2,q->op==CZGIT_CACHED);
    sqlite3_bind_int(s,3,q->op==CZGIT_LS);
    writer_t w={.skip=q->offset,.format=q->slot,.out=out,.rows=q->op==CZGIT_STATUS && q->slot>0};
    if (w.rows) out->first=q->offset;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        if (inspect(&w,s,q->op,root)) break;
        if (out->more) break;
    }
    sqlite3_finalize(s);
    if (rc==SQLITE_DONE) totals(&w);
    if (rc==SQLITE_DONE && w.rows && pending_status(db,q,out)) return -1;
    if (rc==SQLITE_DONE || (out->more && w.used)) return 0;
    strcpy(out->error,"Cannot read worktree or file exceeds 256 KiB");
    return -1;
}

int czgit_patch(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    static const char sql[] =
        "WITH a AS (SELECT path,hash FROM files WHERE rev=(SELECT id FROM revisions WHERE oid=?1)),"
        " b AS (SELECT path,hash FROM files WHERE rev=(SELECT id FROM revisions WHERE oid=?2)),"
        " names AS (SELECT path FROM a UNION SELECT path FROM b),"
        /* Sort only names and hashes. Fetch file bodies for the current row. */
        " changed AS MATERIALIZED (SELECT names.path,a.hash old,b.hash new FROM names"
        " LEFT JOIN a USING(path) LEFT JOIN b USING(path) WHERE a.hash IS NOT b.hash ORDER BY names.path)"
        " SELECT path,CASE WHEN ?3 THEN (SELECT data FROM blobs WHERE hash=old) END,"
        " CASE WHEN ?3 THEN (SELECT data FROM blobs WHERE hash=new) END FROM changed";
    sqlite3_stmt *s;
    const char *query=sql;
#ifdef CZ_CZGITFS
    if (czgit_packed(db)) query=
        CZGIT_TREE_DELTA("(SELECT id FROM revisions WHERE oid=?1)","(SELECT id FROM revisions WHERE oid=?2)")
        ",sorted AS MATERIALIZED (SELECT * FROM changes ORDER BY path) "
        "SELECT path,CASE WHEN ?3 THEN (SELECT data FROM blobs WHERE hash=old) END,"
        "CASE WHEN ?3 THEN (SELECT data FROM blobs WHERE hash=new) END FROM sorted";
#endif
    if (czgit_prepare(db,query,&s)) return -1;
    sqlite3_bind_text(s,1,q->oid,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,q->other,-1,SQLITE_STATIC);
    sqlite3_bind_int(s,3,q->slot!=CZ_NAMES);
    writer_t w={.skip=q->offset,.format=q->slot,.out=out};
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        if (render(&w,(const char *)sqlite3_column_text(s,0),body(s,1),sqlite3_column_bytes(s,1),
                   body(s,2),sqlite3_column_bytes(s,2))) break;
        if (out->more) break;
    }
    czgit_done(s);
    if (rc==SQLITE_DONE) totals(&w);
    return rc==SQLITE_DONE || (out->more && w.used) ? 0 : -1;
}
#endif
