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

/* A node is owned once by default. Only additional incoming edges take
 * space in shared. Process the two child edges separately even for l==r. */
#define RELEASE(ID) \
    "DELETE FROM nodes WHERE id=" ID " AND NOT EXISTS(SELECT 1 FROM shared WHERE id=" ID ");" \
    "DELETE FROM shared WHERE id=" ID " AND extra=1;" \
    "UPDATE shared SET extra=extra-1 WHERE id=" ID ";"

int czgit_storage_init(sqlite3 *db)
{
    return sqlite3_exec(db,
        "CREATE TABLE nodes(id INTEGER PRIMARY KEY,key BLOB,n INTEGER NOT NULL,"
        "l INTEGER,r INTEGER,bytes BLOB);"
        "CREATE UNIQUE INDEX leaves ON nodes(key) WHERE key IS NOT NULL;"
        "CREATE TABLE shared(id INTEGER PRIMARY KEY,extra INTEGER NOT NULL CHECK(extra>0));"
        /* The scalar is unused for range reads. A LEFT JOIN here forces
         * SQLite to materialize the view on every child lookup. */
        "CREATE VIEW rope AS SELECT id,key,n,l,r,bytes,1+ifnull("
        "(SELECT extra FROM shared WHERE id=x.id),0) refs FROM nodes x;"
        "CREATE TABLE payload(id INTEGER PRIMARY KEY,hash TEXT NOT NULL,n INTEGER NOT NULL,"
        "root INTEGER,data BLOB,CHECK((root IS NULL)<>(data IS NULL)));"
        "CREATE INDEX payload_prefix ON payload(substr(hash,1,8));"
        "CREATE TRIGGER unique_payload BEFORE INSERT ON payload WHEN EXISTS("
        "SELECT 1 FROM payload WHERE substr(hash,1,8)=substr(new.hash,1,8) AND hash=new.hash) "
        "BEGIN SELECT raise(ABORT,'duplicate payload'); END;"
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
        RELEASE("old.root") "END;"
        "CREATE TRIGGER release_node AFTER DELETE ON nodes WHEN old.l IS NOT NULL BEGIN "
        RELEASE("old.l") RELEASE("old.r") "END;"
        "CREATE TABLE dirs(id INTEGER PRIMARY KEY,prefix TEXT NOT NULL);"
        "CREATE TABLE edges(dir INTEGER,name TEXT,child INTEGER,obj INTEGER,PRIMARY KEY(dir,name),"
        "CHECK((child IS NULL)<>(obj IS NULL))) WITHOUT ROWID;"
        "CREATE TABLE snapshots(rev INTEGER PRIMARY KEY,dir INTEGER NOT NULL);"
        "INSERT INTO dirs VALUES(1,'');INSERT INTO snapshots VALUES(0,1);"
        /* The primary key already groups each directory's children.
         * Avoid maintaining a second B-tree on each path copy. */
        "CREATE VIEW blob_sizes AS SELECT hash,n FROM payload;"
        FILES_VIEW("files","")
        FILES_VIEW("head_files","WHERE rev IN (SELECT rev FROM tips)"),
        NULL,NULL,NULL);
}

typedef struct {
    sqlite3_stmt *lookup,*insert,*retain,*branch;
    /* Newly interned IDs are consecutive inside one build. Each fresh
     * node consumes its implicit first reference at its first retain. */
    bool sparse;
    sqlite3_int64 first;
    u8 fresh[128];
} builder_t;

static int retain(builder_t *b,sqlite3_int64 id)
{
    if (b->first && id>=b->first) {
        unsigned i=(unsigned)(id-b->first);
        if (i>=sizeof b->fresh*8) return 1;
        u8 bit=(u8)(1u<<(i%8));
        if (b->fresh[i/8]&bit) {
            b->fresh[i/8]&=(u8)~bit;
            return 0;
        }
    }
    sqlite3_stmt *s=b->retain;
    sqlite3_reset(s);
    return sqlite3_bind_int64(s,1,id) || sqlite3_step(s)!=SQLITE_DONE;
}

