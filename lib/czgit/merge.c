#ifdef CZ_CZGIT
#include "resolve.h"
#include <cz/mem.h>
#include <cz/utf8.h>
#include <stdio.h>
#include <string.h>

/* Keep original bytes (including CRLF and a missing final LF). Only the
 * changed middle needs an LCS. Two bits per cell bound scratch to 1 MiB. */
#define MAX_LINES 16384
#define MAX_CELLS (4*1024*1024)
typedef struct { const char **at; int n; } lines_t;
typedef struct { int start, end; const char *data; int len; } edit_t;

static int split_bytes(lines_t *l,const char *p,int n)
{
    int count=0;
    for (int i=0;i<n;i++) if (p[i]=='\n' || i==n-1) count++;
    if (count>MAX_LINES) return -2;
    l->at=cz_malloc((count+1)*sizeof *l->at);
    if (!l->at) return -1;
    l->at[0]=p;
    for (int i=0;i<n;i++) if (p[i]=='\n' || i==n-1) l->at[++l->n]=p+i+1;
    return 0;
}

static int split(lines_t *l, sqlite3_stmt *s, int col)
{
    const char *p=sqlite3_column_blob(s,col);
    int n=sqlite3_column_bytes(s,col);
    if (sqlite3_column_type(s,col)!=SQLITE_BLOB || n>CZGIT_FILE_LIMIT || (n && !p)) return -1;
    if (!n) p="";
    if (memchr(p,0,n) || !cz_utf8_validate(p,n)) return -2;
    return split_bytes(l,p,n);
}

static bool equal(lines_t a, int i, lines_t b, int j)
{
    int n=a.at[i+1]-a.at[i];
    return n==b.at[j+1]-b.at[j] && !memcmp(a.at[i],b.at[j],n);
}

/* Statistics need only the last row, merge and blame also need the path. */
static void lcs(lines_t a,lines_t b,int lo,int x,int y,u16 *row,u8 *moves)
{
    int width=y-lo;
    for (int i=x-1;i>=lo;i--) {
        int diag=0;
        for (int j=y-1;j>=lo;j--) {
            int k=j-lo, prev=row[k], pos=(i-lo)*width+k;
            int move=0;
            if (equal(a,i,b,j)) row[k]=diag+1;
            else if (prev>=row[k+1]) move=1;
            else { move=2; row[k]=row[k+1]; }
            if (moves) moves[pos/4]|=move<<((pos%4)*2);
            diag=prev;
        }
    }
}

int czgit_matching_lines(const char *left,int n,const char *right,int m)
{
    lines_t a={0},b={0};
    int result=-1;
    if (split_bytes(&a,left,n) || split_bytes(&b,right,m) || a.n*b.n>MAX_CELLS) goto done;
    u16 *row=cz_calloc(b.n+1,sizeof *row);
    if (row) {
        lcs(a,b,0,a.n,b.n,row,NULL);
        result=row[0];
        cz_free(row);
    }
done:
    cz_free(a.at);
    cz_free(b.at);
    return result;
}

/* A minimal insert/delete script in half-open base coordinates. */
static edit_t *changes(lines_t a, lines_t b)
{
    int lo=0, x=a.n, y=b.n;
    while (lo<x && lo<y && equal(a,lo,b,lo)) lo++;
    while (x>lo && y>lo && equal(a,x-1,b,y-1)) { x--; y--; }
    int width=y-lo, cells=width*(x-lo);
    if (cells>MAX_CELLS) return NULL;
    u8 *moves=cz_calloc(1,1+cells/4);
    u16 *row=cz_calloc(width+1,sizeof *row);
    /* Each edit consumes a base line or precedes a distinct match,
     * except a possible trailing insertion. Reserve a sentinel too. */
    edit_t *list=cz_malloc((x-lo+2)*sizeof *list);
    if (!moves || !row || !list) { cz_free(list); list=NULL; goto done; }
    lcs(a,b,lo,x,y,row,moves);
    int i=lo, j=lo, count=0;
    while (i<x || j<y) {
        int start=i, from=j;
        while (i<x || j<y) {
            int pos=(i-lo)*width+j-lo;
            int move=i==x ? 2 : j==y ? 1 : (moves[pos/4]>>((pos%4)*2))&3;
            if (!move) break;
            if (move==1) i++; else j++;
        }
        /* Keep equal-length replacements line-sized. Two sides may
         * share one edit but differ in which neighbouring lines changed. */
        if (i-start==j-from) {
            for (int k=0;k<i-start;k++)
                list[count++]=(edit_t){start+k,start+k+1,b.at[from+k],b.at[from+k+1]-b.at[from+k]};
        } else {
            list[count++]=(edit_t){start,i,b.at[from],b.at[j]-b.at[from]};
        }
        if (i<x && j<y) { i++; j++; }
    }
    list[count]=(edit_t){.start=MAX_LINES+1};
done:
    cz_free(row);
    cz_free(moves);
    return list;
}

