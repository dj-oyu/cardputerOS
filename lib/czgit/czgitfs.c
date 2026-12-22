/* Optional /wt mount. The existing recursive VFS lock serializes both
 * dispatch paths. Never call a port or wait for another VFS user here.
 * The CLI borrows its query connection for nested reads (e.g. diff). */
#ifdef CZ_CZGITFS
#include "store.h"
#include <cz/fs_backend.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

extern void cz__vfs_lock(void);
extern void cz__vfs_unlock(void);

typedef struct node {
    struct node *next;
    char path[CZ_PATH_MAX];
    unsigned refs;
    bool writer, dirty, temp;
    u8 *data;
    size_t cap, size;
    sqlite3_int64 root;
    size_t first,last; /* resident interval of an immutable rope */
    i64 mtime;
    u32 tag;
} node_t;

typedef struct {
    node_t *node;
    size_t pos;
    int flags;
} file_t;

typedef struct listing {
    struct listing *next;
    char tree[48];
    unsigned count, index, cap;
    cz_dirent_t *entries;
} listing_t;

static sqlite3 *session, *borrowed;
static node_t *nodes;
static listing_t *dirs;
static size_t allocated;
static u32 generation;
static unsigned reads, writes, blob_queries;
#define CACHE_LIMIT (4u * 1024 * 1024)

/* One bounded cache under the recursive mount lock. A leased statement
 * may be stepped repeatedly or call back into the filesystem. */
static struct { sqlite3_stmt *stmt; bool leased; } cache[48];
static unsigned hand;
#define SLOTS (sizeof cache/sizeof cache[0])

int czgit_prepare(sqlite3 *db,const char *sql,sqlite3_stmt **out)
{
    if (db==session) {
        for (unsigned i=0;i<SLOTS;i++) {
            if (!cache[i].leased && cache[i].stmt && !strcmp(sql,sqlite3_sql(cache[i].stmt))) {
                cache[i].leased=true;
                *out=cache[i].stmt;
                return SQLITE_OK;
            }
        }
        for (unsigned j=0;j<SLOTS;j++) {
            unsigned i=hand++%SLOTS;
            if (cache[i].leased) continue;
            sqlite3_finalize(cache[i].stmt);
            int rc=sqlite3_prepare_v2(db,sql,-1,out,NULL);
            cache[i].stmt=*out;
            cache[i].leased=!rc;
            return rc;
        }
    }
    return sqlite3_prepare_v2(db,sql,-1,out,NULL);
}

void czgit_done(sqlite3_stmt *s)
{
    if (!s) return;
    for (unsigned i=0;i<SLOTS;i++) if (s==cache[i].stmt) {
        sqlite3_reset(s);
        sqlite3_clear_bindings(s);
        cache[i].leased=false;
        return;
    }
    sqlite3_finalize(s);
}

static int disconnect(void)
{
    for (unsigned i=0;i<SLOTS;i++) {
        sqlite3_finalize(cache[i].stmt);
        cache[i].stmt=NULL;
        cache[i].leased=false;
    }
    if (sqlite3_close(session)) return -CZ_EBUSY;
    session=NULL;
    return 0;
}

static bool belongs(const char *path,const char *tree)
{
    size_t n=strlen(tree);
    return *path=='/' && !strncmp(path+1,tree,n) && path[n+1]=='/';
}

static bool split(const char *path,char tree[48],const char **rel)
{
    const char *p=strchr(path+1,'/');
    size_t n=p ? (size_t)(p-path-1) : strlen(path+1);
    if (!n || n>=48 || strpbrk(path,"\\:\r\n")) return false;
    memcpy(tree,path+1,n);
    tree[n]=0;
    *rel=p ? p+1 : "";
    return true;
}

static int scalar(sqlite3 *db,const char *sql,const char *a,const char *b)
{
    sqlite3_stmt *s;
    if (czgit_prepare(db,sql,&s)) return -CZ_EIO;
    if (a) sqlite3_bind_text(s,1,a,-1,SQLITE_STATIC);
    if (b) sqlite3_bind_text(s,2,b,-1,SQLITE_STATIC);
    int rc=sqlite3_step(s);
    int v=rc==SQLITE_ROW ? sqlite3_column_int(s,0) : rc==SQLITE_DONE ? 0 : -CZ_EIO;
    czgit_done(s);
    return v;
}

static int observe(void *ctx,int op,const char *table,const char *column,
                   const char *schema,const char *source)
{
    (void)ctx; (void)schema; (void)source;
    if (op==SQLITE_READ && table && column && !strcmp(table,"blobs") && !strcmp(column,"data"))
        blob_queries++;
    return SQLITE_OK;
}

/* Follow the (dir,name) primary key once per path component. NULL means
 * no file at this path, including paths that name a directory. */
