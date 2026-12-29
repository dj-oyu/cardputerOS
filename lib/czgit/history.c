#ifdef CZ_CZGIT
#include <cz/czgit.h>
#include <cz/utf8.h>
#include "store.h"
#include <cz/vfs.h>
#include <cz/kernel.h>
#include <string.h>
#include <stdio.h>

static int column(sqlite3_stmt *s, int n, char *out, size_t size)
{
    const char *text = (const char *)sqlite3_column_text(s, n);
    if (!text) return -1;
    size_t len = cz_utf8_truncate(text, strlen(text), size - 1);
    memcpy(out, text, len);
    out[len] = 0;
    return 0;
}

/* GC can leave holes between stable rowids. Keep the direct seek on
 * dense histories and translate sparse positions without rewriting IDs. */
static int position(sqlite3 *db, int id)
{
    sqlite3_stmt *s;
    if (czgit_prepare(db,"SELECT count(*) FROM revisions WHERE id<?",&s)) return -1;
    sqlite3_bind_int(s,1,id);
    int pos=sqlite3_step(s)==SQLITE_ROW ? sqlite3_column_int(s,0) : -1;
    czgit_done(s);
    return pos;
}
static int history(sqlite3 *db, const czgit_request_t *q, czgit_history_t *h)
{
    sqlite3_stmt *s;
    if (czgit_prepare(db,"SELECT id,oid,(SELECT max(id) FROM revisions),(SELECT count(*) FROM revisions) "
                              "FROM revisions ORDER BY id LIMIT 1",&s)) return -1;
    if (sqlite3_step(s)!=SQLITE_ROW || column(s,1,h->newest,sizeof h->newest)) {
        czgit_done(s);
        return -1;
    }
    int base=sqlite3_column_int(s,0);
    i64 total=sqlite3_column_int64(s,3);
    bool sparse=(i64)sqlite3_column_int(s,2)-base+1!=total;
    czgit_done(s);
    if ((sparse && !h->writable) || total<1 || total>0x7fffffff || q->offset<0 || q->offset>=total ||
        (*q->oid && strcmp(q->oid,h->newest))) return -1;
    h->total=(int)total;
    h->start=q->offset;
    bool walk=q->op==CZGIT_WALK;
    bool edges=!h->writable && total>CZGIT_WINDOW;
    char sql[420];
    /* A walk returns a page, the overview the tip of every branch. */
    snprintf(sql,sizeof sql,"SELECT id,oid,stamp,title,lane,%s FROM revisions WHERE %s ORDER BY id LIMIT %d",
             h->writable?"parent,(SELECT parent FROM merges WHERE id=revisions.id)":"parents",walk?"id>=?":"id IN (SELECT rev FROM tips)",walk?CZGIT_WINDOW:CZGIT_BRANCHES);
    if (sparse && walk)
        snprintf(sql,sizeof sql,"SELECT id,oid,stamp,title,lane,parent,(SELECT parent FROM merges WHERE id=revisions.id) FROM revisions ORDER BY id LIMIT %d OFFSET ?",CZGIT_WINDOW);
    if (czgit_prepare(db,sql,&s)) return -1;
    if (walk) sqlite3_bind_int(s,1,sparse ? h->start : base+h->start);
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        czgit_revision_t *r=&h->items[h->count++];
        int id=sqlite3_column_int(s,0);
        r->pos=!sparse ? id-base : walk ? h->start+h->count-1 : position(db,id);
        if (r->pos<0) break;
        r->lane=sqlite3_column_int(s,4);
        r->parent=-1;
        if (r->lane>3 || column(s,1,r->oid,sizeof r->oid) ||
            column(s,2,r->stamp,sizeof r->stamp) || strlen(r->stamp)!=16 ||
            column(s,3,r->title,sizeof r->title)) break;
        if (!walk) continue;
        if (r->pos!=h->start+h->count-1) break;
        if (h->writable && sqlite3_column_type(s,5)!=SQLITE_NULL) {
            int parent=sqlite3_column_int(s,5);
            r->parent=!sparse ? parent-base : parent==id+1 ? r->pos+1 : position(db,parent);
            if (r->parent<=r->pos || r->parent>=total) break;
            int j=r->parent-h->start;
            if (j<CZGIT_WINDOW) r->parents=1u<<j;
            if (sqlite3_column_type(s,6)!=SQLITE_NULL) {
                int second=sqlite3_column_int(s,6);
                int pos=sparse ? position(db,second) : second-base;
                if (pos<=r->pos || pos>=total) break;
                if (pos-h->start<CZGIT_WINDOW) r->parents|=1u<<(pos-h->start);
            }
        } else if (!h->writable && !edges) {
            unsigned mask=sqlite3_column_int(s,5);
            if ((mask>>total) || (mask&((1u<<(r->pos+1))-1))) break;
            if (mask) r->parent=__builtin_ctz(mask);
            r->parents=mask>>h->start;
        }
    }
    czgit_done(s);
    if (rc!=SQLITE_DONE || !h->count) return -1;
    if (walk && edges) {
        if (czgit_prepare(db,"SELECT child,parent FROM edges WHERE child>=? AND child<? ORDER BY child,parent",&s)) return -1;
        sqlite3_bind_int(s,1,h->start);
        sqlite3_bind_int(s,2,h->start+h->count);
        while ((rc=sqlite3_step(s))==SQLITE_ROW) {
            int child=sqlite3_column_int(s,0), parent=sqlite3_column_int(s,1);
            if (parent<=child || parent>=total) break;
            czgit_revision_t *r=&h->items[child-h->start];
            if (r->parent<0) r->parent=parent;
            if (parent-h->start<h->count) r->parents|=1u<<(parent-h->start);
        }
        czgit_done(s);
        if (rc!=SQLITE_DONE) return -1;
    }
    if (walk) return 0;
    if (czgit_prepare(db,"SELECT name,rev,summary,EXISTS(SELECT 1 FROM revisions WHERE id=rev) FROM tips ORDER BY rev,name",&s)) return -1;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        if (h->branches>=CZGIT_BRANCHES || !sqlite3_column_int(s,3)) break;
        czgit_tip_t *t=&h->tips[h->branches++];
        int id=sqlite3_column_int(s,1);
        int pos=sparse ? position(db,id) : id-base;
        while (t->rev<(unsigned)h->count && h->items[t->rev].pos!=pos) t->rev++;
        if (t->rev >= (unsigned)h->count || column(s,0,t->name,sizeof t->name) ||
            column(s,2,t->summary,sizeof t->summary)) break;
    }
    czgit_done(s);
    if (rc!=SQLITE_DONE || !h->branches) return -1;
    for (int i=0; h->writable && i<h->branches; i++)
        if (czgit_tree(db,h->tips[i].name,h->tips[i].tree)) return -1;
    return 0;
}

