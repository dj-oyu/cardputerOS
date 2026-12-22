/* Persistent content and directory trees for new virtual repositories.
 * All writes run inside the caller's SQLite transaction. The files and
 * blobs views retain the read interface used by diff, merge and export. */
#ifdef CZ_CZGITFS
#include "store.h"
#include <cz/crypto.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <string.h>

bool czgit_packed(sqlite3 *db)
{
    return sqlite3_table_column_metadata(db,"main","payload","root",NULL,NULL,NULL,NULL,NULL)==SQLITE_OK;
}

/* Keep lookup and status proportional to active trees. Only historical
 * commands need to enumerate roots that are no longer checked out. */
#define FILES_VIEW(name,where) \
    "CREATE VIEW " name " AS WITH RECURSIVE walk(rev,dir) AS (" \
    "SELECT rev,dir FROM snapshots " where " UNION ALL " \
    "SELECT w.rev,e.child FROM walk w JOIN edges e ON e.dir=w.dir WHERE e.child IS NOT NULL) " \
    "SELECT w.rev,d.prefix||e.name path,p.hash FROM walk w JOIN dirs d ON d.id=w.dir " \
    "JOIN edges e ON e.dir=w.dir LEFT JOIN payload p ON p.id=e.obj WHERE e.obj IS NOT NULL;"

int czgit_storage_init(sqlite3 *db)
{
    return sqlite3_exec(db,
        "CREATE TABLE rope(id INTEGER PRIMARY KEY,key BLOB UNIQUE NOT NULL,n INTEGER NOT NULL,"
        "l INTEGER,r INTEGER,bytes BLOB,refs INTEGER NOT NULL DEFAULT 0 CHECK(refs>=0));"
        "CREATE TABLE payload(id INTEGER PRIMARY KEY,hash TEXT UNIQUE NOT NULL,n INTEGER NOT NULL,"
        "root INTEGER,data BLOB,CHECK((root IS NULL)<>(data IS NULL)));"
        /* UNION ALL must visit repeated children once per occurrence. The
         * ordered subquery also works with the host's older SQLite. */
        "CREATE VIEW blobs AS SELECT hash,CASE WHEN root IS NULL THEN data ELSE "
        "(WITH RECURSIVE walk(id,pos) AS (SELECT p.root,0 UNION ALL "
        "SELECT x.l,w.pos FROM walk w JOIN rope x ON x.id=w.id WHERE x.l IS NOT NULL UNION ALL "
        "SELECT x.r,w.pos+a.n FROM walk w JOIN rope x ON x.id=w.id JOIN rope a ON a.id=x.l) "
        "SELECT CAST(group_concat(bytes,'') AS BLOB) FROM "
        "(SELECT bytes FROM walk JOIN rope USING(id) WHERE bytes IS NOT NULL ORDER BY pos)) END data FROM payload p;"
        "CREATE TRIGGER remove_blob INSTEAD OF DELETE ON blobs BEGIN DELETE FROM payload WHERE hash=old.hash; END;"
        "CREATE TRIGGER release_root AFTER DELETE ON payload WHEN old.root IS NOT NULL BEGIN "
        "UPDATE rope SET refs=refs-1 WHERE id=old.root; END;"
        "CREATE TRIGGER release_node AFTER UPDATE OF refs ON rope WHEN new.refs=0 BEGIN "
        "DELETE FROM rope WHERE id=new.id;"
        "UPDATE rope SET refs=refs-1 WHERE id=old.l;"
        "UPDATE rope SET refs=refs-1 WHERE id=old.r; END;"
        "CREATE TABLE dirs(id INTEGER PRIMARY KEY,prefix TEXT NOT NULL);"
        "CREATE TABLE edges(dir INTEGER,name TEXT,child INTEGER,obj INTEGER,PRIMARY KEY(dir,name),"
        "CHECK((child IS NULL)<>(obj IS NULL))) WITHOUT ROWID;"
        "CREATE TABLE snapshots(rev INTEGER PRIMARY KEY,dir INTEGER NOT NULL);"
        "INSERT INTO dirs VALUES(1,'');INSERT INTO snapshots VALUES(0,1);"
        "CREATE INDEX subdirs ON edges(dir,child) WHERE child IS NOT NULL;"
        "CREATE VIEW blob_sizes AS SELECT hash,n FROM payload;"
        FILES_VIEW("files","")
        FILES_VIEW("head_files","WHERE rev IN (SELECT rev FROM tips)"),
        NULL,NULL,NULL);
}

typedef struct {
    sqlite3_stmt *lookup,*insert,*retain;
} builder_t;