static void head_hash(sqlite3_context *ctx,int argc,sqlite3_value **args)
{
    (void)argc;
    sqlite3 *db=sqlite3_context_db_handle(ctx);
    const char *branch=(const char *)sqlite3_value_text(args[0]);
    const char *path=(const char *)sqlite3_value_text(args[1]);
    sqlite3_stmt *s=NULL;
    if (!branch || !path) goto error;
    bool packed=czgit_packed(db);
    if (czgit_prepare(db,packed ?
        "SELECT dir FROM snapshots JOIN tips USING(rev) WHERE name=?" :
        "SELECT hash FROM files JOIN tips USING(rev) WHERE name=? AND path=?",&s) ||
        sqlite3_bind_text(s,1,branch,-1,SQLITE_STATIC) ||
        (!packed && sqlite3_bind_text(s,2,path,-1,SQLITE_STATIC))) goto error;
    int rc=sqlite3_step(s);
    if (packed && rc==SQLITE_ROW) {
        sqlite3_int64 dir=sqlite3_column_int64(s,0);
        czgit_done(s);
        if (czgit_prepare(db,"SELECT p.hash,e.child FROM edges e LEFT JOIN payload p ON p.id=e.obj "
                             "WHERE e.dir=? AND e.name=?",&s)) goto error;
        for (;;) {
            const char *slash=strchr(path,'/');
            if (sqlite3_bind_int64(s,1,dir) ||
                sqlite3_bind_text(s,2,path,slash ? (int)(slash-path) : -1,SQLITE_STATIC)) goto error;
            rc=sqlite3_step(s);
            if (rc!=SQLITE_ROW || !slash) break;
            dir=sqlite3_column_int64(s,1);
            if (dir<=0) { rc=SQLITE_DONE; break; }
            sqlite3_reset(s);
            path=slash+1;
        }
    }
    if (rc==SQLITE_ROW) sqlite3_result_value(ctx,sqlite3_column_value(s,0));
    else if (rc!=SQLITE_DONE) goto error;
    czgit_done(s);
    return;
error:
    czgit_done(s);
    sqlite3_result_error(ctx,"Cannot resolve tree path",-1);
}

static bool valid(sqlite3 *db)
{
    int id=scalar(db,"PRAGMA application_id",NULL,NULL);
    if (id==1129994067) {
        /* The original flat schema stays writable without repacking. */
        if (sqlite3_exec(db,"CREATE TEMP VIEW head_files AS SELECT * FROM files;"
                            "CREATE TEMP VIEW blob_sizes AS SELECT hash,length(data) n FROM blobs",
                         NULL,NULL,NULL)) return false;
    } else if (id!=1129994068 || !czgit_packed(db) ||
               sqlite3_exec(db,"PRAGMA recursive_triggers=ON",NULL,NULL,NULL)) return false;
    if (sqlite3_create_function(db,"cz_head",2,SQLITE_UTF8|SQLITE_DIRECTONLY,NULL,head_hash,NULL,NULL))
        return false;
    return !sqlite3_set_authorizer(db,observe,NULL);
}

static sqlite3 *store(void)
{
    if (borrowed) return borrowed;
    if (!session && (sqlite3_open_v2(CZGIT_DB,&session,SQLITE_OPEN_READWRITE,NULL) ||
                     !valid(session) || czgit_shelves(session,false))) {
        disconnect();
    }
    return session;
}

void czgitfs_enter(void)
{
    cz__vfs_lock();
}

/* Replay and maintenance install private views and may migrate the schema.
 * Give those operations a fresh connection and discard all cached plans. */
sqlite3 *czgitfs_session(const czgit_request_t *q)
{
    switch (q->op) {
    case CZGIT_HISTORY: case CZGIT_WALK: case CZGIT_LOOKUP:
    case CZGIT_STATUS: case CZGIT_PENDING: case CZGIT_STAGE: case CZGIT_UNSTAGE:
    case CZGIT_RECORD: case CZGIT_CHECKOUT:
        return store();
    default:
        disconnect();
        return NULL;
    }
}

void czgitfs_leave(void)
{
    if (session && !sqlite3_get_autocommit(session)) disconnect();
    borrowed=NULL;
    cz__vfs_unlock();
}

bool czgitfs_busy(const char *tree,bool remove)
{
    for (node_t *n=nodes;n;n=n->next) {
        if (n->temp) return true; /* an unpublished stage may target this tree */
        if (belongs(n->path,tree) && (remove || n->writer || n->dirty)) return true;
    }
    if (remove)
        for (listing_t *dir=dirs;dir;dir=dir->next)
            if (!strcmp(dir->tree,tree)) return true;
    return false;
}

void czgitfs_switched(const char *tree)
{
    for (node_t *n=nodes;n;n=n->next)
        if (belongs(n->path,tree)) *n->path=0;
    generation++;
}

static int materialize(node_t *n);