/* Replay matching lines along the first-parent chain. The two blob
 * columns stay valid for the duration of each edit script. */
int czgit_blame(sqlite3 *db,const char *oid,const char *path,czgit_reply_t *out)
{
    sqlite3_stmt *s;
    const char *sql=
#ifdef CZ_CZGITFS
        czgit_packed(db) ?
        "WITH RECURSIVE chain(id) AS (SELECT id FROM revisions WHERE oid=?1 UNION "
        "SELECT parent FROM chain JOIN revisions USING(id) WHERE parent>id),"
        "versions AS MATERIALIZED (SELECT r.id,r.parent,r.oid,cz_at(r.id,?2) hash FROM chain JOIN revisions r USING(id)),"
        "edits AS MATERIALIZED (SELECT v.oid,v.hash,p.hash old FROM versions v LEFT JOIN versions p "
        "ON p.id=v.parent WHERE v.hash IS NOT NULL AND (v.hash IS NOT p.hash OR v.oid=?1) ORDER BY v.id DESC) "
        "SELECT oid,coalesce((SELECT data FROM blobs WHERE hash=e.old),x''),"
        "(SELECT data FROM blobs WHERE hash=e.hash),oid=?1 FROM edits e" :
#endif
        "WITH RECURSIVE chain(id) AS (SELECT id FROM revisions WHERE oid=?1 UNION "
        "SELECT parent FROM chain JOIN revisions USING(id) WHERE parent>id) "
        "SELECT r.oid,coalesce(a.data,x''),b.data,r.oid=?1 FROM chain JOIN revisions r USING(id) "
        "JOIN files f ON f.rev=r.id AND f.path=?2 JOIN blobs b ON b.hash=f.hash "
        "LEFT JOIN files old ON old.rev=r.parent AND old.path=f.path LEFT JOIN blobs a ON a.hash=old.hash "
        "ORDER BY r.id DESC";
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,oid,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,path,-1,SQLITE_STATIC);
    typedef struct { char id[11]; } origin_t;
    origin_t *orig=NULL;
    int count=0,rc;
    bool found=false;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        lines_t a={0},b={0};
        edit_t *list=NULL;
        origin_t *next=NULL;
        bool ok=false;
        if (split(&a,s,1) || split(&b,s,2) || (a.n && a.n!=count) ||
            !(list=changes(a,b)) || !(next=cz_calloc(b.n+1,sizeof *next))) goto release;
        int i=0,j=0;
        for (edit_t *e=list;e->start<=a.n;e++) {
            while (i<e->start) next[j++]=orig[i++];
            i=e->end;
            while (j<b.n && b.at[j]<e->data+e->len)
                strlcpy(next[j++].id,(const char *)sqlite3_column_text(s,0),11);
        }
        while (i<a.n) next[j++]=orig[i++];
        if (j!=b.n) goto release;
        if (sqlite3_column_int(s,3)) {
            for (int k=0;k<b.n && !out->more;k++) {
                int n=b.at[k+1]-b.at[k];
                if (n && b.at[k][n-1]=='\n') n--;
                if (czgit_line(out,"%s %d %.*s\n",next[k].id,k+1,n,b.at[k])) goto release;
            }
            found=true;
        }
        cz_free(orig);
        orig=next; next=NULL; count=j;
        ok=true;