static int retain(builder_t *b,sqlite3_int64 id)
{
    sqlite3_stmt *s=b->retain;
    sqlite3_reset(s);
    return sqlite3_bind_int64(s,1,id) || sqlite3_step(s)!=SQLITE_DONE;
}

/* Domain separation by key length: a leaf has a 32-byte SHA-256 digest,
 * a branch has a pair of database-local child IDs. */
static sqlite3_int64 intern(builder_t *b,const u8 *data,int n,sqlite3_int64 l,sqlite3_int64 r)
{
    u8 key[32];
    if (data) cz_sha256(data,n,key);
    else for (int i=0;i<8;i++) {
        key[i]=(u64)l>>(8*i);
        key[i+8]=(u64)r>>(8*i);
    }
    sqlite3_stmt *s=b->lookup;
    sqlite3_reset(s);
    if (sqlite3_bind_blob(s,1,key,data?32:16,SQLITE_TRANSIENT)) return 0;
    int rc=sqlite3_step(s);
    sqlite3_int64 id=rc==SQLITE_ROW ? sqlite3_column_int64(s,0) : 0;
    sqlite3_reset(s);
    if (rc!=SQLITE_DONE) return id;
    s=b->insert;
    sqlite3_reset(s);
    sqlite3_clear_bindings(s);
    if (sqlite3_bind_blob(s,1,key,data?32:16,SQLITE_TRANSIENT) || sqlite3_bind_int(s,2,n) ||
        (data ? sqlite3_bind_blob(s,5,data,n,SQLITE_STATIC) :
                (sqlite3_bind_int64(s,3,l) || sqlite3_bind_int64(s,4,r))) ||
        sqlite3_step(s)!=SQLITE_DONE) return 0;
    id=sqlite3_last_insert_rowid(sqlite3_db_handle(s));
    if (!data && (retain(b,l) || retain(b,r))) return 0;
    return id;
}

#define MIN_LEAF 768
#define MAX_LEAF 3072
typedef struct { sqlite3_int64 id; int n; } part_t;

static sqlite3_int64 build(builder_t *b,const u8 *bytes,int size)
{
    part_t *parts=cz_malloc((size/MIN_LEAF+1)*sizeof *parts);
    if (!parts) return 0;
    sqlite3_int64 root=0;
    int count=0;
    /* Content-defined boundaries re-synchronize after an insertion, even
     * when an editor sends a full replacement with no edit coordinates. */
    for (int start=0;start<size;) {
        int end=start;
        u32 rolling=0;
        do {
            u32 x=(bytes[end++]+1u)*0x9e3779b9u;
            rolling=(rolling<<1)+(x^(x>>16));
        } while (end<size && end-start<MAX_LEAF && (end-start<MIN_LEAF || (rolling&1023)));
        sqlite3_int64 id=intern(b,bytes+start,end-start,0,0);
        if (!id) goto done;
        parts[count++]=(part_t){id,end-start};
        start=end;
    }
    while (count>1) {
        int k=0;
        for (int i=0;i<count;i+=2) {
            if (i+1==count) { parts[k++]=parts[i]; break; }
            int n=parts[i].n+parts[i+1].n;
            sqlite3_int64 id=intern(b,NULL,n,parts[i].id,parts[i+1].id);
            if (!id) goto done;
            parts[k++]=(part_t){id,n};
        }
        count=k;
    }
    if (!retain(b,parts[0].id)) root=parts[0].id;
done:
    cz_free(parts);
    return root;
}

/* Descend only through intersecting children. The same walker can copy a
 * byte range or path-copy an overwrite, retaining untouched subtree IDs.
 * Intervals are half-open, relative to the original root. */
typedef struct {
    sqlite3_stmt *node;
    builder_t *builder;
    u8 *dst;
    const u8 *src;
    cz_sha256_ctx *sha;
    int first,last;
} span_t;