int czgitfs_check(sqlite3 *db,const czgit_request_t *q,czgit_reply_t *out)
{
    if (q->op==CZGIT_INIT) return sqlite3_exec(db,"PRAGMA recursive_triggers=ON",NULL,NULL,NULL);
    if (db!=session && !valid(db)) { strcpy(out->error,"Expected czgitfs store"); return -1; }
    borrowed=db;
    /* A detached reader must survive pruning and reuse of SQLite row IDs. */
    if (q->op>CZGIT_RECORD) {
        for (node_t *n=nodes;n;n=n->next)
            if (materialize(n)) { strcpy(out->error,"Cannot preserve open file"); return -1; }
    }
    const char *tree=NULL;
    switch (q->op) {
    case CZGIT_STATUS: case CZGIT_PENDING: case CZGIT_STAGE: case CZGIT_RECORD:
        tree=q->other;
        break;
    case CZGIT_REVERT: case CZGIT_PICK: case CZGIT_STASH_PUSH: case CZGIT_STASH_APPLY:
    case CZGIT_STASH_POP: case CZGIT_MERGE: case CZGIT_RESOLVE: case CZGIT_REBASE:
    case CZGIT_TODO: case CZGIT_COMMAND:
        tree=q->path;
        break;
    case CZGIT_FILTER: case CZGIT_GC: case CZGIT_VACUUM:
        for (node_t *n=nodes;n;n=n->next)
            if (n->writer || n->dirty || n->temp) goto busy;
        return 0;
    case CZGIT_COMMIT: case CZGIT_REMOVE: {
        char tree[48];
        if (czgit_tree(db,q->branch,tree)) return -1;
        if (*tree && czgitfs_busy(tree,false)) goto busy;
        return 0;
    }
    default: return 0;
    }
    if (!*tree || !czgitfs_busy(tree,false)) return 0;
busy:
    strcpy(out->error,"Finish writing files first");
    return -1;
}

int czgitfs_stage(sqlite3 *db,const char *tree,const char *branch,const char *path)
{
    /* An absent override inherits HEAD. A NULL override is a deletion. */
    if (scalar(db,"SELECT hash='' FROM overlay WHERE tree=? AND path=?",tree,path)) return -1;
    if (czgit_exec(db,"INSERT OR REPLACE INTO staged SELECT ?1,?2,hash FROM overlay "
                      "WHERE tree=?3 AND path=?2",branch,path,tree)) return -1;
    if (sqlite3_changes(db)) return 0;
    if (czgit_exec(db,"INSERT OR REPLACE INTO staged SELECT ?1,?2,cz_head(?1,?2) "
                     "WHERE cz_head(?1,?2) IS NOT NULL OR EXISTS "
                     "(SELECT 1 FROM staged WHERE branch=?1 AND path=?2)",branch,path)) return -1;
    return sqlite3_changes(db) ? 0 : -1;
}

int czgitfs_before_commit(sqlite3 *db,const char *branch)
{
    /* Pin the visible version even when edited back to HEAD after add. */
    return czgit_exec(db,"INSERT OR IGNORE INTO overlay SELECT w.name,i.path,cz_head(?1,i.path),0 "
                      "FROM staged i JOIN worktrees w USING(branch) WHERE i.branch=?1 "
                      "AND NOT EXISTS(SELECT 1 FROM overlay WHERE tree=w.name AND path=i.path)",branch);
}

int czgitfs_after_commit(sqlite3 *db,const char *branch)
{
    return czgit_exec(db,"DELETE FROM overlay WHERE tree=(SELECT name FROM worktrees WHERE branch=?1) "
                      "AND (hash IS cz_head(?1,path) "
                      "OR (hash='' AND EXISTS(SELECT 1 FROM head_files JOIN tips USING(rev) WHERE name=?1 "
                      "AND substr(path,1,length(overlay.path)+1)=overlay.path||'/')))",branch);
}

static int counters(cz_tty_t *tty,int argc,char **argv)
{
    cz__vfs_lock();
    if (argc==2 && !strcmp(argv[1],"reset")) reads=writes=blob_queries=0;
    unsigned r=reads,w=writes,q=blob_queries,mem=(unsigned)allocated;
    cz__vfs_unlock();
    cz_tty_printf(tty,"payload_read=%u payload_write=%u blob_queries=%u buffers=%u\n",r,w,q,mem);
    return 0;
}
CZ_SHELL_CMD(wtstats,"wtstats [reset] - /wt payload bytes and SQL blob reads",counters);


static node_t *lookup(const char *path)
{
    for (node_t *n=nodes;n;n=n->next)
        if (!strcmp(path,n->path)) return n;
    return NULL;
}

static void release(node_t *n)
{
    node_t **link=&nodes;
    while (*link!=n) link=&(*link)->next;
    *link=n->next;
    allocated-=n->cap;
    cz_free(n->data);
    cz_free(n);
}