release:
        cz_free(next); cz_free(list); cz_free(a.at); cz_free(b.at);
        if (!ok) break;
    }
    cz_free(orig);
    sqlite3_finalize(s);
    if (!found || rc!=SQLITE_DONE) {
        strcpy(out->error,"Missing file, binary or blame limit exceeded");
        return -1;
    }
    return 0;
}

/* Extend both scripts over the same base interval. The unedited prefix
 * and suffix are byte-identical to the corresponding base lines. */
static fragment_t portion(lines_t base, int start, int end, edit_t *first, edit_t *last)
{
    const char *p=first->data-(base.at[first->start]-base.at[start]);
    const char *q=last->data+last->len+(base.at[end]-base.at[last->end]);
    return (fragment_t){p,(int)(q-p)};
}

static int combine(sqlite3 *db, sqlite3_stmt *s, char hash[65], char **result, resolution_t *res)
{
    lines_t l[3]={0};
    edit_t *left=NULL,*right=NULL;
    char *buf=NULL;
    int rc=-1;
    for (int i=0;i<3;i++) {
        int status=split(&l[i],s,i);
        if (status) { rc=status; goto done; }
    }
    lines_t base=l[0];
    left=changes(base,l[1]);
    right=changes(base,l[2]);
    buf=cz_malloc(CZGIT_FILE_LIMIT);
    if (!left || !right || !buf) goto done;
    edit_t *a=left,*b=right;
    int at=0, used=0;
    while (a->start<=base.n || b->start<=base.n) {
        bool first=a->start<b->start || (a->start==b->start && a->end<=b->end);
        edit_t *next=first ? a : b;
        int start=next->start, end=next->end;
        fragment_t pick={next->data,next->len};
        if (end>(first ? b : a)->start || (a->start==b->start && a->end==b->end)) {
            edit_t *x=a++, *y=b++;
            if (y->end>end) end=y->end;
            if (x->end>end) end=x->end;
            while (a->start<end || b->start<end) {
                edit_t *more=a->start<end ? a++ : b++;
                if (more->end>end) end=more->end;
            }
            fragment_t old={base.at[start],(int)(base.at[end]-base.at[start])};
            fragment_t ours=portion(base,start,end,x,a-1), theirs=portion(base,start,end,y,b-1);
            if (ours.len==theirs.len && !memcmp(ours.data,theirs.data,ours.len)) pick=ours;
            else if (czgit_choice(res,start+1,old,ours,theirs,&pick)) goto done;
        } else if (first) a++;
        else b++;
        int gap=base.at[start]-base.at[at];
        if (used+gap+pick.len>CZGIT_FILE_LIMIT) goto done;
        memcpy(buf+used,base.at[at],gap);
        memcpy(buf+used+gap,pick.data,pick.len);
        used+=gap+pick.len;
        at=end;
    }
    int tail=base.at[base.n]-base.at[at];
    if (used+tail>CZGIT_FILE_LIMIT) goto done;
    memcpy(buf+used,base.at[at],tail);
    rc=czgit_blob(db,buf,used+tail,hash);
    if (!rc && result) {
        *result=buf;
        buf=NULL;
        rc=used+tail;
    }
done:
    for (int i=0;i<3;i++) cz_free(l[i].at);
    cz_free(left);
    cz_free(right);
    cz_free(buf);
    return rc;
}

/* Overlay unstaged edits on the new worktree only. Neither the local
 * bytes nor their combined result belong in the commit. The VFS keeps
 * the combined result in its working overlay. */