/* Leaves use a 32-byte digest. Legacy branches store the child pair
 * as a 16-byte key. Sparse stores compare the two integer columns. */
static sqlite3_int64 intern(builder_t *b,const u8 *data,int n,sqlite3_int64 l,sqlite3_int64 r)
{
    u8 key[32];
    if (data) cz_sha256(data,n,key);
    else if (!b->sparse) for (int i=0;i<8;i++) {
        key[i]=(u64)l>>(8*i);
        key[i+8]=(u64)r>>(8*i);
    }
    bool pair=!data && b->sparse;
    sqlite3_stmt *s=pair ? b->branch : b->lookup;
    sqlite3_reset(s);
    if (pair) {
        if (sqlite3_bind_int64(s,1,l) || sqlite3_bind_int64(s,2,r)) return 0;
    } else if (sqlite3_bind_blob(s,1,key,data?32:16,SQLITE_TRANSIENT)) return 0;
    int rc=sqlite3_step(s);
    sqlite3_int64 id=rc==SQLITE_ROW ? sqlite3_column_int64(s,0) : 0;
    sqlite3_reset(s);
    if (rc!=SQLITE_DONE) return id;
    s=b->insert;
    sqlite3_reset(s);
    sqlite3_clear_bindings(s);
    if ((!pair && sqlite3_bind_blob(s,1,key,data?32:16,SQLITE_TRANSIENT)) || sqlite3_bind_int(s,2,n) ||
        (data ? sqlite3_bind_blob(s,5,data,n,SQLITE_STATIC) :
                (sqlite3_bind_int64(s,3,l) || sqlite3_bind_int64(s,4,r))) ||
        sqlite3_step(s)!=SQLITE_DONE) return 0;
    id=sqlite3_last_insert_rowid(sqlite3_db_handle(s));
    if (b->sparse) {
        if (!b->first) b->first=id;
        if (id<b->first || id-b->first>=(sqlite3_int64)sizeof b->fresh*8) return 0;
        unsigned i=(unsigned)(id-b->first);
        b->fresh[i/8]|=(u8)(1u<<(i%8));
    }
    if (!data && (retain(b,l) || retain(b,r))) return 0;
    return id;
}

#define MIN_LEAF 768
/* Keep reading the original 3 KiB leaves. Split new content earlier to
 * bound the bytes copied on a localized overwrite. */
#define MAX_LEAF 3072
#define SPLIT_LIMIT 928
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
        } while (end<size && end-start<SPLIT_LIMIT && (end-start<MIN_LEAF || (rolling&127)));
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

/* A hash pass records a frontier of reusable, complete subtrees and
 * individual leaves needing edits (weight 0). Weight counts leaves, not
 * bytes. This is the same left-to-right pairing as build(). */
typedef struct { sqlite3_int64 id; int n,weight; } piece_t;
typedef struct {
    sqlite3_stmt *node;
    u8 *dst;
    int first,last;
    const czgit_edits_t *edits;
    const u8 *data;
    cz_sha256_ctx sha;
    bool verify;
    piece_t *pieces;
    int count,limit;
} span_t;

static bool overlay(span_t *v,int base,int size)
{
    const czgit_edits_t *e=v->edits;
    unsigned lo=0,hi=e->count;
    while (lo<hi) {
        unsigned mid=(lo+hi)/2;
        if (e->items[mid].end<=(unsigned)base) lo=mid+1;
        else hi=mid;
    }
    bool changed=false;
    for (;lo<e->count;lo++) {
        czgit_extent_t x=e->items[lo];
        if ((int)x.start>=base+size) break;
        int a=CZ_MAX(base,(int)x.start),b=CZ_MIN(base+size,(int)x.end);
        memcpy(v->dst+(a-base),v->data+x.offset+(a-x.start),b-a);
        changed=true;
    }
    return changed;
}