static int reserve(node_t *n,size_t size)
{
    if (size>CZGIT_FILE_LIMIT) return -CZ_ENOSPC;
    if (size>n->cap) {
        size_t cap=CZ_ALIGN_UP(size,4096u);
        if (allocated+cap-n->cap>CACHE_LIMIT) return -CZ_ENOMEM;
        void *data=cz_realloc(n->data,cap);
        if (!data) return -CZ_ENOMEM;
        n->data=data;
        allocated+=cap-n->cap;
        n->cap=cap;
    }
    return 0;
}

static int resize(node_t *n,size_t size)
{
    int rc=reserve(n,size);
    if (rc) return rc;
    if (size>n->size) memset(n->data+n->size,0,size-n->size);
    n->size=size;
    return 0;
}

static void changed(node_t *n)
{
    n->tag=++generation;
    n->mtime=cz_wallclock();
    n->dirty=true;
}

static int attrs(node_t *n,cz_stat_t *st)
{
    *st=(cz_stat_t){.size=n->size,.mtime=n->mtime,.change_tag=n->tag};
    return 0;
}

/* During replay a private working view pins the pre-operation snapshot. */
static bool direct(sqlite3 *db) { return db==session && czgit_packed(db); }

#define VISIBLE " FROM worktrees w LEFT JOIN overlay o ON o.tree=w.name AND o.path=?2 " \
                "LEFT JOIN payload p ON p.hash=CASE WHEN o.path IS NULL THEN cz_head(w.branch,?2) " \
                "ELSE o.hash END WHERE w.name=?1 AND (p.id IS NOT NULL OR o.hash IS NOT NULL)"

static int inspect(void *fs,const char *path,cz_stat_t *st,sqlite3_int64 *root)
{
    (void)fs;
    node_t *n=lookup(path);
    if (n) return attrs(n,st);
    *st=(cz_stat_t){.is_dir=true};
    if (!strcmp(path,"/")) return 0;
    char tree[48];
    const char *rel;
    if (!split(path,tree,&rel)) return -CZ_EINVAL;
    sqlite3 *db=store();
    if (!db) return -CZ_ENOENT;
    if (!*rel) {
        int exists=scalar(db,"SELECT 1 FROM worktrees WHERE name=?",tree,NULL);
        return exists<0 ? exists : exists ? 0 : -CZ_ENOENT;
    }
    sqlite3_stmt *s;
    const char *query=direct(db) ?
        "SELECT o.hash='',o.mtime,p.n,p.root" VISIBLE :
        "SELECT hash='',mtime,(SELECT n FROM blob_sizes b WHERE b.hash=w.hash),NULL "
        "FROM working w WHERE tree=? AND path=?";
    if (czgit_prepare(db,query,&s)) return -CZ_EIO;
    sqlite3_bind_text(s,1,tree,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,rel,-1,SQLITE_STATIC);
    int rc=sqlite3_step(s);
    if (rc==SQLITE_ROW) {
        if (root) *root=sqlite3_column_int64(s,3);
        st->is_dir=sqlite3_column_int(s,0);
        st->mtime=sqlite3_column_int64(s,1);
        st->size=sqlite3_column_int64(s,2);
        st->change_tag=generation;
        if (!st->is_dir && sqlite3_column_type(s,2)==SQLITE_NULL) rc=SQLITE_CORRUPT;
    }
    czgit_done(s);
    if (rc==SQLITE_ROW) return 0;
    if (rc!=SQLITE_DONE) return -CZ_EIO;
    int dir=scalar(db,"SELECT 1 FROM working WHERE tree=?1 AND substr(path,1,length(?2)+1)=?2||'/' LIMIT 1",tree,rel);
    return dir<0 ? dir : dir ? 0 : -CZ_ENOENT;
}

static int info(void *fs,const char *path,cz_stat_t *st)
{
    return inspect(fs,path,st,NULL);
}

/* While root is set, data starts at file offset first and ends at last. A
 * single read-only window stays small even for a seek near EOF. */
static int fetch(node_t *n,size_t start,size_t end,u8 *dst)
{
    if (start==end) return 0;
    sqlite3 *db=store();
    if (!db || czgit_range(db,n->root,n->size,start,end-start,dst)) return -CZ_EIO;
    reads+=end-start;
    return 0;
}

static int fill(node_t *n)
{
    size_t start=n->first,end=n->last;
    int rc=resize(n,n->size);
    if (rc) return rc;
    if (start) memmove(n->data+start,n->data,end-start);
    if (fetch(n,0,start,n->data) || fetch(n,end,n->size,n->data+end)) {
        memmove(n->data,n->data+start,end-start);
        return -CZ_EIO;
    }
    return 0;
}

static int materialize(node_t *n)
{
    if (!n || !n->root) return 0;
    int rc=fill(n);
    if (!rc) n->root=0;
    return rc;
}