static sqlite3_int64 visit(span_t *v,sqlite3_int64 id,int base,int size,int depth)
{
    bool changed=base<v->last && base+size>v->first;
    if (!changed && !v->sha) return id;
    sqlite3_stmt *s=v->node;
    if (depth>16 || id<=0 || sqlite3_bind_int64(s,1,id) || sqlite3_step(s)!=SQLITE_ROW ||
        sqlite3_column_int(s,0)!=size) return 0;
    sqlite3_int64 l=sqlite3_column_int64(s,1),r=sqlite3_column_int64(s,2);
    if (!l && !r) {
        if (size>MAX_LEAF || sqlite3_column_bytes(s,4)!=size) return 0;
        const u8 *bytes=sqlite3_column_blob(s,4);
        if (!bytes) return 0;
        if (changed) {
            int start=CZ_MAX(base,v->first),end=CZ_MIN(base+size,v->last);
            if (v->src) {
                memcpy(v->dst,bytes,size);
                memcpy(v->dst+(start-base),v->src+(start-v->first),end-start);
                bytes=v->dst;
            } else memcpy(v->dst+(start-v->first),bytes+(start-base),end-start);
        }
        if (v->sha) cz_sha256_update(v->sha,bytes,size);
        sqlite3_reset(s);
        if (!v->builder) return id;
        sqlite3_int64 leaf=intern(v->builder,v->dst,size,0,0);
        sqlite3_reset(v->builder->insert);
        sqlite3_clear_bindings(v->builder->insert);
        return leaf;
    }
    int left=sqlite3_column_int(s,3);
    sqlite3_reset(s);
    if (left<=0 || left>=size || l<=0 || r<=0 || l>=id || r>=id) return 0;
    sqlite3_int64 a=visit(v,l,base,left,depth+1);
    if (!a) return 0;
    sqlite3_int64 b=visit(v,r,base+left,size-left,depth+1);
    if (!b) return 0;
    return !v->builder || (l==a && r==b) ? id : intern(v->builder,NULL,size,a,b);
}

static sqlite3_int64 walk(sqlite3 *db,span_t *v,sqlite3_int64 id,int size)
{
    if (czgit_prepare(db,"SELECT x.n,x.l,x.r,a.n,x.bytes FROM rope x "
                         "LEFT JOIN rope a ON a.id=x.l WHERE x.id=?",&v->node)) return 0;
    sqlite3_int64 result=visit(v,id,0,size,0);
    czgit_done(v->node);
    return result;
}

int czgit_range(sqlite3 *db,sqlite3_int64 root,int size,int start,int len,u8 *dst)
{
    span_t span={.first=start,.last=start+len,.dst=dst};
    return walk(db,&span,root,size) ? 0 : -1;
}

static int pack(sqlite3 *db,const void *bytes,int size,const char *hash,
                span_t *edit,sqlite3_int64 *root_out)
{
    sqlite3_stmt *s=NULL;
    if (czgit_prepare(db,"SELECT root FROM payload WHERE hash=?",&s)) return -1;
    int rc=sqlite3_bind_text(s,1,hash,-1,SQLITE_STATIC) ? SQLITE_ERROR : sqlite3_step(s);
    if (rc==SQLITE_ROW && root_out) *root_out=sqlite3_column_int64(s,0);
    czgit_done(s);
    if (rc!=SQLITE_DONE) return rc==SQLITE_ROW ? 0 : -1;
    sqlite3_int64 root=0;
    if (size>=4096) {
        builder_t b={0};
        if (!czgit_prepare(db,"SELECT id FROM rope WHERE key=?",&b.lookup) &&
            !czgit_prepare(db,"INSERT INTO rope(key,n,l,r,bytes) VALUES(?,?,?,?,?)",&b.insert) &&
            !czgit_prepare(db,"UPDATE rope SET refs=refs+1 WHERE id=?",&b.retain)) {
            if (edit) {
                edit->builder=&b;
                root=walk(db,edit,*root_out,size);
                if (root && retain(&b,root)) root=0;
            } else root=build(&b,bytes,size);
        }
        czgit_done(b.lookup);
        czgit_done(b.insert);
        czgit_done(b.retain);
        if (!root) return -1;
    }
    if (czgit_prepare(db,"INSERT INTO payload(hash,n,root,data) VALUES(?,?,?,?)",&s)) return -1;
    rc=sqlite3_bind_text(s,1,hash,-1,SQLITE_STATIC) || sqlite3_bind_int(s,2,size) ||
       (root ? sqlite3_bind_int64(s,3,root) : sqlite3_bind_blob(s,4,bytes,size,SQLITE_STATIC)) ||
       sqlite3_step(s)!=SQLITE_DONE;
    czgit_done(s);
    if (root_out) *root_out=root;
    return rc ? -1 : 0;
}

int czgit_pack(sqlite3 *db,const void *bytes,int size,const char *hash)
{
    return pack(db,bytes,size,hash,NULL,NULL);
}

/* Hash the resulting byte stream first. A duplicate payload needs no
 * writes. Otherwise revisit just the edited paths with one scratch leaf. */