static int lookup(sqlite3 *db, const char *prefix, int back, char *oid)
{
    if (!back && !sqlite3_table_column_metadata(db,"main","tags","name",NULL,NULL,NULL,NULL,NULL)) {
        sqlite3_stmt *tag;
        if (czgit_prepare(db,"SELECT oid FROM tags JOIN revisions ON rev=id WHERE name=?",&tag)) return -1;
        sqlite3_bind_text(tag,1,prefix,-1,SQLITE_STATIC);
        bool found=sqlite3_step(tag)==SQLITE_ROW && !column(tag,0,oid,65);
        czgit_done(tag);
        if (found) return 0;
    }
    if (!back && !czgit_remote_ref(db,prefix,oid)) return 0;
    if (!*prefix || prefix[strspn(prefix,"0123456789abcdef")]) return -1;
    sqlite3_stmt *s;
    if (czgit_prepare(db,"SELECT oid FROM revisions WHERE oid>=?1 AND oid<?1||'g' LIMIT 2",&s)) return -1;
    sqlite3_bind_text(s,1,prefix,-1,SQLITE_STATIC);
    int ok=sqlite3_step(s)==SQLITE_ROW && !column(s,0,oid,65) && sqlite3_step(s)==SQLITE_DONE;
    czgit_done(s);
    if (ok && back>0) {
        if (czgit_prepare(db,"WITH RECURSIVE chain(id,n) AS (SELECT id,0 FROM revisions WHERE oid=?1 "
            "UNION ALL SELECT parent,n+1 FROM chain JOIN revisions USING(id) WHERE n<?2 AND parent>id) "
            "SELECT oid FROM chain JOIN revisions USING(id) WHERE n=?2",&s)) return -1;
        sqlite3_bind_text(s,1,oid,-1,SQLITE_TRANSIENT);
        sqlite3_bind_int(s,2,back);
        ok=sqlite3_step(s)==SQLITE_ROW && !column(s,0,oid,65);
        czgit_done(s);
    }
    return ok ? 0 : -1;
}