static int parent(const char *path)
{
    char buf[CZ_PATH_MAX];
    strlcpy(buf,path,sizeof buf);
    char *p=strrchr(buf,'/');
    if (!p || p==buf || !p[1] || strlen(p+1)>=256) return -CZ_EINVAL;
    *p=0;
    cz_stat_t st;
    int r=info(NULL,buf,&st);
    return r ? r : st.is_dir ? 0 : -CZ_ENOTDIR;
}

static int load(node_t *n)
{
    char tree[48];
    const char *rel;
    sqlite3 *db=store();
    sqlite3_stmt *s;
    if (!db || !split(n->path,tree,&rel) ||
        czgit_prepare(db,direct(db) ? "SELECT p.data" VISIBLE :
                      "SELECT data FROM working JOIN blobs USING(hash) WHERE tree=? AND path=?",&s)) return -CZ_EIO;
    sqlite3_bind_text(s,1,tree,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,rel,-1,SQLITE_STATIC);
    int rc=-CZ_EIO;
    if (sqlite3_step(s)==SQLITE_ROW) {
        int len=sqlite3_column_bytes(s,0);
        const void *data=sqlite3_column_blob(s,0);
        if (data || !len) {
            rc=resize(n,len);
            if (!rc && len) { memcpy(n->data,data,len); reads+=len; }
        }
    }
    czgit_done(s);
    return rc;
}

static int begin(sqlite3 *db)
{
    return !db || sqlite3_exec(db,"BEGIN IMMEDIATE",NULL,NULL,NULL) ? -CZ_EIO : 0;
}

static int finish(sqlite3 *db,int rc)
{
    if (!rc && !sqlite3_exec(db,"COMMIT",NULL,NULL,NULL)) { generation++; return 0; }
    sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
    return -CZ_EIO;
}

/* Save only the replaced ID. The caller may still need it as a rename
 * source, so collect after publishing and before committing. */
static int replaced(sqlite3 *db,const char *tree,const char *path,char hash[65])
{
    sqlite3_stmt *s;
    if (czgit_prepare(db,"SELECT hash FROM overlay WHERE tree=? AND path=? AND hash<>''",&s)) return -1;
    sqlite3_bind_text(s,1,tree,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,path,-1,SQLITE_STATIC);
    int rc=sqlite3_step(s);
    *hash=0;
    if (rc==SQLITE_ROW) {
        const char *value=(const char *)sqlite3_column_text(s,0);
        if (value) strlcpy(hash,value,65);
        else rc=SQLITE_ERROR;
    }
    czgit_done(s);
    return rc==SQLITE_ROW || rc==SQLITE_DONE ? 0 : -1;
}

static int collect(sqlite3 *db,const char *hash)
{
    return *hash && czgit_exec(db,"DELETE FROM blobs WHERE hash=?1 "
             "AND NOT EXISTS(SELECT 1 FROM overlay WHERE hash=?1) "
             "AND NOT EXISTS(SELECT 1 FROM staged WHERE hash=?1) "
             "AND NOT EXISTS(SELECT 1 FROM held WHERE hash=?1) "
             "AND NOT EXISTS(SELECT 1 FROM files WHERE hash=?1)",hash);
}

/* Reduce overrides back to the base tree. An empty directory is recorded
 * only when explicitly created and not represented by a tracked child. */
static int put(sqlite3 *db,const char *tree,const char *path,const char *hash)
{
    char stamp[32];
    snprintf(stamp,sizeof stamp,"%lld",(long long)cz_wallclock());
    return czgit_exec(db,"INSERT OR REPLACE INTO overlay VALUES(?,?,?,?)",tree,path,hash,stamp) ||
           czgit_exec(db,"DELETE FROM overlay WHERE tree=?1 AND path=?2 AND hash IS "
                      "(SELECT cz_head(branch,?2) FROM worktrees WHERE name=?1)",tree,path);
}

static int save(node_t *n,const char *dest)
{
    char tree[48],hash[65];
    const char *rel;
    if (!split(dest,tree,&rel) || !*rel) return -CZ_EINVAL;
    sqlite3 *db=store();
    if (begin(db)) return -CZ_EIO;
    char old[65];
    sqlite3_int64 root=0;
    int rc=replaced(db,tree,rel,old);
    if (!rc && n->root) {
        root=czgit_overwrite(db,n->root,n->size,n->first,n->last,n->data,hash);
        reads+=n->size;
        if (!root) rc=-1;
    } else if (!rc) rc=czgit_blob(db,n->size ? (void *)n->data : (void *)"",n->size,hash);
    if (!rc) rc=put(db,tree,rel,hash) || (strcmp(hash,old) && collect(db,old));
    if (!finish(db,rc)) {
        n->root=root;
        writes+=n->size;
        n->dirty=false;
        return 0;
    }
    return -CZ_EIO;
}

static int sync_file(void *fh)
{
    node_t *n=((file_t *)fh)->node;
    return n->dirty && !n->temp && *n->path ? save(n,n->path) : 0;
}