sqlite3_int64 czgit_overwrite(sqlite3 *db,sqlite3_int64 root,int size,int first,int last,
                              const u8 *data,char hash[65])
{
    cz_sha256_ctx ctx;
    u8 digest[32];
    span_t span={.first=first,.last=last,.src=data,.sha=&ctx,.dst=cz_malloc(MAX_LEAF)};
    if (!span.dst) return 0;
    cz_sha256_init(&ctx);
    if (!walk(db,&span,root,size)) root=0;
    else {
        cz_sha256_final(&ctx,digest);
        czgit_hex(digest,hash);
        span.sha=NULL;
        if (pack(db,NULL,size,hash,&span,&root)) root=0;
    }
    cz_free(span.dst);
    return root;
}

/* Only IDs allocated by this commit are mutable. Siblings keep their
 * original child IDs; a second edit in the same directory reuses the copy. */
static int sql(sqlite3 *db,const char *fmt,...)
{
    va_list ap;
    va_start(ap,fmt);
    char *query=sqlite3_vmprintf(fmt,ap);
    va_end(ap);
    if (!query) return -1;
    int rc=sqlite3_exec(db,query,NULL,NULL,NULL);
    sqlite3_free(query);
    return rc ? -1 : 0;
}

static sqlite3_int64 number(sqlite3 *db,const char *fmt,...)
{
    va_list ap;
    va_start(ap,fmt);
    char *query=sqlite3_vmprintf(fmt,ap);
    va_end(ap);
    if (!query) return -1;
    sqlite3_stmt *s=NULL;
    sqlite3_int64 result=-1;
    if (!sqlite3_prepare_v2(db,query,-1,&s,NULL)) {
        int rc=sqlite3_step(s);
        if (rc==SQLITE_ROW) result=sqlite3_column_int64(s,0);
        else if (rc==SQLITE_DONE) result=0;
    }
    sqlite3_finalize(s);
    sqlite3_free(query);
    return result;
}

static sqlite3_int64 clone_dir(sqlite3 *db,sqlite3_int64 old,const char *prefix)
{
    if (sql(db,"INSERT INTO dirs(prefix) VALUES(%Q)",prefix)) return -1;
    sqlite3_int64 id=sqlite3_last_insert_rowid(db);
    if (old && sql(db,"INSERT INTO edges SELECT %lld,name,child,obj FROM edges WHERE dir=%lld",id,old))
        return -1;
    return id;
}

static int edit(sqlite3 *db,sqlite3_int64 root,const char *path,const char *hash)
{
    char buf[CZ_PATH_MAX];
    if (strlcpy(buf,path,sizeof buf)>=sizeof buf) return -1;
    sqlite3_int64 dir=root;
    char *name=buf,*slash;
    while ((slash=strchr(name,'/'))) {
        *slash=0;
        sqlite3_int64 child=number(db,"SELECT coalesce(child,-1) FROM edges WHERE dir=%lld AND name=%Q",dir,name);
        if (child<0 || (!child && !hash)) return -1;
        if (child<root) {
            char prefix[CZ_PATH_MAX];
            size_t n=slash-buf+1;
            memcpy(prefix,path,n);
            prefix[n]=0;
            child=clone_dir(db,child,prefix);
            if (child<1 || sql(db,"INSERT OR REPLACE INTO edges(dir,name,child) VALUES(%lld,%Q,%lld)",
                              dir,name,child)) return -1;
        }
        dir=child;
        name=slash+1;
    }
    if (!hash) {
        if (sql(db,"DELETE FROM edges WHERE dir=%lld AND name=%Q AND obj IS NOT NULL",dir,name)) return -1;
        if (!sqlite3_changes(db)) return 0;
        /* Remove empty copies up to the first nonempty parent. No node
         * older than this root may be touched by an ordinary commit. */
        while (dir>root) {
            sqlite3_int64 parent=number(db,"SELECT dir FROM edges WHERE child=%lld AND dir>=%lld "
                                        "AND NOT EXISTS(SELECT 1 FROM edges WHERE dir=%lld)",dir,root,dir);
            if (parent<0) return -1;
            if (!parent) break;
            if (sql(db,"DELETE FROM edges WHERE dir=%lld AND child=%lld;DELETE FROM dirs WHERE id=%lld",
                    parent,dir,dir)) return -1;
            dir=parent;
        }
        return 1;
    }
    sqlite3_int64 obj=number(db,"SELECT id FROM payload WHERE hash=%Q",hash);
    if (obj<1 || sql(db,"INSERT INTO edges(dir,name,obj) VALUES(%lld,%Q,%lld) "
                      "ON CONFLICT(dir,name) DO UPDATE SET obj=excluded.obj "
                      "WHERE edges.obj IS NOT NULL AND edges.obj<>excluded.obj",dir,name,obj)) return -1;
    return sqlite3_changes(db) ? 1 : 0;
}

