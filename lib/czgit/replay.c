#ifdef CZ_CZGIT
#include "resolve.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/utf8.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>

#define NEXT CZGIT_ROOT ".next"
#define PREV CZGIT_ROOT ".prev"
#define HEAD_FILES "SELECT path,hash FROM files WHERE rev=(SELECT rev FROM tips WHERE name=?1)"

static int run(sqlite3 *db, const char *sql)
{
    return sqlite3_exec(db,sql,NULL,NULL,NULL)==SQLITE_OK ? 0 : -1;
}

static int fail(czgit_reply_t *out, const char *error)
{
    strlcpy(out->error,error,sizeof out->error);
    return -1;
}

/* Stashes are repository-wide. Each changed path keeps three immutable
 * blob IDs. NULL denotes absence, including an index deletion. */
int czgit_shelves(sqlite3 *db, bool create)
{
    if (sqlite3_table_column_metadata(db,"main","shelves","id",NULL,NULL,NULL,NULL,NULL)) {
        if (create) {
            if (run(db,"BEGIN;CREATE TABLE shelves(id INTEGER PRIMARY KEY AUTOINCREMENT,branch TEXT,note TEXT);"
                       "CREATE TABLE saves(sid INTEGER,path TEXT,base TEXT,idx TEXT,work TEXT,"
                       "PRIMARY KEY(sid,path));COMMIT")) return -1;
        } else if (run(db,"CREATE TEMP TABLE shelves(id,branch,note);"
                          "CREATE TEMP TABLE saves(sid,path,base,idx,work)")) return -1;
    }
    return run(db,"CREATE TEMP VIEW held AS SELECT path,base hash FROM saves WHERE base IS NOT NULL "
                  "UNION ALL SELECT path,idx FROM saves WHERE idx IS NOT NULL "
                  "UNION ALL SELECT path,work FROM saves WHERE work IS NOT NULL");
}

/* Match status: first column compares index to base, second compares
 * work to index. The header records the branch at capture time. */
static int describe(sqlite3 *db, const char *id, int offset, czgit_reply_t *out)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,
        "SELECT path,CASE WHEN idx IS base THEN ' ' WHEN idx IS NULL THEN 'D' "
        "WHEN base IS NULL THEN 'A' ELSE 'M' END,"
        "CASE WHEN work IS idx THEN ' ' WHEN work IS NULL THEN 'D' "
        "WHEN idx IS NULL THEN 'A' ELSE 'M' END FROM saves WHERE sid=? ORDER BY path LIMIT 6 OFFSET ?",
        -1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,id,-1,SQLITE_STATIC);
    sqlite3_bind_int(s,2,offset);
    if (offset) *out->text=0;
    int rc, n=0;
    while ((rc=sqlite3_step(s))==SQLITE_ROW && n++<5) {
        size_t used=strlen(out->text);
        sqlite3_snprintf(sizeof out->text-used,out->text+used,"%s%s%s %s",used?"\n":"",
                         sqlite3_column_text(s,1),sqlite3_column_text(s,2),sqlite3_column_text(s,0));
    }
    out->more=rc==SQLITE_ROW;
    sqlite3_finalize(s);
    return rc==SQLITE_DONE || out->more ? 0 : -1;
}

static int shelf(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out, char id[32])
{
    sqlite3_stmt *s;
    if (q->slot<0 || sqlite3_prepare_v2(db,"SELECT id,branch,note FROM shelves ORDER BY id DESC LIMIT 2 OFFSET ?",
                                        -1,&s,NULL)) return -1;
    sqlite3_bind_int(s,1,q->slot);
    int rc=sqlite3_step(s);
    if (rc==SQLITE_ROW) {
        sqlite3_snprintf(32,id,"%lld",sqlite3_column_int64(s,0));
        if (q->op==CZGIT_STASH_LIST || q->op==CZGIT_STASH_SHOW) {
            strcpy(out->stash_id,id);
            sqlite3_snprintf(sizeof out->text,out->text,"stash@{%d} %s  %s",q->slot,
                             sqlite3_column_text(s,1),sqlite3_column_text(s,2));
            out->more=sqlite3_step(s)==SQLITE_ROW;
        }
    }
    sqlite3_finalize(s);
    if (q->op==CZGIT_STASH_SHOW && rc==SQLITE_ROW) {
        if (*q->other && strcmp(q->other,id)) return fail(out,"Stash list changed");
        out->next_slot=out->more;
        return describe(db,id,q->offset,out);
    }
    if (rc==SQLITE_ROW || (rc==SQLITE_DONE && q->op==CZGIT_STASH_LIST && !q->slot)) return 0;
    return fail(out,"Stash not found");
}

static int discard(sqlite3 *db, const char *id)
{
    if (czgit_exec(db,"DELETE FROM saves WHERE sid=?",id) ||
        czgit_exec(db,"DELETE FROM shelves WHERE id=?",id) || sqlite3_changes(db)!=1) return -1;
    /* Dropped-only blobs are collected by GC. */
    return 0;
}

static int full_path(char *path, const char *root, const char *rel)
{
    size_t n=strlen(root);
    if (!rel || !*rel || *rel=='/' || strpbrk(rel,"\\:\r\n") ||
        cz_path_join(path,CZ_PATH_MAX,root,rel) || strncmp(path,root,n) ||
        path[n]!='/' || strcmp(path+n+1,rel)) return -1;
    return 0;
}