static bool temporary(const char *path)
{
    /* VFS private replacement and append stages live at the mount root. */
    return strlen(path)==13 && !strncmp(path,"/CZ",3) && !strcmp(path+9,".TMP") &&
           strspn(path+3+(path[3]=='S'),"0123456789")==6u-(path[3]=='S');
}

static int open_file(void *fs,const char *path,int flags,void **out)
{
    bool writer=(flags&3)!=CZ_O_RDONLY, tmp=temporary(path);
    cz_stat_t st={0};
    node_t *n=lookup(path);
    sqlite3_int64 root=0;
    int rc=n ? attrs(n,&st) : tmp ? -CZ_ENOENT : inspect(fs,path,&st,&root);
    if (rc && (rc!=-CZ_ENOENT || !(flags&CZ_O_CREAT))) return rc;
    if (!rc && st.is_dir) return -CZ_EISDIR;
    if (!rc && (flags&CZ_O_CREAT) && (flags&CZ_O_EXCL)) return -CZ_EEXIST;
    if (n && writer && n->writer) return -CZ_EBUSY;
    bool create=rc==-CZ_ENOENT;
    if (create && !tmp) {
        char tree[48];
        const char *rel;
        if (!split(path,tree,&rel) || !*rel) return -CZ_EPERM;
        if ((rc=parent(path))) return rc;
    }
    file_t *f=cz_calloc(1,sizeof *f);
    if (!f) return -CZ_ENOMEM;
    bool trunc=writer && (flags&CZ_O_TRUNC);
    if (!n) {
        n=cz_calloc(1,sizeof *n);
        if (!n) { cz_free(f); return -CZ_ENOMEM; }
        n->next=nodes; nodes=n;
        n->temp=tmp;
        n->mtime=st.mtime;
        n->tag=st.change_tag;
        strlcpy(n->path,path,sizeof n->path);
        if (root && !trunc && st.size>0 && st.size<=CZGIT_FILE_LIMIT) {
            n->root=root;
            n->size=st.size;
        } else if (!create && !trunc && (rc=load(n))) {
            release(n);
            cz_free(f);
            return rc;
        }
    }
    if (create || trunc) { n->root=0; n->size=0; changed(n); }
    if (writer) n->writer=true;
    n->refs++;
    f->node=n;
    f->flags=flags;
    if (flags&CZ_O_APPEND) f->pos=n->size;
    *out=f;
    return 0;
}

static int close_file(void *fh)
{
    file_t *f=fh;
    node_t *n=f->node;
    int rc=0;
    if ((f->flags&3)!=CZ_O_RDONLY) {
        rc=sync_file(f);
        n->writer=false;
    }
    /* Keep a failed write visible and retriable instead of losing it. */
    if (!--n->refs && (!*n->path || (!n->temp && !n->dirty))) release(n);
    cz_free(f);
    return rc;
}

static ssize_t read_file(void *fh,void *data,size_t size)
{
    file_t *f=fh;
    if (f->pos>=f->node->size) return 0;
    size=CZ_MIN(size,f->node->size-f->pos);
    node_t *n=f->node;
    if (!size) return 0;
    if (n->root && n->dirty) {
        size_t end=f->pos+size;
        size_t a=CZ_MIN(end,CZ_MAX(f->pos,n->first));
        size_t b=CZ_MAX(a,CZ_MIN(end,n->last));
        if (fetch(n,f->pos,a,data) || fetch(n,b,end,(u8 *)data+(b-f->pos))) return -CZ_EIO;
        if (b>a) memcpy((u8 *)data+(a-f->pos),n->data+(a-n->first),b-a);
    } else if (n->root) {
        if (f->pos<n->first || f->pos+size>n->last) {
            if (size>=4096) {
                if (fetch(n,f->pos,f->pos+size,data)) return -CZ_EIO;
                f->pos+=size;
                return size;
            }
            int rc=reserve(n,4096);
            if (rc) return rc;
            n->first=n->last=f->pos;
            size_t end=CZ_MIN(n->size,f->pos+4096);
            if (fetch(n,f->pos,end,n->data)) return -CZ_EIO;
            n->last=end;
        }
        memcpy(data,n->data+(f->pos-n->first),size);
    } else memcpy(data,n->data+f->pos,size);
    f->pos+=size;
    return size;
}