int czgit_snapshot_tree(sqlite3 *db,const char *branch,bool staged,const char *path,const char *hash)
{
    sqlite3_int64 old=number(db,"SELECT dir FROM snapshots JOIN tips USING(rev) WHERE name=%Q",branch);
    if (old<1) return -1;
    sqlite3_int64 root=clone_dir(db,old,"");
    if (root<1) return -1;
    int changed=0;
    if (staged) {
        sqlite3_stmt *s;
        if (sqlite3_prepare_v2(db,"SELECT path,hash FROM staged WHERE branch=? ORDER BY hash IS NOT NULL,path",
                               -1,&s,NULL)) return -1;
        int rc=sqlite3_bind_text(s,1,branch,-1,SQLITE_STATIC);
        if (!rc) while ((rc=sqlite3_step(s))==SQLITE_ROW) {
            const char *p=(const char *)sqlite3_column_text(s,0);
            const char *h=(const char *)sqlite3_column_text(s,1);
            if (!p || (!h && sqlite3_column_type(s,1)!=SQLITE_NULL)) break;
            int result=edit(db,root,p,h);
            if (result<0) break;
            changed|=result;
        }
        sqlite3_finalize(s);
        if (rc!=SQLITE_DONE || czgit_exec(db,"DELETE FROM staged WHERE branch=?",branch)) return -1;
    } else changed=edit(db,root,path,hash);
    if (changed<0 || sql(db,"INSERT INTO snapshots SELECT min(id),%lld FROM revisions",root)) return -1;
    return changed;
}

/* Validate the graphs before traversing either recursive compatibility
 * view. Children of a rope precede their parent. Directory prefixes must
 * grow at each edge, even between versions that share subtrees. */
int czgit_storage_check(sqlite3 *db)
{
    return czgit_exec(db,"SELECT 1 FROM revisions r LEFT JOIN snapshots s ON s.rev=r.id "
                       "LEFT JOIN dirs d ON d.id=s.dir WHERE d.id IS NULL OR d.prefix<>'' LIMIT 1") ||
           czgit_exec(db,"SELECT 1 FROM snapshots WHERE rev NOT IN (SELECT id FROM revisions) LIMIT 1") ||
           czgit_exec(db,"SELECT 1 FROM edges e LEFT JOIN dirs d ON d.id=e.dir LEFT JOIN dirs c ON c.id=e.child "
                       "WHERE d.id IS NULL OR (e.child IS NOT NULL AND (c.id IS NULL OR "
                       "c.prefix<>d.prefix||e.name||'/')) OR e.obj NOT IN (SELECT id FROM payload) LIMIT 1") ||
           czgit_exec(db,"SELECT 1 FROM payload p LEFT JOIN rope r ON p.root=r.id "
                       "WHERE p.n NOT BETWEEN 0 AND 262144 OR (p.root IS NOT NULL AND p.n IS NOT r.n) LIMIT 1") ||
           czgit_exec(db,"WITH refs(id) AS (SELECT root FROM payload WHERE root IS NOT NULL "
                       "UNION ALL SELECT l FROM rope WHERE l IS NOT NULL UNION ALL SELECT r FROM rope WHERE r IS NOT NULL),"
                       "counts AS (SELECT id,count(*) n FROM refs GROUP BY id) "
                       "SELECT 1 FROM rope x LEFT JOIN counts c USING(id) LEFT JOIN rope a ON a.id=x.l "
                       "LEFT JOIN rope b ON b.id=x.r WHERE x.refs IS NOT c.n OR x.refs<1 OR "
                       "(x.bytes IS NULL AND (x.l>=x.id OR x.r>=x.id OR x.n IS NOT a.n+b.n)) OR "
                       "(x.bytes IS NOT NULL AND (x.l IS NOT NULL OR x.r IS NOT NULL OR x.n<>length(x.bytes))) LIMIT 1");
}

int czgit_prune_dirs(sqlite3 *db)
{
    return sqlite3_exec(db,
        "WITH RECURSIVE live(id) AS (SELECT dir FROM snapshots UNION "
        "SELECT child FROM edges JOIN live ON dir=id WHERE child IS NOT NULL) "
        "DELETE FROM dirs WHERE id NOT IN live;"
        "DELETE FROM edges WHERE dir NOT IN (SELECT id FROM dirs);",NULL,NULL,NULL);
}
#endif