static int capture(sqlite3 *db, const czgit_request_t *q, const char *root, czgit_reply_t *out)
{
    if (!cz_utf8_validate(q->message,strlen(q->message))) return fail(out,"Invalid stash message");
#ifdef CZ_CZGITFS
    (void)root;
    if (czgit_exec(db,"INSERT INTO shelves(branch,note) VALUES(?,?)",q->branch,
                   *q->message?q->message:"Work in progress")) return -1;
    char id[32];
    sqlite3_snprintf(sizeof id,id,"%lld",sqlite3_last_insert_rowid(db));
    if (czgit_exec(db,"WITH paths AS (SELECT path FROM overlay WHERE tree=?2 UNION "
                      "SELECT path FROM staged WHERE branch=?1), "
                      "heads AS MATERIALIZED (SELECT path,cz_head(?1,path) hash FROM paths),"
                      "state AS (SELECT h.path,h.hash base,CASE WHEN i.path IS NULL THEN h.hash ELSE i.hash END idx,"
                      "CASE WHEN o.path IS NULL THEN h.hash ELSE nullif(o.hash,'') END work "
                      "FROM heads h LEFT JOIN staged i ON i.branch=?1 AND i.path=h.path "
                      "LEFT JOIN overlay o ON o.tree=?2 AND o.path=h.path) "
                      "INSERT INTO saves SELECT ?3,path,base,idx,work FROM state "
                      "WHERE (base IS NOT idx OR idx IS NOT work) AND (base IS NOT NULL OR idx IS NOT NULL OR ?4='-u')",
                   q->branch,q->path,id,q->other)) return -1;
    int count=sqlite3_changes(db);
#else
    if (run(db,"CREATE TEMP TABLE disk(path TEXT PRIMARY KEY)")) return -1;
    if (!strcmp(q->other,"-u")) {
        char dir[CZ_PATH_MAX];
        strcpy(dir,root);
        sqlite3_stmt *ins;
        if (sqlite3_prepare_v2(db,"INSERT INTO disk VALUES(?)",-1,&ins,NULL)) return -1;
        int count=czgit_inventory(dir,0,ins,strlen(dir)+1);
        sqlite3_finalize(ins);
        if (count<0) return fail(out,"Cannot enumerate worktree");
    }
    if (czgit_exec(db,"INSERT INTO shelves(branch,note) VALUES(?,?)",q->branch,
                   *q->message?q->message:"Work in progress")) return -1;
    char id[32];
    sqlite3_snprintf(sizeof id,id,"%lld",sqlite3_last_insert_rowid(db));
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,
        "WITH h AS (" HEAD_FILES "), i AS (SELECT path,hash FROM staged WHERE branch=?1),"
        " paths AS (SELECT path FROM h UNION SELECT path FROM i UNION SELECT path FROM disk)"
        " SELECT paths.path,h.hash,CASE WHEN i.path IS NULL THEN h.hash ELSE i.hash END FROM paths"
        " LEFT JOIN h USING(path) LEFT JOIN i USING(path)",-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->branch,-1,SQLITE_STATIC);
    int rc, count=0;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *rel=(const char *)sqlite3_column_text(s,0);
        const char *base=(const char *)sqlite3_column_text(s,1);
        const char *idx=(const char *)sqlite3_column_text(s,2);
        char path[CZ_PATH_MAX], hash[65]="";
        if (full_path(path,root,rel)) break;
        cz_stat_t st;
        int err=cz_stat(path,&st);
        if (err!=-CZ_ENOENT && (err || st.is_dir || czgit_save_blob(db,path,hash,out))) break;
        if (!strcmp(base?base:"",hash) && !strcmp(idx?idx:"",hash)) continue;
        if (czgit_exec(db,"INSERT INTO saves VALUES(?,?,?,?,?)",id,rel,base,idx,*hash?hash:NULL)) break;
        count++;
    }
    sqlite3_finalize(s);
    if (rc!=SQLITE_DONE) return -1;
#endif
    if (!count) return fail(out,"No changes to stash");
    if (czgit_exec(db,"INSERT INTO delta SELECT path,work,base,base FROM saves WHERE sid=?",id) ||
        czgit_exec(db,"DELETE FROM staged WHERE branch=?",q->branch)) return -1;
    snprintf(out->text,sizeof out->text,"Saved stash@{0} (%d paths)",count);
    return 0;
}

/* Apply only the source commit's delta, never its entire tree. Swapping
 * the endpoints yields the inverse. Keep the original history intact. */
/* Revision numbers decrease over time. A best common ancestor has no
 * child in the common set. Refuse criss-cross bases instead of guessing. */
int czgit_merge_base(sqlite3 *db, const czgit_request_t *q, int *base, int *tip)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,
        "WITH RECURSIVE a(id) AS (SELECT id FROM revisions WHERE oid=?1 UNION "
        "SELECT parent FROM links JOIN a USING(id)),"
        "b(id) AS (SELECT id FROM revisions WHERE oid=?2 UNION "
        "SELECT parent FROM links JOIN b USING(id)),"
        "shared(id) AS (SELECT id FROM a INTERSECT SELECT id FROM b) "
        "SELECT id,(SELECT id FROM revisions WHERE oid=?1),(SELECT id FROM revisions WHERE oid=?2) "
        "FROM shared WHERE id NOT IN (SELECT parent FROM links JOIN shared USING(id)) LIMIT 2",
        -1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->oid,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,q->other,-1,SQLITE_STATIC);
    int mode=-1;
    if (sqlite3_step(s)==SQLITE_ROW) {
        *base=sqlite3_column_int(s,0);
        *tip=sqlite3_column_int(s,2);
        mode=*base==*tip ? 0 : *base==sqlite3_column_int(s,1) ? 1 : 2;
        if (sqlite3_step(s)!=SQLITE_DONE) mode=-1;
    }
    sqlite3_finalize(s);
    return mode;
}

static int tree_delta(sqlite3 *db, int from, int to)
{
    sqlite3_stmt *s;
    const char *sql=
#ifdef CZ_CZGITFS
        czgit_packed(db) ? CZGIT_TREE_DELTA("?1","?2")
        "INSERT INTO delta SELECT path,old,new,new FROM changes" :
#endif
        "WITH a AS (SELECT path,hash FROM files WHERE rev=?1),"
        "b AS (SELECT path,hash FROM files WHERE rev=?2),"
        "paths AS (SELECT path FROM a UNION SELECT path FROM b) "
        "INSERT INTO delta SELECT paths.path,a.hash,b.hash,b.hash FROM paths "
        "LEFT JOIN a USING(path) LEFT JOIN b USING(path) WHERE a.hash IS NOT b.hash";
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    sqlite3_bind_int(s,1,from);
    sqlite3_bind_int(s,2,to);
    int rc=sqlite3_step(s);
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

static int commit_delta(sqlite3 *db, const czgit_request_t *q, czgit_request_t *record)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT id,parent,message FROM revisions WHERE oid=?",-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->other,-1,SQLITE_STATIC);
    if (sqlite3_step(s)!=SQLITE_ROW || sqlite3_column_type(s,1)==SQLITE_NULL ||
        !sqlite3_column_text(s,2)) {
        sqlite3_finalize(s);
        return -1;
    }
    bool undo=q->op==CZGIT_REVERT;
    int child=sqlite3_column_int(s,0), parent=sqlite3_column_int(s,1);
    const char *msg=(const char *)sqlite3_column_text(s,2);
    if (undo) {
        size_t n=cz_utf8_truncate(msg,strcspn(msg,"\r\n"),410);
        snprintf(record->message,sizeof record->message,"Revert \"%.*s\"\n\nReverts %s",(int)n,msg,q->other);
    } else strlcpy(record->message,msg,sizeof record->message);
    sqlite3_finalize(s);
    return tree_delta(db,undo?child:parent,undo?parent:child);
}

#ifdef CZ_CZGITFS
/* Replay can advance tips several times. Nested VFS reads, including the
 * local side of a conflict, must still see the pre-operation checkout. */
static int pin_checkout(sqlite3 *db)
{
    return run(db,"CREATE TEMP VIEW working AS "
                  "SELECT w.name tree,f.path,f.hash,0 mtime FROM worktrees w "
                  "JOIN initial t ON t.name=w.branch JOIN files f ON f.rev=t.rev "
                  "WHERE NOT EXISTS (SELECT 1 FROM overlay WHERE tree=w.name AND path=f.path) "
                  "UNION ALL SELECT tree,path,hash,mtime FROM overlay WHERE hash IS NOT NULL");
}