static ssize_t write_file(void *fh,const void *data,size_t size)
{
    file_t *f=fh;
    node_t *n=f->node;
    if (f->flags&CZ_O_APPEND) f->pos=n->size;
    if (!size) return 0;
    if (size>CZGIT_FILE_LIMIT-f->pos) return -CZ_ENOSPC;
    if (n->root && f->pos+size<=n->size &&
        (!n->dirty || (f->pos>=n->first && f->pos<=n->last))) {
        size_t start=n->dirty ? n->first : f->pos;
        size_t len=f->pos+size-start;
        int rc=reserve(n,len);
        if (rc) return rc;
        memcpy(n->data+(f->pos-start),data,size);
        n->first=start;
        n->last=n->dirty ? CZ_MAX(n->last,f->pos+size) : f->pos+size;
        f->pos+=size;
        changed(n);
        return size;
    }
    int rc=materialize(n);
    if (rc) return rc;
    rc=resize(n,CZ_MAX(n->size,f->pos+size));
    if (rc) return rc;
    if (size) {
        memcpy(n->data+f->pos,data,size);
        f->pos+=size;
        changed(n);
    }
    return size;
}

static i64 seek_file(void *fh,u64 pos)
{
    if (pos>CZGIT_FILE_LIMIT) return -CZ_ENOSPC;
    ((file_t *)fh)->pos=pos;
    return (i64)pos;
}

static int truncate_file(void *fh)
{
    file_t *f=fh;
    int rc=materialize(f->node);
    if (!rc) rc=resize(f->node,f->pos);
    if (!rc) changed(f->node);
    return rc;
}

static i64 tell_file(void *fh) { return ((file_t *)fh)->pos; }
static i64 size_file(void *fh) { return ((file_t *)fh)->node->size; }
static int stat_file(void *fh,cz_stat_t *st) { return attrs(((file_t *)fh)->node,st); }


static int entry(listing_t *d,const char *path,size_t size,bool dir)
{
    size_t len=strcspn(path,"/");
    if (!len || len>=sizeof d->entries[0].name) return -CZ_EINVAL;
    if (path[len]) dir=true;
    unsigned i=0;
    for (;i<d->count;i++)
        if (!strncmp(path,d->entries[i].name,len) && !d->entries[i].name[len]) break;
    if (i==d->cap) {
        unsigned cap=d->cap ? d->cap*2 : 8;
        if (cap>8192) return -CZ_ENOMEM;
        void *p=cz_realloc(d->entries,sizeof(*d->entries)*cap);
        if (!p) return -CZ_ENOMEM;
        d->entries=p; d->cap=cap;
    }
    if (i==d->count) d->count++;
    cz_dirent_t *e=d->entries+i;
    memcpy(e->name,path,len);
    e->name[len]=0;
    e->is_dir=dir;
    e->size=dir ? 0 : size;
    return 0;
}

static int closedir_fs(void *dh)
{
    listing_t *d=dh,**link=&dirs;
    while (*link!=d) link=&(*link)->next;
    *link=d->next;
    cz_free(d->entries);
    cz_free(d);
    return 0;
}

static int opendir_fs(void *fs,const char *path,void **out)
{
    cz_stat_t st;
    int rc=info(fs,path,&st);
    if (rc) return rc;
    if (!st.is_dir) return -CZ_ENOTDIR;
    listing_t *d=cz_calloc(1,sizeof *d);
    if (!d) return -CZ_ENOMEM;
    d->next=dirs; dirs=d;
    bool root=!strcmp(path,"/");
    const char *rel="";
    if (!root && !split(path,d->tree,&rel)) { closedir_fs(d); return -CZ_EINVAL; }
    sqlite3 *db=store();
    sqlite3_stmt *s=NULL;
    size_t prefix=strlen(rel);
    if (db) {
        if (sqlite3_prepare_v2(db,root ? "SELECT name,0,1 FROM worktrees ORDER BY name" :
              "SELECT path,(SELECT n FROM blob_sizes b WHERE b.hash=w.hash),hash='' "
              "FROM working w WHERE tree=?1 AND (?2='' OR substr(path,1,length(?2)+1)=?2||'/') "
              "ORDER BY path",-1,&s,NULL)) rc=-CZ_EIO;
        if (!rc && !root) {
            sqlite3_bind_text(s,1,d->tree,-1,SQLITE_STATIC);
            sqlite3_bind_text(s,2,rel,-1,SQLITE_STATIC);
        }
        while (!rc) {
            int step=sqlite3_step(s);
            if (step==SQLITE_DONE) break;
            const char *name=step==SQLITE_ROW ? (const char *)sqlite3_column_text(s,0) : NULL;
            if (!name) { rc=-CZ_EIO; break; }
            rc=entry(d,name+prefix+(prefix!=0),sqlite3_column_int(s,1),sqlite3_column_int(s,2));
        }
        sqlite3_finalize(s);
    }
    size_t len=strlen(path);
    for (node_t *n=nodes;!rc && !root && n;n=n->next)
        if (!strncmp(n->path,path,len) && n->path[len]=='/')
            rc=entry(d,n->path+len+1,n->size,false);
    if (rc) { closedir_fs(d); return rc; }
    *out=d;
    return 0;
}

static int readdir_fs(void *dh,cz_dirent_t *e)
{
    listing_t *d=dh;
    if (d->index==d->count) return 0;
    *e=d->entries[d->index++];
    return 1;
}