/* Use the full IDs on every read. A replacement SD must never resolve old
 * row indices against a different snapshot. */
static int page(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    const char *sql, *table, *field;
    if (q->op == CZGIT_MESSAGE) {
        table = "revisions";
        field = "message";
        sql = "SELECT id FROM revisions WHERE oid=?1";
    } else if (q->op == CZGIT_CHECKS) {
        table = "tips";
        field = "checks";
        sql = "SELECT tips.rowid FROM tips JOIN revisions ON rev=id WHERE oid=?1";
    } else if (q->op == CZGIT_DIFF) {
        table = "patches";
        field = "patch";
        sql = "SELECT rowid FROM patches WHERE a=(SELECT id FROM revisions WHERE oid=?1)"
              " AND b=(SELECT id FROM revisions WHERE oid=?2)";
    } else return -1;

    sqlite3_stmt *s;
    if (czgit_prepare(db,sql,&s)) return -1;
    sqlite3_bind_text(s, 1, q->oid, -1, SQLITE_STATIC);
    if (q->op == CZGIT_DIFF) sqlite3_bind_text(s, 2, q->other, -1, SQLITE_STATIC);
    sqlite3_blob *blob = NULL;
    if (sqlite3_step(s) == SQLITE_ROW)
        sqlite3_blob_open(db, "main", table, field, sqlite3_column_int64(s, 0), 0, &blob);
    czgit_done(s);
    if (!blob) return -1;

    int left = sqlite3_blob_bytes(blob) - q->offset;
    int size = left > CZGIT_PAGE ? CZGIT_PAGE : left;
    int rc = size < 0 ? SQLITE_RANGE : sqlite3_blob_read(blob, out->text, size, q->offset);
    sqlite3_blob_close(blob);
    if (rc != SQLITE_OK || memchr(out->text, 0, size)) return -1;
    size_t n = size;
    while (n && size - n < 3 && !cz_utf8_validate(out->text, n)) n--;
    if ((size && !n) || !cz_utf8_validate(out->text, n)) return -1;
    out->text[n] = 0;
    out->more = n < (size_t)left;
    return 0;
}

int czgit_open_schema(sqlite3 *db)
{
    sqlite3_stmt *s=NULL;
    int version=-1;
    if (!sqlite3_prepare_v2(db,"PRAGMA user_version",-1,&s,NULL) && sqlite3_step(s)==SQLITE_ROW)
        version=sqlite3_column_int(s,0);
    sqlite3_finalize(s);
    /* Only a real two-parent commit upgrades the database. Older
     * readers must never collect a reachable second parent. */
    if (version==3) {
        if (sqlite3_table_column_metadata(db,"main","merges","parent",NULL,NULL,NULL,NULL,NULL)!=SQLITE_OK)
            version=-1;
    } else if (version==2) {
        if (sqlite3_exec(db,"CREATE TEMP TABLE IF NOT EXISTS merges(id INTEGER PRIMARY KEY,parent INTEGER)",NULL,NULL,NULL))
            version=-1;
    }
    bool local=version==2 || version==3;
    if (local && sqlite3_exec(db,
        "CREATE TEMP VIEW IF NOT EXISTS links AS SELECT id,parent FROM revisions WHERE parent IS NOT NULL "
        "UNION ALL SELECT id,parent FROM merges",NULL,NULL,NULL)) version=-1;
    return version;
}