static int apply_virtual(sqlite3 *db,const char *root,bool merge,resolution_t *res)
{
    const char *tree=root+strlen(CZGIT_ROOT);
    if (czgitfs_busy(tree,false)) return fail(res->out,"Finish writing files first");
    if (czgit_exec(db,"CREATE TEMP TABLE edits AS SELECT d.path,d.base,d.work,w.hash actual "
                      "FROM delta d LEFT JOIN working w ON w.tree=? AND w.path=d.path "
                      "WHERE d.base IS NOT d.work",tree)) return -1;
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT path,base,work FROM edits WHERE base IS NOT actual ORDER BY path",
                           -1,&s,NULL)) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *rel=(const char *)sqlite3_column_text(s,0);
        const char *old=(const char *)sqlite3_column_text(s,1);
        const char *next=(const char *)sqlite3_column_text(s,2);
        char path[CZ_PATH_MAX],before[65],after[65],*data=NULL;
        if (full_path(path,root,rel)) break;
        int size=-1;
        if (merge && old && next) {
            strlcpy(before,old,sizeof before);
            strlcpy(after,next,sizeof after);
            size=czgit_merge_local(db,path,before,after,&data,res);
        }
        if (size<0) {
            if (!*res->out->error || res->waiting)
                snprintf(res->out->error,sizeof res->out->error,"Local change: %.60s%s",
                         path,res->waiting?" (czgit resolve)":"");
            break;
        }
        int err=czgit_blob(db,data,size,after);
        cz_free(data);
        if (err || czgit_exec(db,"UPDATE edits SET work=? WHERE path=?",after,rel)) break;
    }
    sqlite3_finalize(s);
    if (rc!=SQLITE_DONE) return -1;
    /* HEAD is already updated. Only a local difference needs an override. */
    if (czgit_exec(db,"CREATE TEMP TABLE retired_overlay AS SELECT hash FROM overlay "
                      "WHERE tree=? AND hash<>'' AND path IN (SELECT path FROM edits)",tree) ||
        czgit_exec(db,"DELETE FROM overlay WHERE tree=? AND path IN (SELECT path FROM edits)",tree) ||
        czgit_exec(db,"INSERT INTO overlay SELECT ?1,e.path,e.work,0 FROM edits e "
                      "WHERE e.work IS NOT (SELECT cz_head(branch,e.path) FROM worktrees WHERE name=?1)",tree))
        return -1;
    if (czgit_exec(db,"DELETE FROM overlay WHERE tree=?1 AND hash IS "
                      "(SELECT cz_head(branch,overlay.path) FROM worktrees WHERE name=?1)",tree)) return -1;
    /* Match FAT publication: prune parents of removed files, but keep
     * unrelated empty directories and parents with surviving children. */
    if (czgit_exec(db,"DELETE FROM overlay WHERE tree=?1 AND hash='' AND EXISTS "
                      "(SELECT 1 FROM edits e WHERE e.work IS NULL AND "
                      "substr(e.path,1,length(overlay.path)+1)=overlay.path||'/') AND NOT EXISTS "
                      "(SELECT 1 FROM main.working w WHERE w.tree=?1 AND w.hash<>'' AND "
                      "substr(w.path,1,length(overlay.path)+1)=overlay.path||'/')",tree)) return -1;
    /* A replay can replace an unstaged edit. Reclaim only superseded
     * versions, preserving snapshots still held by another checkout. */
    if (czgit_packed(db)) {
        if (czgit_collect_candidates(db,"SELECT hash FROM retired_overlay")) return -1;
    } else if (run(db,"DELETE FROM blobs WHERE hash IN (SELECT hash FROM retired_overlay) "
               "AND NOT EXISTS(SELECT 1 FROM overlay WHERE hash=blobs.hash) "
               "AND NOT EXISTS(SELECT 1 FROM staged WHERE hash=blobs.hash) "
               "AND NOT EXISTS(SELECT 1 FROM held WHERE hash=blobs.hash) "
               "AND NOT EXISTS(SELECT 1 FROM files WHERE hash=blobs.hash)")) return -1;
    /* Reject file/directory collisions with untracked paths. */
    if (czgit_exec(db,"SELECT 1 FROM edits e JOIN main.working w ON w.tree=? WHERE e.work IS NOT NULL AND "
                      "(substr(w.path,1,length(e.path)+1)=e.path||'/' OR "
                      "(w.hash<>'' AND substr(e.path,1,length(w.path)+1)=w.path||'/')) LIMIT 1",tree))
        return fail(res->out,"Conflicting file and directory");
    return 0;
}
#else
/* Keep recovery state outside SQLite: a failed COMMIT can automatically
 * roll back temp tables. Only touched files move through .next and .prev. */
typedef struct file_step {
    struct file_step *next;
    unsigned number;
    bool prepared, saved, published;
    char before[65], after[65];
    char path[];
} file_step;

static bool absent(const char *path)
{
    cz_stat_t st;
    return cz_stat(path,&st)==-CZ_ENOENT;
}

static bool matches(const char *path, const char *hash, czgit_reply_t *out)
{
    if (!*hash) return absent(path);
    char got[65];
    return !czgit_save_blob(NULL,path,got,out) && !strcmp(got,hash);
}

static int parent_dir(char *path)
{
    char *slash=strrchr(path,'/');
    *slash=0;
    int rc=cz_mkdir_p(path);
    *slash='/';
    return rc;
}

static void trim_dirs(char *path, size_t root_len)
{
    char *slash;
    while ((slash=strrchr(path,'/')) && (size_t)(slash-path)>root_len) {
        *slash=0;
        if (cz_unlink(path)) break;
    }
}

static void temp_name(char *buf, const char *dir, unsigned number)
{
    snprintf(buf,64,"%s/%u",dir,number);
}

static int prepare(sqlite3 *db, const char *root, file_step **steps, bool overlay, resolution_t *res, bool preview)
{
    czgit_reply_t *out=res->out;
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT path,base,work,data FROM delta LEFT JOIN blobs ON hash=work "
                              "WHERE base IS NOT work ORDER BY path",-1,&s,NULL)) return -1;
    unsigned number=0;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        char path[CZ_PATH_MAX], temp[64];
        if (full_path(path,root,(const char *)sqlite3_column_text(s,0))) break;
        file_step *step=cz_calloc(1,sizeof *step+strlen(path)+1);
        if (!step) break;
        strcpy(step->path,path);
        step->number=number++;
        step->next=*steps;
        *steps=step;
        const char *old=(const char *)sqlite3_column_text(s,1);
        const char *new_hash=(const char *)sqlite3_column_text(s,2);
        if (old) strlcpy(step->before,old,sizeof step->before);
        if (new_hash) strlcpy(step->after,new_hash,sizeof step->after);
        char *local=NULL;
        int size;
        const void *data;
        if (!matches(path,step->before,out)) {
            if (!overlay || !old || !new_hash || *out->error ||
                (size=czgit_merge_local(db,path,step->before,step->after,&local,res))<0) {
                if (!*out->error || res->waiting) snprintf(out->error,sizeof out->error,"Local change: %.60s%s",path,res->waiting?" (czgit resolve)":"");
                break;
            }
            data=local;
        } else {
            if (!new_hash) continue;
            if (sqlite3_column_type(s,3)!=SQLITE_BLOB) break;
            size=sqlite3_column_bytes(s,3);
            data=sqlite3_column_blob(s,3);
            if (size>CZGIT_FILE_LIMIT || (size && !data)) break;
        }
        if (preview) { cz_free(local); continue; }
        temp_name(temp,NEXT,step->number);
        cz_file_t *f;
        if (cz_open(temp,CZ_O_CREAT|CZ_O_EXCL|CZ_O_WRONLY,&f)) { cz_free(local); break; }
        step->prepared=true;
        bool ok=(!size || cz_write(f,data,size)==size) && !cz_fsync(f);
        cz_free(local);
        if (cz_close(f) || !ok || !matches(temp,step->after,out)) break;
    }
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

