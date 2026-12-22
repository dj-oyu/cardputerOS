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
    const char *data[2]={na ? a : "",nb ? b : ""};
    int len[2]={na,nb};
    bool binary=false;
    for (int i=0;i<2;i++) {
        if (!data[i] || !path) return -1;
        if (memchr(data[i],0,len[i]) || !cz_utf8_validate(data[i],len[i])) binary=true;
    }
    bool created=!a, deleted=!b;
    put(w,"diff --git a/"); put(w,path); put(w," b/"); put(w,path); put(w,"\n");
    if (created) put(w,"new file mode 100644\n");
    if (deleted) put(w,"deleted file mode 100644\n");
    if (binary) {
        put(w,"Binary files differ\n");
        return 0;
    }
    if (!len[0] && !len[1]) return 0;
    put(w,created?"--- /dev/null":"--- a/");
    if (!created) put(w,path);
    put(w,deleted?"\n+++ /dev/null":"\n+++ b/");
    if (!deleted) put(w,path);
    put(w,"\n");
    hunk(w,data[0],data[0]+len[0],data[1],data[1]+len[1]);
    return 0;
}

/* SQLite returns a null pointer for both missing and zero-byte blobs. */
static const char *body(sqlite3_stmt *s, int col)
{
    if (sqlite3_column_type(s,col)==SQLITE_NULL) return NULL;
    return sqlite3_column_bytes(s,col) ? sqlite3_column_blob(s,col) : "";
}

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
    if (op==CZGIT_STATUS) {
        if (xy[0]!=' ' || xy[1]!=' ') { put(w,xy); put(w,path); put(w,"\n"); }
        if (disk && !indexed) { put(w,"?? "); put(w,path); put(w,"\n"); }
    }
    return 0;
}

int czgit_changes(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    char tree[48], root[CZ_PATH_MAX];
    if (czgit_tree(db,q->branch,tree) || !*tree || strcmp(tree,q->other)) return -1;
    snprintf(root,sizeof root,CZGIT_ROOT "%s",tree);
    if (sqlite3_exec(db,"CREATE TEMP TABLE disk(path TEXT PRIMARY KEY)",NULL,NULL,NULL)) return -1;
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
        " CASE WHEN ?3 THEN new ELSE (SELECT data FROM blobs WHERE hash=new) END,changed,present FROM entries";
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->branch,-1,SQLITE_STATIC);
    sqlite3_bind_int(s,2,q->op==CZGIT_CACHED);
    sqlite3_bind_int(s,3,q->op==CZGIT_LS);
    writer_t w={.skip=q->offset,.out=out};
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        if (inspect(&w,s,q->op,root)) break;
        if (out->more) break;
    }
    sqlite3_finalize(s);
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
        " SELECT path,(SELECT data FROM blobs WHERE hash=old),"
        " (SELECT data FROM blobs WHERE hash=new) FROM changed";
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->oid,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,q->other,-1,SQLITE_STATIC);
    writer_t w={.skip=q->offset,.out=out};
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        if (render(&w,(const char *)sqlite3_column_text(s,0),body(s,1),sqlite3_column_bytes(s,1),
                   body(s,2),sqlite3_column_bytes(s,2))) break;
        if (out->more) break;
    }
    sqlite3_finalize(s);
    return rc==SQLITE_DONE || (out->more && w.used) ? 0 : -1;
}
#endif