static bool visit(span_t *v,sqlite3_int64 id,int base,int size,int depth)
{
    if (!v->edits && (base>=v->last || base+size<=v->first)) return true;
    sqlite3_stmt *s=v->node;
    if (depth>16 || id<=0 || sqlite3_bind_int64(s,1,id) || sqlite3_step(s)!=SQLITE_ROW ||
        sqlite3_column_int(s,0)!=size) return false;
    sqlite3_int64 l=sqlite3_column_int64(s,1),r=sqlite3_column_int64(s,2);
    if (!l && !r) {
        if (size>MAX_LEAF || sqlite3_column_bytes(s,4)!=size) return false;
        const u8 *bytes=sqlite3_column_blob(s,4);
        if (!bytes) return false;
        if (v->verify) cz_sha256_update(&v->sha,bytes,size);
        else if (v->edits) {
            if (v->count>=v->limit) return false;
            memcpy(v->dst,bytes,size);
            bool dirty=overlay(v,base,size);
            if (size<MIN_LEAF && base+size==v->first && v->last>v->first) dirty=true;
            v->pieces[v->count++]=(piece_t){id,size,dirty ? 0 : 1};
            cz_sha256_update(&v->sha,v->dst,size);
        } else {
            int start=CZ_MAX(base,v->first),end=CZ_MIN(base+size,v->last);
            memcpy(v->dst+(start-v->first),bytes+(start-base),end-start);
        }
        sqlite3_reset(s);
        return true;
    }
    int left=sqlite3_column_int(s,3);
    sqlite3_reset(s);
    if (left<=0 || left>=size || l<=0 || r<=0 || l>=id || r>=id) return false;
    int i=v->count;
    if (!visit(v,l,base,left,depth+1) || !visit(v,r,base+left,size-left,depth+1)) return false;
    if (v->count==i+2 && v->pieces[i].weight && v->pieces[i].weight==v->pieces[i+1].weight) {
        v->pieces[i]=(piece_t){id,size,2*v->pieces[i].weight};
        v->count--;
    }
    return true;
}

static bool walk(sqlite3 *db,span_t *v,sqlite3_int64 id,int size)
{
    if (czgit_prepare(db,"SELECT x.n,x.l,x.r,a.n,x.bytes FROM rope x "
                         "LEFT JOIN rope a ON a.id=x.l WHERE x.id=?",&v->node)) return false;
    bool result=visit(v,id,0,size,0);
    czgit_done(v->node);
    return result;
}

int czgit_range(sqlite3 *db,sqlite3_int64 root,int size,int start,int len,u8 *dst)
{
    span_t span={.first=start,.last=start+len,.dst=dst};
    return walk(db,&span,root,size) ? 0 : -1;
}

/* fsck must hash every logical occurrence, even for duplicate child
 * IDs. Keep only the cursor and SHA state, not a concatenated blob. */
int czgit_check_payloads(sqlite3 *db)
{
    sqlite3_stmt *rows;
    if (sqlite3_prepare_v2(db,"SELECT hash,n,root,data FROM payload",-1,&rows,NULL)) return -1;
    span_t v={.verify=true};
    if (sqlite3_prepare_v2(db,"SELECT x.n,x.l,x.r,a.n,x.bytes FROM rope x "
                         "LEFT JOIN rope a ON a.id=x.l WHERE x.id=?",-1,&v.node,NULL)) {
        sqlite3_finalize(rows);
        return -1;
    }
    int rc;
    while ((rc=sqlite3_step(rows))==SQLITE_ROW) {
        const u8 *hash=sqlite3_column_text(rows,0);
        int n=sqlite3_column_int(rows,1);
        if (!hash || sqlite3_column_bytes(rows,0)!=64 || n<0 || n>CZGIT_FILE_LIMIT) break;
        u8 digest[32];
        char hex[65];
        if (sqlite3_column_type(rows,2)!=SQLITE_NULL) {
            v.last=n;
            cz_sha256_init(&v.sha);
            if (!n || !visit(&v,sqlite3_column_int64(rows,2),0,n,0)) break;
            cz_sha256_final(&v.sha,digest);
        } else {
            if (sqlite3_column_type(rows,3)!=SQLITE_BLOB || sqlite3_column_bytes(rows,3)!=n) break;
            const u8 *data=sqlite3_column_blob(rows,3);
            if (n && !data) break;
            cz_sha256(n ? data : (const u8 *)"",n,digest);
        }
        czgit_hex(digest,hex);
        if (memcmp(hash,hex,64)) break;
    }
    sqlite3_finalize(v.node);
    sqlite3_finalize(rows);
    return rc==SQLITE_DONE ? 0 : -1;
}