static int publish(file_step *steps, czgit_reply_t *out)
{
    for (file_step *p=steps;p;p=p->next) {
        char tmp[64];
        if (*p->before) {
            temp_name(tmp,PREV,p->number);
            if (!absent(tmp) || cz_rename(p->path,tmp)) return -1;
            p->saved=true;
            if (!matches(tmp,p->before,out)) return -1;
        }
        if (p->prepared) {
            temp_name(tmp,NEXT,p->number);
            if (parent_dir(p->path) || !absent(p->path) || cz_rename(tmp,p->path)) return -1;
            p->prepared=false;
            p->published=true;
        }
    }
    return 0;
}

static bool finish(file_step *steps, bool committed, size_t root_len, czgit_reply_t *out)
{
    bool ok=true;
    while (steps) {
        file_step *p=steps;
        steps=p->next;
        char tmp[64];
        if (!committed && p->published) {
            temp_name(tmp,NEXT,p->number);
            if (!matches(p->path,p->after,out) || !absent(tmp) || cz_rename(p->path,tmp)) ok=false;
            else p->prepared=true;
        }
        if (p->prepared) {
            temp_name(tmp,NEXT,p->number);
            if (cz_unlink(tmp)) ok=false;
        }
        if (p->saved) {
            temp_name(tmp,PREV,p->number);
            if (committed) {
                if (!matches(tmp,p->before,out) || cz_unlink(tmp)) ok=false;
                if (!*p->after) trim_dirs(p->path,root_len);
            } else if (!absent(p->path) || cz_rename(tmp,p->path)) ok=false;
        }
        cz_free(p);
    }
    return ok;
}

#endif

/* The caller owns BEGIN IMMEDIATE and has built delta from actual disk hashes. */
int czgit_publish_delta(sqlite3 *db,const char *root,const char *op,czgit_reply_t *out)
{
    resolution_t res={.db=db,.out=out};
#ifdef CZ_CZGITFS
    if (pin_checkout(db) || apply_virtual(db,root,false,&res) || czgit_logged_commit(db,op)) {
        run(db,"ROLLBACK");
        return -1;
    }
    czgitfs_switched(root+strlen(CZGIT_ROOT));
    return 0;
#else
    file_step *steps=NULL;
    bool next=absent(NEXT) && absent(PREV) && !cz_mkdir(NEXT);
    bool prev=next && !cz_mkdir(PREV);
    bool ok=prev && !prepare(db,root,&steps,false,&res,false) && !publish(steps,out) &&
            !czgit_logged_commit(db,op);
    if (!ok) run(db,"ROLLBACK");
    bool clean=finish(steps,ok,strlen(root),out);
    if (prev && cz_unlink(PREV)) clean=false;
    if (next && cz_unlink(NEXT)) clean=false;
    if (!clean) return fail(out,"Inspect worktree staging directories");
    return ok ? 0 : -1;
#endif
}

/* "current" is the virtual index. Squash/fixup patches accumulate here
 * without creating intermediate revisions or publishing worktree files. */
static int finish_group(sqlite3 *db, czgit_request_t *record, int *head, czgit_reply_t *out)
{
    if (!*record->message) return 0;
    if (czgit_exec(db,"WITH old AS (SELECT path,hash FROM files JOIN tips USING(rev) WHERE name=?1),"
                      "paths AS (SELECT path FROM old UNION SELECT path FROM current) "
                      "INSERT INTO staged SELECT ?1,paths.path,current.hash FROM paths "
                      "LEFT JOIN old USING(path) LEFT JOIN current USING(path) WHERE old.hash IS NOT current.hash",
                   record->branch)) return -1;
    if (!sqlite3_changes(db) && record->op!=CZGIT_MERGE) return 0;
    if (czgit_record(db,record,out)) return -1;
    if (record->dest && record->op==CZGIT_RECORD) {
        char source[16];
        snprintf(source,sizeof source,"%d",record->dest);
        if (czgit_exec(db,"UPDATE revisions SET lane=(SELECT lane FROM revisions WHERE id=?) "
                          "WHERE id=(SELECT min(id) FROM revisions)",source)) return -1;
    }
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT id,oid FROM revisions ORDER BY id LIMIT 1",-1,&s,NULL)) return -1;
    bool found=sqlite3_step(s)==SQLITE_ROW && sqlite3_column_text(s,1);
    if (found) {
        *head=sqlite3_column_int(s,0);
        strlcpy(record->oid,(const char *)sqlite3_column_text(s,1),sizeof record->oid);
    }
    sqlite3_finalize(s);
    return found ? 1 : -1;
}

/* The replay order is topological (older IDs are larger). Keep the
 * immutable source graph separate from the map populated during replay. */
static int graph_parent(sqlite3 *db, int id, int onto, bool cousins, int *rev, char oid[65])
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT id,oid FROM revisions WHERE id=coalesce("
        "(SELECT dst FROM rewritten WHERE src=?1),CASE WHEN NOT EXISTS("
        "SELECT 1 FROM graph WHERE id=?1) THEN ?2 END)",-1,&s,NULL)) return -1;
    sqlite3_bind_int(s,1,id);
    sqlite3_bind_int(s,2,cousins ? onto : id);
    bool ok=sqlite3_step(s)==SQLITE_ROW && sqlite3_column_text(s,1);
    if (ok) {
        *rev=sqlite3_column_int(s,0);
        strlcpy(oid,(const char *)sqlite3_column_text(s,1),65);
    }
    sqlite3_finalize(s);
    return ok ? 0 : -1;
}

static int graph_tip(sqlite3 *db, const char *branch, int rev)
{
    char id[16];
    snprintf(id,sizeof id,"%d",rev);
    return czgit_exec(db,"UPDATE tips SET rev=?,summary='',checks='' WHERE name=?",id,branch) ||
           sqlite3_changes(db)!=1 ? -1 : 0;
}

/* A linear rebase and each editable stretch of a graph share the
 * same virtual index, conflict decisions and squash semantics. */
typedef struct {
    int total, step, done, folded;
} progress_t;