static void detach(node_t *n)
{
    if (!n) return;
    *n->path=0;
    if (!n->refs) release(n);
}

static int edit_path(void *fs,const char *path,bool create)
{
    char tree[48];
    const char *rel;
    if (!create && temporary(path)) {
        node_t *n=lookup(path);
        if (!n) return -CZ_ENOENT;
        detach(n);
        return 0;
    }
    if (!split(path,tree,&rel) || !*rel) return -CZ_EPERM;
    cz_stat_t st;
    int rc=info(fs,path,&st);
    if (create) {
        if (rc!=-CZ_ENOENT) return rc ? rc : -CZ_EEXIST;
        if ((rc=parent(path))) return rc;
    } else {
        if (rc) return rc;
        if (st.is_dir) {
            void *dir;
            if ((rc=opendir_fs(fs,path,&dir))) return rc;
            bool used=((listing_t *)dir)->count!=0;
            closedir_fs(dir);
            if (used) return -CZ_EBUSY;
        }
    }
    sqlite3 *db=store();
    if (begin(db)) return -CZ_EIO;
    char old[65];
    rc=finish(db,materialize(lookup(path)) || replaced(db,tree,rel,old) || put(db,tree,rel,create ? "" : NULL) || collect(db,old));
    if (!rc && !create) detach(lookup(path));
    return rc;
}

static int unlink_fs(void *fs,const char *path) { return edit_path(fs,path,false); }
static int mkdir_fs(void *fs,const char *path) { return edit_path(fs,path,true); }

static int move_file(void *fs,const char *src,const char *dst,bool publish)
{
    char tree[48];
    const char *rel;
    if (!split(dst,tree,&rel) || !*rel || strchr(rel,'\n')) return -CZ_EINVAL;
    int rc=parent(dst);
    if (rc) return rc;
    cz_stat_t st;
    rc=info(fs,dst,&st);
    if (!rc && st.is_dir) return -CZ_EISDIR;
    if (rc && rc!=-CZ_ENOENT) return rc;
    node_t *n=lookup(src);
    node_t *target=lookup(dst);
    if (target && (target->writer || target->dirty)) return -CZ_EBUSY;
    if ((rc=materialize(target))) return rc;
    if (publish) {
        if (!n || !n->temp || n->writer) return -CZ_EINVAL;
        rc=save(n,dst);
        if (!rc) { detach(target); detach(n); }
        return rc;
    }
    if (!belongs(src,tree)) return -CZ_EINVAL;
    if ((rc=info(fs,src,&st))) return rc;
    if (!strcmp(src,dst)) return 0;
    if (st.is_dir) return -CZ_ENOSYS;
    if (n && (n->writer || n->dirty)) return -CZ_EBUSY;
    sqlite3 *db=store();
    if (begin(db)) return -CZ_EIO;
    const char *old=src+strlen(tree)+2;
    char overwritten[65];
    rc=replaced(db,tree,rel,overwritten) || czgit_exec(db,"INSERT OR REPLACE INTO overlay SELECT tree,?1,hash,mtime FROM working "
                  "WHERE tree=?2 AND path=?3",rel,tree,old) || sqlite3_changes(db)!=1 ||
       put(db,tree,old,NULL) ||
       czgit_exec(db,"DELETE FROM overlay WHERE tree=?1 AND path=?2 AND hash IS "
                  "(SELECT cz_head(branch,?2) FROM worktrees WHERE name=?1)",tree,rel);
    rc=finish(db,rc || collect(db,overwritten));
    if (!rc) {
        detach(target);
        if (n) strlcpy(n->path,dst,sizeof n->path);
    }
    return rc;
}

static int rename_fs(void *fs,const char *src,const char *dst) { return move_file(fs,src,dst,false); }
static int publish_fs(void *fs,const char *src,const char *dst) { return move_file(fs,src,dst,true); }
static int statfs_fs(void *fs,cz_fsinfo_t *info_out)
{
    (void)fs;
    return cz_fsinfo("/sd",info_out);
}

static int unmount_fs(void *fs)
{
    (void)fs;
    if (nodes || dirs || borrowed) return -CZ_EBUSY;
    return disconnect();
}

static const cz_fs_ops_t ops={
    .name="czgitfs", .open=open_file, .read=read_file, .write=write_file,
    .seek=seek_file, .tell=tell_file, .size=size_file, .truncate=truncate_file,
    .sync=sync_file, .close=close_file, .stat=info, .fstat=stat_file,
    .opendir=opendir_fs, .readdir=readdir_fs, .closedir=closedir_fs,
    .mkdir=mkdir_fs, .unlink=unlink_fs, .rename=rename_fs, .publish=publish_fs,
    .statfs=statfs_fs, .unmount=unmount_fs
};

int czgitfs_mount(void)
{
    return cz_mount_fs("/wt",&ops,NULL,"czgit");
}
#endif