static bool join_pair(builder_t *b,piece_t *left,piece_t right)
{
    left->n+=right.n;
    left->weight+=right.weight;
    left->id=intern(b,NULL,left->n,left->id,right.id);
    return left->id!=0;
}

/* Grow a short final leaf to MIN_LEAF, then group appended bytes into
 * bounded leaves. Carry equal weights, then fold the right fringe. */
static sqlite3_int64 rebuild(builder_t *b,span_t *v)
{
    piece_t stack[17];
    int top=0,base=0;
    for (int i=0;i<v->count || base<v->last;i++) {
        piece_t x=i<v->count ? v->pieces[i] : (piece_t){0};
        if (!x.weight) {
            if (x.id) {
                sqlite3_stmt *s=v->node;
                if (sqlite3_bind_int64(s,1,x.id) || sqlite3_step(s)!=SQLITE_ROW ||
                    sqlite3_column_bytes(s,0)!=x.n) return 0;
                const void *data=sqlite3_column_blob(s,0);
                if (!data) return 0;
                memcpy(v->dst,data,x.n);
                sqlite3_reset(s);
            }
            if (base+x.n>=v->first && x.n<MIN_LEAF) {
                int n=CZ_MIN(MIN_LEAF,v->last-base);
                memset(v->dst+x.n,0,n-x.n);
                x.n=n;
            }
            overlay(v,base,x.n);
            x.id=intern(b,v->dst,x.n,0,0);
            sqlite3_reset(b->insert);
            sqlite3_clear_bindings(b->insert);
            if (!x.id) return 0;
            x.weight=1;
        }
        base+=x.n;
        while (top && stack[top-1].weight==x.weight) {
            if (!join_pair(b,&stack[top-1],x)) return 0;
            x=stack[--top];
        }
        if (top>=17) return 0;
        stack[top++]=x;
    }
    if (!top || base!=v->last) return 0;
    while (top>1) {
        top--;
        if (!join_pair(b,&stack[top-1],stack[top])) return 0;
    }
    return stack[0].id;
}