static int replay_series(sqlite3 *db, const czgit_request_t *q, resolution_t *res,
                         int *result, const char *initial, int base, int old, progress_t *progress)
{
    czgit_reply_t *out=res->out;
    sqlite3_stmt *s;
    bool planned=q->slot!=CZ_LINEAR;
    bool graph=q->slot==CZ_RUN_MERGES || q->slot==CZ_RUN_COUSINS;
    int upstream=*result,rc;
    /* Keep an unchanged prefix by identity. A following squash or fixup
     * still needs its preceding pick, even across dropped rows. */
    char start[65];
    strcpy(start,initial);
    int kept=0;
    if (planned) {
        if (sqlite3_prepare_v2(db,"SELECT id,parent,oid,action,coalesce((SELECT n.action FROM todo n "
            "WHERE n.pos>t.pos AND n.action!='drop' ORDER BY n.pos LIMIT 1),'') FROM todo t ORDER BY pos",
            -1,&s,NULL)) return -1;
        while ((rc=sqlite3_step(s))==SQLITE_ROW) {
            const char *next=(const char *)sqlite3_column_text(s,4);
            if (sqlite3_column_int(s,1)!=upstream || strcmp((const char *)sqlite3_column_text(s,3),"pick") ||
                !strcmp(next,"squash") || !strcmp(next,"fixup")) break;
            upstream=sqlite3_column_int(s,0);
            strlcpy(start,(const char *)sqlite3_column_text(s,2),sizeof start);
            kept++;
        }
        sqlite3_finalize(s);
        if (rc!=SQLITE_DONE && rc!=SQLITE_ROW) return -1;
    }
    if (!graph && kept==progress->total && upstream==old) {
        *result=old;
        progress->step=progress->done=kept;
        return 0;
    }
    if (graph_tip(db,q->branch,upstream)) return -1;
    czgit_request_t record={.op=CZGIT_RECORD};
    strcpy(record.branch,q->branch);
    strcpy(record.other,q->path);
    strcpy(record.oid,start);
    if (planned) strcpy(record.path,q->oid);
    int head=upstream,done=kept,step=0,folded=0;
    if (run(db,"DELETE FROM current") ||
        czgit_exec(db,CZGIT_SNAPSHOT(db,"(SELECT rev FROM tips WHERE name=?)","INSERT INTO current ",""),q->branch) ||
        sqlite3_prepare_v2(db,"SELECT id,parent,oid,message,action FROM todo ORDER BY pos",-1,&s,NULL)) return -1;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        int child=sqlite3_column_int(s,0),parent=sqlite3_column_int(s,1);
        const char *oid=(const char *)sqlite3_column_text(s,2);
        const char *msg=(const char *)sqlite3_column_text(s,3);
        const char *act=(const char *)sqlite3_column_text(s,4);
        if (!oid || !msg || !act || (!planned && parent!=base)) break;
        base=child;
        snprintf(res->step,sizeof res->step,"%d/%d %.8s",progress->step+(++step),progress->total,oid);
        if (step<=kept || !strcmp(act,"drop")) continue;
        bool squash=!strcmp(act,"squash"),fixup=!strcmp(act,"fixup");
        if (!squash && !fixup) {
            if (strcmp(act,"pick") && strcmp(act,"reword")) break;
            int wrote=finish_group(db,&record,&head,out);
            if (wrote<0) break;
            done+=wrote;
            *record.message=0;
            if (graph) record.dest=child;
        }
        size_t len=cz_utf8_truncate(msg,strcspn(msg,"\r\n"),sizeof res->subject-1);
        memcpy(res->subject,msg,len);
        res->subject[len]=0;
        size_t before=strlen(res->summary);
        res->skip=false;
        if (run(db,"DELETE FROM delta") || tree_delta(db,parent,child)) break;
        if (czgit_resolve_delta(db,res)) {
            if (!res->skip) break;
            snprintf(res->summary+before,sizeof res->summary-before,"Skipped %s\n",res->step);
            continue;
        }
        if (run(db,"DELETE FROM current WHERE path IN (SELECT path FROM delta WHERE work IS NULL);"
                   "INSERT OR REPLACE INTO current SELECT path,work FROM delta WHERE work IS NOT NULL")) break;
        if (*record.message) {
            folded++;
            if (fixup) continue;
            if (strlcat(record.message,"\n\n",sizeof record.message)>=sizeof record.message) {
                fail(out,"Squash message too long; use fixup");
                break;
            }
        }
        if (strlcat(record.message,msg,sizeof record.message)>=sizeof record.message) {
            fail(out,"Squash message too long; use fixup");
            break;
        }
    }
    sqlite3_finalize(s);
    if (rc!=SQLITE_DONE || (!planned && base!=old)) return -1;
    int wrote=finish_group(db,&record,&head,out);
    if (wrote<0) return -1;
    *result=head;
    progress->step+=step;
    progress->done+=done+wrote;
    progress->folded+=folded;
    return 0;
}