static void query_impl(const czgit_request_t *q, czgit_reply_t *out)
{
    sqlite3 *db = NULL;
    memset(out, 0, sizeof *out);
    bool write = q->op>=CZGIT_STAGE;
    bool init = q->op==CZGIT_INIT;
    int flags = write ? SQLITE_OPEN_READWRITE : SQLITE_OPEN_READONLY;
    char path[CZGIT_REPO_FILE];
    if (q->op==CZGIT_DESTROY) { czgit_repo_destroy(q,out); return; }
    if (init && czgit_repo_vacant(q->repo,out)) return;
    if (czgit_repo_file(q->repo,path,sizeof path)) { strcpy(out->error,"Invalid repository name"); return; }
    bool cached=false;
#ifdef CZ_CZGITFS
    /* A standalone query may be the first client after an interrupted
     * session. It must be able to recover WAL before reading the schema. */
    flags=SQLITE_OPEN_READWRITE;
    db=czgitfs_session(q);
    cached=db!=NULL;
#endif
    if (!cached && sqlite3_open_v2(path,&db,flags | (init ? SQLITE_OPEN_CREATE : 0),NULL)) {
        snprintf(out->error,sizeof out->error,"Cannot open %s",path);
    } else {
        int rc=-1;
#ifdef CZ_CZGITFS
        if (!cached && sqlite3_exec(db,init ? "PRAGMA page_size=512" :
                       "PRAGMA locking_mode=EXCLUSIVE;PRAGMA journal_mode=DELETE",NULL,NULL,NULL)) {
            strcpy(out->error,"Cannot configure new store");
            sqlite3_close(db);
            return;
        }
        int version=cached ? czgitfs_version(db) : czgit_open_schema(db);
#else
        int version=czgit_open_schema(db);
#endif
        bool local=version==2 || version==3;
#ifdef CZ_CZGITFS
        if (czgitfs_check(db,q,out)) { if (!cached) sqlite3_close(db); return; }
#endif
        bool maintenance=q->op==CZGIT_COUNT || q->op==CZGIT_FSCK || q->op==CZGIT_PLAN ||
                         q->op==CZGIT_GC || q->op==CZGIT_VACUUM;
        bool replay=q->op==CZGIT_STASH_LIST || q->op==CZGIT_STASH_SHOW || q->op>=CZGIT_REVERT;
        bool shelves=maintenance || replay ||
#ifdef CZ_CZGITFS
                     q->op==CZGIT_COMMAND ||
#endif
                     q->op==CZGIT_STAGE || q->op==CZGIT_UNSTAGE ||
                     q->op==CZGIT_FILTER || q->op==CZGIT_PREVIEW;
        if (!cached && local && shelves && czgit_shelves(db,q->op==CZGIT_STASH_PUSH))
            strcpy(out->error,"Cannot access stash");
        else if (maintenance && local) rc=czgit_maintenance(db,q,out);
        else if (maintenance && version==1) strcpy(out->error,"Maintenance requires local v2 history");
        else if (init && version==0) rc=czgit_change(db,q,out);
        else if (q->op==CZGIT_REMOTE) rc=local ? czgit_run_pending(db,out) : -1;
        else if (version==1 && (write || replay || q->op==CZGIT_PREVIEW)) strcpy(out->error,"Read-only v1 snapshot");
        else if (version==1 || local) {
            bool inspect=q->op>=CZGIT_STATUS && q->op<=CZGIT_PENDING;
            /* An old v2 DB can be inspected without migrating the SD. */
            if (local && (write || inspect || q->op==CZGIT_PREVIEW) &&
                sqlite3_table_column_metadata(db,"main","staged","path",NULL,NULL,NULL,NULL,NULL)!=SQLITE_OK &&
                sqlite3_exec(db,write ?
                    "CREATE TABLE staged(branch TEXT,path TEXT,hash TEXT,PRIMARY KEY(branch,path))" :
                    "CREATE TEMP TABLE staged(branch TEXT,path TEXT,hash TEXT)",NULL,NULL,NULL)) {
                strcpy(out->error,"Cannot access index");
            } else if (inspect && local) rc=czgit_changes(db,q,out);
            else if (q->op==CZGIT_LOOKUP) rc=lookup(db,q->oid,q->offset,out->text);
            else if (local && (q->op==CZGIT_FILTER || q->op==CZGIT_PREVIEW))
                rc=czgit_filter(db,q,out);
            else if (q->op==CZGIT_COMMAND) rc=czgit_command(db,q,out);
            else if (replay) rc=czgit_replay(db,q,out);
            else if (q->op>=CZGIT_ADD_TREE) rc=czgit_worktree(db,q,out);
            else if (write) rc=czgit_change(db,q,out);
            else if (q->op==CZGIT_HISTORY || q->op==CZGIT_WALK) {
                /* Advertise extended CLI slots without changing the port ABI. */
                if (q->op==CZGIT_HISTORY) strcpy(out->token,"cli-v2");
                out->history.writable=local;
                rc=history(db,q,&out->history);
            } else if (local && q->op==CZGIT_DIFF) rc=czgit_patch(db,q,out);
            else rc=page(db,q,out);
        }
        if (rc && !*out->error) strcpy(out->error,"Invalid or changed repository");
    }
    if (!cached) sqlite3_close(db);
}

void czgit_query(const czgit_request_t *q, czgit_reply_t *out)
{
#ifdef CZ_CZGITFS
    czgitfs_enter();
#endif
    query_impl(q,out);
#ifdef CZ_CZGITFS
    czgitfs_leave();
#endif
}
#endif