static int pack(sqlite3 *db,const void *bytes,int size,const char *hash,
                span_t *edit,sqlite3_int64 *root_out)
{
    sqlite3_stmt *s=NULL;
    if (czgit_prepare(db,"SELECT root FROM payload WHERE substr(hash,1,8)=substr(?1,1,8) AND hash=?1",&s)) return -1;
    int rc=sqlite3_bind_text(s,1,hash,-1,SQLITE_STATIC) ? SQLITE_ERROR : sqlite3_step(s);
    if (rc==SQLITE_ROW && root_out) *root_out=sqlite3_column_int64(s,0);
    czgit_done(s);
    if (rc!=SQLITE_DONE) return rc==SQLITE_ROW ? 0 : -1;
    sqlite3_int64 root=0;
    if (size>=4096) {
        builder_t b={0};
        b.sparse=sqlite3_table_column_metadata(db,"main","shared","extra",NULL,NULL,NULL,NULL,NULL)==SQLITE_OK;
        /* Pair reuse is optional. Look in a bounded range immediately after
         * the newer child, covering a complete 256 KiB balanced build.
         * A miss creates an equivalent immutable parent, never a false hit. */
        if ((!b.sparse || !czgit_prepare(db,"SELECT id FROM nodes WHERE id>max(?1,?2) "
                     "AND id<=max(?1,?2)+768 AND l=?1 AND r=?2 LIMIT 1",&b.branch)) &&
            !czgit_prepare(db,b.sparse ? "SELECT id FROM nodes WHERE key=?" :
                            "SELECT id FROM rope WHERE key=?",&b.lookup) &&
            !czgit_prepare(db,b.sparse ? "INSERT INTO nodes(key,n,l,r,bytes) VALUES(?,?,?,?,?)" :
                            "INSERT INTO rope(key,n,l,r,bytes) VALUES(?,?,?,?,?)",&b.insert) &&
            !czgit_prepare(db,b.sparse ? "INSERT INTO shared VALUES(?,1) ON CONFLICT(id) DO UPDATE SET extra=extra+1" :
                            "UPDATE rope SET refs=refs+1 WHERE id=?",&b.retain)) {
            if (edit) {
                if (!czgit_prepare(db,"SELECT bytes FROM rope WHERE id=?",&edit->node)) {
                    root=rebuild(&b,edit);
                    czgit_done(edit->node);
                }
                if (root && retain(&b,root)) root=0;
            } else root=build(&b,bytes,size);
        }
        czgit_done(b.branch);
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

int czgit_pack(sqlite3 *db,const void *bytes,int size,const char *hash,sqlite3_int64 *root)
{
    return pack(db,bytes,size,hash,NULL,root);
}

/* Only the SHA state is cached. Never trust a rowid across GC or rollback:
 * validate the live content ID, root and length before extending a prefix.
 * No database-local node IDs are retained in this cache. */
static struct { char hash[65]; cz_sha256_ctx sha; } prefix_cache;

void czgit_forget_prefix(void)
{
    memset(&prefix_cache,0,sizeof prefix_cache);
}

static bool prefix_matches(sqlite3 *db,sqlite3_int64 root,int size)
{
    sqlite3_stmt *s;
    if (!prefix_cache.hash[0] ||
        czgit_prepare(db,"SELECT 1 FROM payload WHERE substr(hash,1,8)=substr(?1,1,8) AND hash=?1 AND root=? AND n=?",&s)) return false;
    bool ok=!sqlite3_bind_text(s,1,prefix_cache.hash,-1,SQLITE_STATIC) &&
            !sqlite3_bind_int64(s,2,root) && !sqlite3_bind_int(s,3,size) &&
            sqlite3_step(s)==SQLITE_ROW;
    czgit_done(s);
    return ok;
}

/* Pairing adjacent leaves makes every left sibling on the right spine
 * perfect. Its leftmost depth gives its weight without reading the bytes. */
static bool append_plan(sqlite3 *db,span_t *v,sqlite3_int64 id)
{
    sqlite3_stmt *s;
    if (czgit_prepare(db,"SELECT x.l,x.r,a.n FROM rope x LEFT JOIN rope a ON a.id=x.l "
                         "WHERE x.id=?",&s)) return false;
    int remaining=v->first;
    bool ok=false;
    while (v->count<v->limit && v->count<=16) {
        if (sqlite3_bind_int64(s,1,id) || sqlite3_step(s)!=SQLITE_ROW) break;
        sqlite3_int64 l=sqlite3_column_int64(s,0),r=sqlite3_column_int64(s,1);
        int left=sqlite3_column_int(s,2);
        sqlite3_reset(s);
        if (!l && !r) {
            if (remaining>MAX_LEAF) break;
            v->pieces[v->count++]=(piece_t){id,remaining,remaining<MIN_LEAF ? 0 : 1};
            ok=true;
            break;
        }
        if (l<=0 || l>=id || r<=0 || r>=id || left<=0 || left>=remaining) break;
        int weight=1;
        sqlite3_int64 child=l;
        while (child) {
            if (sqlite3_bind_int64(s,1,child) || sqlite3_step(s)!=SQLITE_ROW) goto done;
            sqlite3_int64 next=sqlite3_column_int64(s,0);
            sqlite3_reset(s);
            if (next<0 || next>=child || weight>512) goto done;
            if (next) weight*=2;
            child=next;
        }
        v->pieces[v->count++]=(piece_t){l,left,weight};
        remaining-=left;
        id=r;
    }
done:
    czgit_done(s);
    return ok;
}

/* Defer inserts until the payload lookup rules out an existing root. */
sqlite3_int64 czgit_overwrite(sqlite3 *db,sqlite3_int64 root,int size,
                              const czgit_edits_t *edits,const u8 *data,char hash[65],unsigned *scanned)
{
    u8 digest[32];
    span_t v={.first=(int)edits->base,.last=size,.data=data,.edits=edits,
              .limit=(int)(edits->base/MIN_LEAF)+1};
    v.pieces=cz_malloc(v.limit*sizeof *v.pieces);
    v.dst=cz_malloc(MAX_LEAF);
    if (!v.pieces || !v.dst) { root=0; goto done; }
    if (edits->count && edits->items[0].start>=edits->base &&
        prefix_matches(db,root,v.first) && append_plan(db,&v,root)) {
        v.sha=prefix_cache.sha;
        *scanned=size-v.first;
    } else {
        v.count=0;
        cz_sha256_init(&v.sha);
        if (!walk(db,&v,root,v.first)) { root=0; goto done; }
        *scanned=size;
    }
    for (int pos=v.first;pos<size;) {
        int n=CZ_MIN(MAX_LEAF,size-pos);
        memset(v.dst,0,n);
        overlay(&v,pos,n);
        cz_sha256_update(&v.sha,v.dst,n);
        pos+=n;
    }
    prefix_cache.sha=v.sha;
    cz_sha256_final(&v.sha,digest);
    czgit_hex(digest,hash);
    memcpy(prefix_cache.hash,hash,65);
    if (pack(db,NULL,size,hash,&v,&root)) root=0;
done:
    cz_free(v.pieces);
    cz_free(v.dst);
    return root;
}

/* Only IDs allocated by this commit are mutable. Siblings keep their
 * original child IDs; a second edit in the same directory reuses the copy. */
/* Fixed plans for path copying. Bind integer keys without formatting SQL.
 * Parameters are dir, name, object/child. A missing lookup returns zero. */
static sqlite3_int64 edge_sql(sqlite3 *db,const char *sql,sqlite3_int64 dir,
                              const char *name,sqlite3_int64 object)
{
    sqlite3_stmt *s;
    if (czgit_prepare(db,sql,&s)) return -1;
    int count=sqlite3_bind_parameter_count(s);
    int rc=sqlite3_bind_int64(s,1,dir);
    if (!rc && count>=2) rc=sqlite3_bind_text(s,2,name,-1,SQLITE_STATIC);
    if (!rc && count>=3) rc=sqlite3_bind_int64(s,3,object);
    if (!rc) rc=sqlite3_step(s);
    sqlite3_int64 result=rc==SQLITE_ROW ? sqlite3_column_int64(s,0) : rc==SQLITE_DONE ? 0 : -1;
    czgit_done(s);
    return result;
}

static sqlite3_int64 clone_dir(sqlite3 *db,sqlite3_int64 old,const char *prefix)
{
    if (czgit_exec(db,"INSERT INTO dirs(prefix) VALUES(?)",prefix)) return -1;
    sqlite3_int64 id=sqlite3_last_insert_rowid(db);
    if (old && edge_sql(db,"INSERT INTO edges SELECT ?1,name,child,obj FROM edges WHERE dir=?3",id,NULL,old))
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
        sqlite3_int64 child=edge_sql(db,"SELECT coalesce(child,-1) FROM edges WHERE dir=? AND name=?",dir,name,0);
        if (child<0 || (!child && !hash)) return -1;
        if (child<root) {
            char prefix[CZ_PATH_MAX];
            size_t n=slash-buf+1;
            memcpy(prefix,path,n);
            prefix[n]=0;
            child=clone_dir(db,child,prefix);
            if (child<1 || edge_sql(db,"INSERT OR REPLACE INTO edges(dir,name,child) VALUES(?,?,?)",
                              dir,name,child)) return -1;
        }
        dir=child;
        name=slash+1;
    }
    if (!hash) {
        if (edge_sql(db,"DELETE FROM edges WHERE dir=? AND name=? AND obj IS NOT NULL",dir,name,0)) return -1;
        if (!sqlite3_changes(db)) return 0;
        /* Remove empty copies up to the first nonempty parent. No node
         * older than this root may be touched by an ordinary commit. */
        while (dir>root) {
            sqlite3_int64 parent=edge_sql(db,"SELECT dir FROM edges WHERE child=?1 AND dir>=?3 "
                                          "AND NOT EXISTS(SELECT 1 FROM edges WHERE dir=?1)",dir,NULL,root);
            if (parent<0) return -1;
            if (!parent) break;
            if (edge_sql(db,"DELETE FROM edges WHERE dir=?1 AND child=?3",parent,NULL,dir) ||
                edge_sql(db,"DELETE FROM dirs WHERE id=?",dir,NULL,0)) return -1;
            dir=parent;
        }
        return 1;
    }
    sqlite3_int64 obj=edge_sql(db,"SELECT id FROM payload WHERE substr(hash,1,8)=substr(?2,1,8) AND hash=?2",0,hash,0);
    if (obj<1 || edge_sql(db,"INSERT INTO edges(dir,name,obj) VALUES(?,?,?) "
                      "ON CONFLICT(dir,name) DO UPDATE SET obj=excluded.obj "
                      "WHERE edges.obj IS NOT NULL AND edges.obj<>excluded.obj",dir,name,obj)) return -1;
    return sqlite3_changes(db) ? 1 : 0;
}

int czgit_snapshot_tree(sqlite3 *db,const char *branch,bool staged,const char *path,const char *hash)
{
    sqlite3_int64 old=edge_sql(db,"SELECT dir FROM snapshots JOIN tips USING(rev) WHERE name=?2",0,branch,0);
    if (old<1) return -1;
    sqlite3_int64 root=clone_dir(db,old,"");
    if (root<1) return -1;
    int changed=0;
    if (staged) {
        sqlite3_stmt *s;
        if (czgit_prepare(db,"SELECT path,hash FROM staged WHERE branch=? ORDER BY hash IS NOT NULL,path",&s)) return -1;
        int rc=sqlite3_bind_text(s,1,branch,-1,SQLITE_STATIC);
        if (!rc) while ((rc=sqlite3_step(s))==SQLITE_ROW) {
            const char *p=(const char *)sqlite3_column_text(s,0);
            const char *h=(const char *)sqlite3_column_text(s,1);
            if (!p || (!h && sqlite3_column_type(s,1)!=SQLITE_NULL)) break;
            int result=edit(db,root,p,h);
            if (result<0) break;
            changed|=result;
        }
        czgit_done(s);
        if (rc!=SQLITE_DONE || czgit_exec(db,"DELETE FROM staged WHERE branch=?",branch)) return -1;
    } else changed=edit(db,root,path,hash);
    if (changed<0 || edge_sql(db,"INSERT INTO snapshots SELECT min(id),? FROM revisions",root,NULL,0)) return -1;
    return changed;
}

static bool tracked(sqlite3 *db,sqlite3_int64 dir,const char *path)
{
    char name[CZ_PATH_MAX];
    for (;;) {
        size_t n=strcspn(path,"/");
        if (n>=sizeof name) return false;
        memcpy(name,path,n);
        name[n]=0;
        if (!path[n]) return edge_sql(db,"SELECT 1 FROM edges WHERE dir=? AND name=? AND obj IS NOT NULL",dir,name,0)>0;
        dir=edge_sql(db,"SELECT child FROM edges WHERE dir=? AND name=? AND child IS NOT NULL",dir,name,0);
        if (dir<=0) return false;
        path+=n+1;
    }
}

/* A fetched revision: the tree of parent with git_delta (path, hash or
 * NULL) applied. A removed path need not have been stored here. */
int czgit_import_tree(sqlite3 *db,int parent,int rev)
{
    sqlite3_int64 old=edge_sql(db,"SELECT dir FROM snapshots WHERE rev=?",parent,NULL,0);
    sqlite3_int64 root=old<1 ? -1 : clone_dir(db,old,"");
    sqlite3_stmt *s;
    if (root<1 || czgit_prepare(db,"SELECT path,hash FROM git_delta ORDER BY hash IS NOT NULL,path",&s)) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *path=(const char *)sqlite3_column_text(s,0);
        const char *hash=(const char *)sqlite3_column_text(s,1);
        if (!path || (!hash && sqlite3_column_type(s,1)!=SQLITE_NULL)) break;
        if ((hash || tracked(db,root,path)) && edit(db,root,path,hash)<0) break;
    }
    czgit_done(s);
    return rc!=SQLITE_DONE || edge_sql(db,"INSERT INTO snapshots VALUES(?1,?3)",rev,NULL,root) ? -1 : 0;
}