static int rebase_graph(sqlite3 *db, const czgit_request_t *q, resolution_t *res)
{
    czgit_reply_t *out=res->out;
    czgit_request_t record={0};
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT h.id,d.id,steps.oid FROM steps "
        "JOIN revisions h ON h.oid=?1 JOIN revisions d ON d.oid=?2 "
        "WHERE tree=?3 AND pos=0 AND action='upstream'",-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->oid,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,q->other,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,3,q->path,-1,SQLITE_STATIC);
    int old=0,onto=0;
    if (sqlite3_step(s)==SQLITE_ROW) {
        old=sqlite3_column_int(s,0);
        onto=sqlite3_column_int(s,1);
        strcpy(record.oid,q->oid);
        strlcpy(record.other,(const char *)sqlite3_column_text(s,2),sizeof record.other);
    }
    sqlite3_finalize(s);
    int base,tip;
    if (!*record.other || czgit_merge_base(db,&record,&base,&tip)<0)
        return fail(out,"Missing or multiple merge bases");
    if (base==onto && tip==onto && q->slot==CZ_MERGES) {
        strcpy(out->text,"Already up to date");
        return 0;
    }
    if (run(db,"CREATE TEMP TABLE graph(id INTEGER PRIMARY KEY,p INTEGER,m INTEGER,oid TEXT,msg TEXT);"
               "CREATE TEMP TABLE rewritten(src INTEGER PRIMARY KEY,dst INTEGER NOT NULL)") ||
        czgit_exec(db,"WITH RECURSIVE a(id) AS (SELECT id FROM revisions WHERE oid=?1 UNION "
                      "SELECT parent FROM links JOIN a USING(id)),"
                      "b(id) AS (SELECT id FROM revisions WHERE oid=?2 UNION "
                      "SELECT parent FROM links JOIN b USING(id)) "
                      "INSERT INTO graph SELECT r.id,r.parent,m.parent,r.oid,r.message FROM a "
                      "JOIN revisions r USING(id) LEFT JOIN merges m USING(id) WHERE a.id NOT IN b",
                   q->oid,record.other)) return -1;
    int total=sqlite3_changes(db);
    char stop[16],dest[16];
    snprintf(stop,sizeof stop,"%d",base);
    snprintf(dest,sizeof dest,"%d",onto);
    bool edit=q->slot==CZ_RUN_MERGES || q->slot==CZ_RUN_COUSINS;
    bool cousins=q->slot==CZ_COUSINS || q->slot==CZ_RUN_COUSINS;
    if (czgit_exec(db,"INSERT INTO rewritten VALUES(?,?)",stop,dest)) return -1;
    if (edit) {
        /* Only the last slot of a run can have outside dependants.
         * Route both merge parents through those stable output slots. */
        if (czgit_layout(db,q->path) ||
            run(db,"CREATE TEMP TABLE todo(pos INTEGER PRIMARY KEY,id INTEGER,parent INTEGER,oid TEXT,"
                   "message TEXT,action TEXT);"
                   "CREATE TEMP TABLE plan(pos INTEGER PRIMARY KEY,tail INTEGER,id INTEGER,parent INTEGER,"
                   "oid TEXT,message TEXT,action TEXT);CREATE INDEX plan_tail ON plan(tail)") ||
            czgit_exec(db,"INSERT INTO plan SELECT pos,l.tail,g.id,g.p,g.oid,coalesce(msg_override,g.msg),action "
                          "FROM (SELECT pos,oid,action,msg AS msg_override FROM steps WHERE tree=?) "
                          "JOIN layout l USING(pos) JOIN graph g USING(oid)",q->path) ||
            sqlite3_changes(db)!=total ||
            sqlite3_prepare_v2(db,"SELECT l.tail,g.p,g.m,g.oid,t.message,t.action FROM layout l "
                "JOIN graph g USING(id) JOIN plan t USING(pos) WHERE l.pos>? AND l.pos=(SELECT min(pos) FROM layout "
                "WHERE tail=l.tail) ORDER BY l.pos LIMIT 1",-1,&s,NULL))
            return fail(out,sqlite3_errcode(db) ? sqlite3_errmsg(db) : "Graph plan size mismatch");
    } else if (sqlite3_prepare_v2(db,"SELECT id,p,m,oid,msg FROM graph ORDER BY id DESC",-1,&s,NULL)) return -1;
    progress_t progress={.total=total};
    int rc,head=onto,merged=0,skipped=0,last=0;
    strcpy(record.branch,q->branch);
    strcpy(record.other,q->path);
    for (;;) {
        if (edit) sqlite3_bind_int(s,1,progress.step);
        rc=sqlite3_step(s);
        if (rc!=SQLITE_ROW) break;
        int id=sqlite3_column_int(s,0),p=sqlite3_column_int(s,1),m=sqlite3_column_int(s,2);
        bool merge=sqlite3_column_type(s,2)!=SQLITE_NULL;
        const char *oid=(const char *)sqlite3_column_text(s,3);
        const char *msg=(const char *)sqlite3_column_text(s,4);
        int second=0;
        if (!oid || !msg || sqlite3_column_type(s,1)!=SQLITE_INTEGER || p<=id ||
            graph_parent(db,p,onto,cousins,&head,record.oid) ||
            (merge && (m<=id || graph_parent(db,m,onto,cousins,&second,record.path)))) {
            fail(out,"Missing rebase parent");
            break;
        }
        /* Release the plan cursor before changing the virtual index. */
        char source[65],message[512];
        bool reword=edit && strcmp((const char *)sqlite3_column_text(s,5),"pick");
        if (edit) {
            if (strlcpy(source,oid,sizeof source)>=sizeof source ||
                strlcpy(message,msg,sizeof message)>=sizeof message) break;
            oid=source;
            msg=message;
            sqlite3_reset(s);
        }
        last=id;
        if (edit && !merge) {
            char tail[16];
            snprintf(tail,sizeof tail,"%d",id);
            int prior=progress.step-progress.done-progress.folded;
            if (run(db,"DELETE FROM todo") ||
                czgit_exec(db,"INSERT INTO todo SELECT pos,id,parent,oid,message,action FROM plan WHERE tail=?",tail) ||
                replay_series(db,q,res,&head,record.oid,0,0,&progress)) break;
            skipped+=progress.step-progress.done-progress.folded-prior;
        } else {
            snprintf(res->step,sizeof res->step,"%d/%d %s%.8s",++progress.step,total,merge?"merge ":"",oid);
            bool unchanged=head==p && (!merge || second==m);
            if (unchanged && !reword) {
                head=id;
            } else if (merge && head==second) {
                skipped++;
            } else {
                int from=p,to=id;
                /* A pure reword keeps the original resolved merge tree. */
                if (merge && !unchanged) {
                    /* Re-merge the rewritten parents, not the old merge's
                     * first-parent diff. This can legitimately conflict again. */
                    czgit_request_t pair={0};
                    strcpy(pair.oid,record.oid);
                    strcpy(pair.other,record.path);
                    if (czgit_merge_base(db,&pair,&from,&to)<0) {
                        fail(out,"Missing or multiple merge bases");
                        break;
                    }
                } else if (!merge) strcpy(record.path,oid);
                record.op=merge ? CZGIT_MERGE : CZGIT_RECORD;
                record.dest=id;
                if (strlcpy(record.message,msg,sizeof record.message)>=sizeof record.message) {
                    fail(out,"Rebase message too long");
                    break;
                }
                size_t len=cz_utf8_truncate(msg,strcspn(msg,"\r\n"),sizeof res->subject-1);
                memcpy(res->subject,msg,len);
                res->subject[len]=0;
                res->skip=false;
                size_t before=strlen(res->summary);
                if (graph_tip(db,q->branch,head) || run(db,"DELETE FROM current;DELETE FROM delta") ||
                    czgit_exec(db,CZGIT_SNAPSHOT(db,"(SELECT rev FROM tips WHERE name=?)","INSERT INTO current ",""),
                               q->branch) || tree_delta(db,from,to)) break;
                if (czgit_resolve_delta(db,res)) {
                    if (!res->skip) break;
                    snprintf(res->summary+before,sizeof res->summary-before,"Skipped %s\n",res->step);
                    skipped++;
                } else {
                    if (run(db,"DELETE FROM current WHERE path IN (SELECT path FROM delta WHERE work IS NULL);"
                               "INSERT OR REPLACE INTO current SELECT path,work FROM delta WHERE work IS NOT NULL")) break;
                    int wrote=finish_group(db,&record,&head,out);
                    if (wrote<0) break;
                    if (!wrote) skipped++;
                    else {
                        /* Retain side lanes even though only one public tip moves. */
                        if (czgit_exec(db,"UPDATE revisions SET lane=(SELECT lane FROM revisions WHERE oid=?) "
                                          "WHERE oid=?",oid,record.oid) || sqlite3_changes(db)!=1) break;
                        if (merge) merged++;
                    }
                }
            }
        }
        char src[16];
        snprintf(src,sizeof src,"%d",id);
        snprintf(dest,sizeof dest,"%d",head);
        if (czgit_exec(db,"INSERT INTO rewritten VALUES(?,?)",src,dest)) {
            fail(out,sqlite3_errmsg(db));
            break;
        }
    }
    sqlite3_finalize(s);
    if (rc!=SQLITE_DONE || progress.step!=total || (total && last!=old)) {
        if (!*out->error) snprintf(out->error,sizeof out->error,"Replay %d/%d (%d): %.55s",
                                  progress.step,total,last,sqlite3_errmsg(db));
        return -1;
    }
    if (graph_tip(db,q->branch,head) || (head!=old && czgit_retire(db,q->oid)) ||
        run(db,"DELETE FROM delta") || tree_delta(db,old,head)) return -1;
    snprintf(out->text,sizeof out->text,"Rebased %s onto %.10s: %d merges rebuilt, %d skipped, %d folded\nOld tip %.12s",
             q->branch,q->other,merged,skipped,progress.folded,q->oid);
    return 0;
}