int czgit_merge_local(sqlite3 *db, const char *path, char before[65], char after[65],
                      char **result, resolution_t *res)
{
    char *local;
    int size=czgit_read_bytes(path,&local,res->out);
    if (size<0) return -1;
    sqlite3_stmt *s=NULL;
    int rc=-1;
    if (!sqlite3_prepare_v2(db,"SELECT a.data,?1,b.data FROM blobs a,blobs b WHERE a.hash=?2 AND b.hash=?3",
                            -1,&s,NULL) &&
        !sqlite3_bind_blob(s,1,local,size,SQLITE_STATIC) &&
        !sqlite3_bind_text(s,2,before,-1,SQLITE_TRANSIENT) &&
        !sqlite3_bind_text(s,3,after,-1,SQLITE_TRANSIENT) &&
        sqlite3_step(s)==SQLITE_ROW) {
        res->path=path;
        res->layer="unstaged";
        rc=combine(NULL,s,after,result,res);
        if (rc>=0) czgit_blob(NULL,local,size,before);
    }
    sqlite3_finalize(s);
    cz_free(local);
    return rc;
}

/* NULL is an absent path. Resolve trivial cases before inspecting any bytes. */
static bool same(const char *a, const char *b)
{
    return a && b ? !strcmp(a,b) : a==b;
}

static int reconcile(sqlite3 *db, const char *base, const char *ours, const char *theirs,
                     char hash[65], const char **result, resolution_t *res)
{
    if (same(ours,base) || same(ours,theirs)) { *result=theirs; return 0; }
    if (same(theirs,base)) { *result=ours; return 0; }
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT (SELECT data FROM blobs WHERE hash=?),"
                              "(SELECT data FROM blobs WHERE hash=?),(SELECT data FROM blobs WHERE hash=?)",
                              -1,&s,NULL)) return -1;
    const char *ids[]={base,ours,theirs};
    for (int i=0;i<3;i++) sqlite3_bind_text(s,i+1,ids[i],-1,SQLITE_STATIC);
    int rc=-1;
    if (sqlite3_step(s)==SQLITE_ROW) {
        rc=base && ours && theirs ? combine(db,s,hash,NULL,res) : -2;
        *result=hash;
        if (rc==-2) {
            fragment_t f[3]={0}, pick;
            for (int i=0;i<3;i++) if (ids[i]) {
                if (sqlite3_column_type(s,i)!=SQLITE_BLOB) goto done;
                f[i].data=sqlite3_column_blob(s,i);
                f[i].len=sqlite3_column_bytes(s,i);
                if (!f[i].data && f[i].len) goto done;
                if (!f[i].len) f[i].data="";
            }
            rc=czgit_choice(res,0,f[0],f[1],f[2],&pick);
            if (!rc) *result=pick.data==f[1].data ? ours : theirs;
        }
    }
done:
    sqlite3_finalize(s);
    return rc;
}

int czgit_resolve_delta(sqlite3 *db, resolution_t *res)
{
    sqlite3_stmt *s;
    if (czgit_exec(db,"CREATE TEMP TABLE IF NOT EXISTS resolved AS SELECT * FROM delta WHERE 0") ||
        czgit_exec(db,"DELETE FROM resolved") ||
        sqlite3_prepare_v2(db,"SELECT path,base,hash,idx,work FROM delta LEFT JOIN current USING(path) "
                              "WHERE base IS NOT hash ORDER BY path",-1,&s,NULL)) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *v[5],*index,*work=NULL;
        char ih[65],wh[65];
        for (int i=0;i<5;i++) v[i]=(const char *)sqlite3_column_text(s,i);
        res->path=v[0];
        res->layer=same(v[3],v[4]) ? "tree" : "index";
        if (reconcile(db,v[1],v[2],v[3],ih,&index,res)) break;
        res->layer="work";
        if (!same(v[3],v[4]) && reconcile(db,v[1],v[2],v[4],wh,&work,res)) break;
        if (same(v[3],v[4])) work=index;
        if (czgit_exec(db,"INSERT INTO resolved VALUES(?,?,?,?)",v[0],v[2],index,work)) break;
    }
    sqlite3_finalize(s);
    if (rc!=SQLITE_DONE) return -1;
    return czgit_exec(db,"INSERT OR REPLACE INTO delta SELECT * FROM resolved");
}
#endif