/* Validate the graphs before traversing either recursive compatibility
 * view. Children of a rope precede their parent. Directory prefixes must
 * grow at each edge, even between versions that share subtrees. */
int czgit_storage_check(sqlite3 *db)
{
    if (sqlite3_table_column_metadata(db,"main","shared","extra",NULL,NULL,NULL,NULL,NULL)==SQLITE_OK &&
        czgit_exec(db,"SELECT 1 FROM shared WHERE id NOT IN (SELECT id FROM nodes) LIMIT 1")) return -1;
    return czgit_exec(db,"SELECT 1 FROM revisions r LEFT JOIN snapshots s ON s.rev=r.id "
                       "LEFT JOIN dirs d ON d.id=s.dir WHERE d.id IS NULL OR d.prefix<>'' LIMIT 1") ||
           czgit_exec(db,"SELECT 1 FROM snapshots WHERE rev NOT IN (SELECT id FROM revisions) LIMIT 1") ||
           czgit_exec(db,"SELECT 1 FROM edges e LEFT JOIN dirs d ON d.id=e.dir LEFT JOIN dirs c ON c.id=e.child "
                       "WHERE d.id IS NULL OR e.name IS NULL OR e.name='' OR (e.child IS NOT NULL AND (c.id IS NULL OR "
                       "c.prefix<>d.prefix||e.name||'/')) OR (e.obj IS NOT NULL AND NOT EXISTS(SELECT 1 FROM payload WHERE id=e.obj AND hash IS NOT NULL)) LIMIT 1") ||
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

/* Candidates are supplied by a fixed internal query, never by the CLI.
 * Reachability depends on object IDs, not expanded historical paths. */
int czgit_collect_candidates(sqlite3 *db,const char *candidates)
{
    char *sql=sqlite3_mprintf("DELETE FROM payload WHERE hash IN (%s) "
        "AND NOT EXISTS(SELECT 1 FROM overlay WHERE hash=payload.hash) "
        "AND NOT EXISTS(SELECT 1 FROM staged WHERE hash=payload.hash) "
        "AND NOT EXISTS(SELECT 1 FROM held WHERE hash=payload.hash) "
        "AND id NOT IN (SELECT obj FROM edges WHERE obj IS NOT NULL)",candidates);
    if (!sql) return -1;
    int rc=sqlite3_exec(db,sql,NULL,NULL,NULL);
    sqlite3_free(sql);
    return rc;
}
#endif