static int rebase(sqlite3 *db, const czgit_request_t *q, const char *root, resolution_t *res)
{
    czgit_reply_t *out=res->out;
    int base=0,upstream;
    bool planned=q->slot==CZ_PLANNED;
    bool graph=q->slot==CZ_MERGES || q->slot==CZ_COUSINS || q->slot==CZ_RUN_MERGES || q->slot==CZ_RUN_COUSINS;
    if (!planned && !graph) {
        int mode=czgit_merge_base(db,q,&base,&upstream);
        if (mode<0) return fail(out,"Missing or multiple merge bases");
        if (!mode) { strcpy(out->text,"Already up to date"); return 0; }
    }

    sqlite3_stmt *s;
#ifdef CZ_CZGITFS
    (void)root;
    int rc;
    if (czgit_exec(db,"SELECT 1 FROM overlay JOIN current USING(path) WHERE tree=? LIMIT 1",q->path))
        return fail(out,"Commit or stash local changes first");
#else
    if (sqlite3_prepare_v2(db,"SELECT path,hash FROM current",-1,&s,NULL)) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        char path[CZ_PATH_MAX];
        const char *hash=(const char *)sqlite3_column_text(s,1);
        if (!hash || full_path(path,root,(const char *)sqlite3_column_text(s,0)) ||
            !matches(path,hash,out)) break;
    }
    sqlite3_finalize(s);
    if (rc!=SQLITE_DONE) return fail(out,"Commit or stash local changes first");

#endif
    if (graph) return rebase_graph(db,q,res);
    if (run(db,"CREATE TEMP TABLE todo(pos INTEGER PRIMARY KEY,id INTEGER,parent INTEGER,oid TEXT,"
               "message TEXT,action TEXT)")) return -1;
    if (planned) {
        if (czgit_exec(db,"INSERT INTO todo SELECT pos,id,parent,steps.oid,coalesce(msg,message),action "
                          "FROM steps LEFT JOIN revisions USING(oid) WHERE tree=?",q->path)) return -1;
    } else {
        char stop[16];
        snprintf(stop,sizeof stop,"%d",base);
        if (czgit_exec(db,"WITH RECURSIVE chain(id) AS (SELECT id FROM revisions WHERE oid=?1 "
                          "UNION SELECT parent FROM revisions JOIN chain USING(id) WHERE parent<CAST(?2 AS INTEGER)) "
                          "INSERT INTO todo SELECT -id,id,parent,oid,message,'pick' FROM revisions JOIN chain USING(id) "
                          "WHERE id<CAST(?2 AS INTEGER)",q->oid,stop)) return -1;
    }
    if (sqlite3_prepare_v2(db,"SELECT (SELECT id FROM revisions WHERE oid=?1),"
                              "(SELECT id FROM revisions WHERE oid=?2),count(*),count(parent),"
                              "EXISTS(SELECT 1 FROM todo JOIN merges USING(id)) FROM todo",-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->oid,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,q->other,-1,SQLITE_STATIC);
    int old=0,total=0,merges=0;
    rc=sqlite3_step(s);
    if (rc==SQLITE_ROW && sqlite3_column_type(s,1)==SQLITE_INTEGER &&
        sqlite3_column_int(s,2)==sqlite3_column_int(s,3)) {
        old=sqlite3_column_int(s,0);
        upstream=sqlite3_column_int(s,1);
        total=sqlite3_column_int(s,2);
        merges=sqlite3_column_int(s,4);
    } else rc=SQLITE_ERROR;
    sqlite3_finalize(s);
    if (rc!=SQLITE_ROW) return fail(out,"Missing rebase history");
    if (merges) return fail(out,"Cannot rebase across a merge commit");
    if (!total) {
        if (graph_tip(db,q->branch,upstream) || (planned && czgit_retire(db,q->oid))) return -1;
        snprintf(out->text,sizeof out->text,planned ? "Moved onto %.10s" : "Fast-forward %.10s",q->other);
        return tree_delta(db,old,upstream);
    }
    int head=upstream;
    progress_t progress={.total=total};
    if (replay_series(db,q,res,&head,q->other,base,old,&progress)) return -1;
    if (old==head && progress.done==total) {
        strcpy(out->text,"Already up to date");
        return 0;
    }
    if (czgit_retire(db,q->oid) || run(db,"DELETE FROM delta") || tree_delta(db,old,head)) return -1;
    int done=progress.done,folded=progress.folded;
    snprintf(out->text,sizeof out->text,"Rebased %s onto %.10s: %d applied, %d skipped, %d folded\nOld tip %.12s",
             q->branch,q->other,done,total-done-folded,folded,q->oid);
    return 0;
}

static int replay(sqlite3 *db, czgit_request_t *q, const char *root, resolution_t *res)
{
    czgit_reply_t *out=res->out;
    char id[32], tree[48];
    bool push=q->op==CZGIT_STASH_PUSH;
    bool merge=q->op==CZGIT_MERGE;
    bool commit=merge || q->op==CZGIT_REBASE || q->op==CZGIT_PICK || q->op==CZGIT_REVERT;
    if (!push && !commit) {
        if (shelf(db,q,out,id)) return -1;
        if (*q->other && strcmp(q->other,id)) return fail(out,"Stash list changed");
        strcpy(q->other,id);
        if (q->op==CZGIT_STASH_DROP) {
            if (discard(db,id)) return -1;
            snprintf(out->text,sizeof out->text,"Dropped stash@{%d}",q->slot);
            return 0;
        }
    }
    if (czgit_tree(db,q->branch,tree) || !*tree || strcmp(tree,q->path))
        return fail(out,"Worktree changed");
    if (run(db,"CREATE TEMP TABLE delta(path TEXT PRIMARY KEY,base TEXT,idx TEXT,work TEXT);"
               "CREATE TEMP TABLE current(path TEXT PRIMARY KEY,hash TEXT)") ||
        czgit_exec(db,CZGIT_SNAPSHOT(db,"(SELECT rev FROM tips JOIN revisions ON rev=id WHERE name=? AND oid=?)",
                                     "INSERT INTO current ",""),q->branch,q->oid)) return -1;
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT EXISTS(SELECT 1 FROM staged WHERE branch=?1) FROM tips "
                              "JOIN revisions ON rev=id WHERE name=?1 AND oid=?2",-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->branch,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,q->oid,-1,SQLITE_STATIC);
    int pending=sqlite3_step(s)==SQLITE_ROW ? sqlite3_column_int(s,0) : -1;
    sqlite3_finalize(s);
    if (pending<0) return fail(out,"Branch moved");
    if (push) return capture(db,q,root,out);
    if (pending) return fail(out,"Commit or stash staged changes first");

    char seed[400];
    int len=snprintf(seed,sizeof seed,"%d/%s/%s/%s/%s",q->op,q->branch,q->path,q->oid,q->other);
    if (len<0 || len>=(int)sizeof seed) return -1;
    czgit_blob(NULL,seed,len,res->key);
    if (q->op==CZGIT_REBASE) return rebase(db,q,root,res);

    czgit_request_t record={.op=CZGIT_RECORD};
    int mode=-1;
    if (merge) {
        int base,tip;
        mode=czgit_merge_base(db,q,&base,&tip);
        if (mode<0) return fail(out,"Missing or multiple merge bases");
        if (!mode) { strcpy(out->text,"Already up to date"); return 0; }
        if (tree_delta(db,base,tip)) return -1;
        record.op=CZGIT_MERGE;
        strcpy(record.path,q->other);
        snprintf(record.message,sizeof record.message,"Merge %.10s into %s",q->other,q->branch);
    } else if (commit) {
        if (commit_delta(db,q,&record)) return fail(out,"Missing commit or no parent");
    } else if (czgit_exec(db,"INSERT INTO delta SELECT path,base,idx,work FROM saves WHERE sid=?",id))
        return -1;
    if (czgit_resolve_delta(db,res)) return -1;
    if (mode==1) {
        if (czgit_exec(db,"UPDATE tips SET rev=(SELECT id FROM revisions WHERE oid=?),summary='',checks='' "
                          "WHERE name=?",q->other,q->branch) || sqlite3_changes(db)!=1) return -1;
        snprintf(out->text,sizeof out->text,"Fast-forward %.10s",q->other);
        return 0;
    }
    if (!merge && commit) {
        if (run(db,"DELETE FROM delta WHERE base IS work")) return -1;
        if (sqlite3_prepare_v2(db,"SELECT 1 FROM delta LIMIT 1",-1,&s,NULL)) return -1;
        int rc=sqlite3_step(s);
        sqlite3_finalize(s);
        if (rc==SQLITE_DONE && res->seen) {
            strcpy(out->text,"Kept current version");
            return 0;
        }
        if (rc!=SQLITE_ROW) return fail(out,"No changes to apply");
    }
    if (merge && run(db,"CREATE TABLE IF NOT EXISTS main.merges(id INTEGER PRIMARY KEY,parent INTEGER NOT NULL);"
                        "PRAGMA user_version=3")) return -1;
    if (czgit_exec(db,"INSERT INTO staged SELECT ?,path,idx FROM delta WHERE idx IS NOT base",q->branch))
        return -1;
    if (commit) {
        strcpy(record.branch,q->branch);
        strcpy(record.oid,q->oid);
        strcpy(record.other,q->path);
        return czgit_record(db,&record,out);
    }
    if (q->op==CZGIT_STASH_POP && discard(db,id)) return -1;
    snprintf(out->text,sizeof out->text,"Applied stash@{%d}",q->slot);
    return 0;
}

int czgit_replay(sqlite3 *db, const czgit_request_t *cmd, czgit_reply_t *out)
{
    if (cmd->op==CZGIT_STASH_LIST || cmd->op==CZGIT_STASH_SHOW) {
        char id[32];
        return shelf(db,cmd,out,id);
    }
    czgit_request_t q=*cmd;
    resolution_t res={.db=db,.cmd=cmd,.out=out};
    bool drop=q.op==CZGIT_STASH_DROP;
    bool resume=cmd->op==CZGIT_RESOLVE;
    bool preview=resume && cmd->slot!=CZ_CONTINUE;
    char root[64];
    if (!drop && strlen(q.path)>=48) return fail(out,"Invalid worktree");
    snprintf(root,sizeof root,CZGIT_ROOT "%.47s",q.path);
    bool committed=false, paused=false, starting=false;
#ifndef CZ_CZGITFS
    file_step *steps=NULL;
    bool next=false, prev=false;
#endif
    if (run(db,"PRAGMA synchronous=FULL; BEGIN IMMEDIATE")) goto done;
    if (czgit_snapshot(db)) goto done;
    if (q.op==CZGIT_TODO) {
        if (czgit_plan_edit(db,&q,out)) goto done;
        goto commit;
    }
    int status=czgit_resume(&res,&q);
    if (status<0) goto done;
    if (status>0) goto commit;
    starting=q.op==CZGIT_REBASE && czgit_planning(q.slot);
    if (!resume && q.op==CZGIT_REBASE && q.slot) {
        if (czgit_plan_create(db,&q,out)) goto done;
        if (starting) {
            q.slot=CZ_LIST;
            q.offset=0;
            *q.other=0;
            if (czgit_plan_edit(db,&q,out)) goto done;
            goto commit;
        }
    }
    if (starting) q.slot=q.slot==CZ_PLANNING ? CZ_PLANNED :
                         q.slot==CZ_EDIT_MERGES ? CZ_RUN_MERGES : CZ_RUN_COUSINS;
    if (run(db,"SAVEPOINT trial")) goto done;
#ifdef CZ_CZGITFS
    if (pin_checkout(db)) goto done;
#endif
    if (replay(db,&q,root,&res)) {
        if (res.waiting) goto pause;
        goto done;
    }
    if (!drop) {
#ifdef CZ_CZGITFS
        if (apply_virtual(db,root,q.op!=CZGIT_STASH_PUSH && q.op!=CZGIT_REBASE,&res)) {
            if (res.waiting) goto pause;
            goto done;
        }
#else
        if (!preview) {
            if (!absent(NEXT) || !absent(PREV) || cz_mkdir(NEXT)) {
                fail(out,"Inspect /sd/wt staging directories");
                goto done;
            }
            next=true;
            if (cz_mkdir(PREV)) goto done;
            prev=true;
        }
        if (prepare(db,root,&steps,q.op!=CZGIT_STASH_PUSH && q.op!=CZGIT_REBASE,&res,preview)) {
            if (res.waiting) goto pause;
            goto done;
        }
#endif
        if (preview) goto pause;
        if (resume && !starting) {
            czgit_blob(NULL,res.key,strlen(res.key)+1,res.key);
            if (res.seen!=res.count || strcmp(res.key,res.prior)) {
                fail(out,"Conflict changed; reopen czgit resolve");
                goto done;
            }
        }
        if (q.op!=CZGIT_STASH_PUSH && czgit_clear(db,q.path)) goto done;
#ifndef CZ_CZGITFS
        if (publish(steps,out)) goto done;
#endif
    }
commit:
    committed=!czgit_logged_commit(db,q.op==CZGIT_REBASE ? "rebase" : q.op==CZGIT_MERGE ? "merge" :
                                 q.op==CZGIT_PICK ? "cherry-pick" : "revert");
    goto done;
pause:
    if (res.waiting && resume && !starting && cmd->slot==CZ_CONTINUE) goto done;
    /* Keep decisions outside the trial. No staged blob, ref change or
     * stash deletion from the simulated operation may escape. */
    if (run(db,"ROLLBACK TO trial; RELEASE trial") || czgit_pause(&res,&q)) goto done;
    paused=true;
    goto commit;
done:
    if (!committed) {
        run(db,"ROLLBACK");
        out->conflict=false;
    }
#ifdef CZ_CZGITFS
    if (committed && !paused && !drop && !preview && !starting && q.op!=CZGIT_TODO)
        czgitfs_switched(q.path);
#else
    bool clean=finish(steps,committed && !paused,strlen(root),out);
    if (next && cz_unlink(NEXT)) clean=false;
    if (prev && cz_unlink(PREV)) clean=false;
    if (!clean) return fail(out,committed ? "Saved; inspect /sd/wt staging dirs" : "Recovery needed in /sd/wt");
#endif
    if (!committed && !*out->error) fail(out,"Cannot apply changes");
    return committed && !*out->error ? 0 : -1;
}
#endif
