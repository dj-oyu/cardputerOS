#ifdef CZ_CZGIT
#include "store.h"
#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/utf8.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* New revisions sort before their parent. The immutable file contents are
 * shared; each tree only contains paths and content IDs. */
static const char schema[] =
    "CREATE TABLE revisions(id INTEGER PRIMARY KEY,oid TEXT UNIQUE NOT NULL,"
    "stamp TEXT,title TEXT,message TEXT,lane INTEGER,parent INTEGER);"
    "CREATE TABLE tips(name TEXT PRIMARY KEY,rev INTEGER,summary TEXT,checks TEXT,lane INTEGER);"
#ifdef CZ_CZGITFS
    "CREATE TABLE worktrees(name TEXT PRIMARY KEY,branch TEXT UNIQUE NOT NULL);"
    "CREATE TABLE staged(branch TEXT,path TEXT,hash TEXT,PRIMARY KEY(branch,path)) WITHOUT ROWID;"
    /* Missing overlay row inherits HEAD, NULL hides it, empty hash is a directory. */
    "CREATE TABLE overlay(tree TEXT,path TEXT,hash TEXT,mtime INTEGER,PRIMARY KEY(tree,path)) WITHOUT ROWID;"
    "CREATE VIEW working AS SELECT w.name tree,f.path,f.hash,0 mtime FROM worktrees w "
    "JOIN tips t ON t.name=w.branch JOIN head_files f ON f.rev=t.rev WHERE NOT EXISTS "
    "(SELECT 1 FROM overlay WHERE tree=w.name AND path=f.path) UNION ALL "
    "SELECT tree,path,hash,mtime FROM overlay WHERE hash IS NOT NULL;"
    "PRAGMA application_id=1129994069;"
#else
    "CREATE TABLE blobs(hash TEXT PRIMARY KEY,data BLOB NOT NULL);"
    "CREATE TABLE files(rev INTEGER,path TEXT,hash TEXT,PRIMARY KEY(rev,path));"
#endif
    "PRAGMA user_version=2;";

int czgit_exec(sqlite3 *db, const char *sql, ...)
{
    sqlite3_stmt *s;
    if (czgit_prepare(db,sql,&s)) return -1;
    va_list ap;
    va_start(ap,sql);
    int rc=SQLITE_OK;
    for (int i=1; i<=sqlite3_bind_parameter_count(s) && rc==SQLITE_OK; i++)
        rc=sqlite3_bind_text(s,i,va_arg(ap,const char *),-1,SQLITE_STATIC);
    va_end(ap);
    if (rc==SQLITE_OK) rc=sqlite3_step(s);
    czgit_done(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

static int fail(czgit_reply_t *out, const char *reason)
{
    strlcpy(out->error,reason,sizeof out->error);
    return -1;
}

void czgit_hex(const u8 digest[32], char dst[65])
{
    const char digits[]="0123456789abcdef";
    for (int i=0;i<32;i++) {
        dst[2*i]=digits[digest[i]>>4];
        dst[2*i+1]=digits[digest[i]&15];
    }
    dst[64]=0;
}

int czgit_blob(sqlite3 *db, const void *bytes, int size, char hash[65])
{
    int status=-1;
    u8 digest[32];
    cz_sha256(bytes,size,digest);
    czgit_hex(digest,hash);
    if (!db) return 0;
#ifdef CZ_CZGITFS
    if (czgit_packed(db)) return czgit_pack(db,bytes,size,hash,NULL);
#endif
    sqlite3_stmt *s=NULL;
    if (!sqlite3_prepare_v2(db,"INSERT OR IGNORE INTO blobs VALUES(?,?)",-1,&s,NULL) &&
        !sqlite3_bind_text(s,1,hash,-1,SQLITE_STATIC) &&
        !sqlite3_bind_blob(s,2,bytes,(int)size,SQLITE_STATIC) &&
        sqlite3_step(s)==SQLITE_DONE) status=0;
    sqlite3_finalize(s);
    return status;
}

int czgit_read_bytes(const char *path, char **data, czgit_reply_t *out)
{
    cz_file_t *file;
    if (cz_open(path,CZ_O_RDONLY,&file)) return fail(out,"Cannot open source");
    i64 size=cz_fsize(file);
    if (size<0 || size>CZGIT_FILE_LIMIT) {
        cz_close(file);
        return fail(out,"Cannot read size or file exceeds 256 KiB");
    }
    char *bytes=cz_malloc(size+1);
    ssize_t n=bytes ? cz_read(file,bytes,size) : -1;
    int err=cz_close(file);
    if (n!=size || err) {
        cz_free(bytes);
        return fail(out,"Source read failed");
    }
    *data=bytes;
    return (int)size;
}

int czgit_save_blob(sqlite3 *db, const char *path, char hash[65], czgit_reply_t *out)
{
    char *bytes;
    int size=czgit_read_bytes(path,&bytes,out);
    if (size<0) return -1;
    int status=czgit_blob(db,bytes,size,hash);
    cz_free(bytes);
    return status;
}

/* Bind confirmation to the complete staged set, including deletions.
 * Sorting and NUL separators distinguish paths containing spaces. */
int czgit_index_token(sqlite3 *db,const char *branch,char token[65])
{
    sqlite3_stmt *st;
    if (czgit_prepare(db,"SELECT path,coalesce(hash,'') FROM staged WHERE branch=? ORDER BY path",&st))
        return -1;
    cz_sha256_ctx ctx;
    cz_sha256_init(&ctx);
    int n=0, rc=sqlite3_bind_text(st,1,branch,-1,SQLITE_STATIC);
    if (!rc) while ((rc=sqlite3_step(st))==SQLITE_ROW) {
        for (int i=0;i<2;i++) {
            const u8 *p=sqlite3_column_text(st,i);
            if (!p) { czgit_done(st); return -1; }
            cz_sha256_update(&ctx,p,sqlite3_column_bytes(st,i)+1);
        }
        n++;
    }
    czgit_done(st);
    if (rc!=SQLITE_DONE) return -1;
    u8 digest[32];
    cz_sha256_final(&ctx,digest);
    czgit_hex(digest,token);
    return n;
}

/* The index only stores overrides. A NULL hash means tracked deletion. */
static int stage(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    char root[64], path[CZ_PATH_MAX];
    snprintf(root,sizeof root,CZGIT_ROOT "%s/",q->other);
#ifdef CZ_CZGITFS
    if (q->slot==CZ_FILE_PATCH) {
        char state[200];
        if (czgit_file_state(db,q,state) || strcmp(state,q->message))
            return fail(out,"File or index changed");
    }
#endif
    /* Re-adding or unstaging a file can orphan its previous snapshot.
     * Restrict reclamation to those hashes and preserve shared content. */
    if (sqlite3_exec(db,"CREATE TEMP TABLE IF NOT EXISTS discarded(hash TEXT PRIMARY KEY);"
                        "DELETE FROM discarded",NULL,NULL,NULL)) return -1;
    bool discarded=false;
    size_t prefix=strlen(root);
    for (const char *p=q->path; *p;) {
        size_t n=strcspn(p,"\n");
        if (!n || n>=sizeof path) return fail(out,"Invalid file path");
        memcpy(path,p,n);
        path[n]=0;
        p+=n;
        if (*p) p++;
        char normal[CZ_PATH_MAX];
        if (strncmp(path,root,prefix) || !path[prefix] || strpbrk(path,"\\:") ||
            cz_path_join(normal,sizeof normal,"/",path) || strcmp(path,normal))
            return fail(out,"File outside branch worktree");
        const char *rel=path+prefix;
        if (czgit_exec(db,"INSERT OR IGNORE INTO discarded SELECT hash FROM staged "
                       "WHERE branch=? AND path=? AND hash IS NOT NULL",q->branch,rel)) return -1;
        if (sqlite3_changes(db)) discarded=true;
        if (q->op==CZGIT_UNSTAGE) {
            if (czgit_exec(db,"DELETE FROM staged WHERE branch=? AND path=?",q->branch,rel)) return -1;
            continue;
        }
#ifdef CZ_CZGITFS
        if (czgitfs_stage(db,q->other,q->branch,rel)) return fail(out,"Unknown file or busy path");
#else
        cz_stat_t st;
        int rc=cz_stat(path,&st);
        char hash[65]="";
        if (rc==-CZ_ENOENT) {
            if (czgit_exec(db,"INSERT OR REPLACE INTO staged SELECT ?1,?2,NULL WHERE EXISTS "
                           "(SELECT 1 FROM files JOIN tips USING(rev) WHERE name=?1 AND path=?2) "
                           "OR EXISTS (SELECT 1 FROM staged WHERE branch=?1 AND path=?2)",q->branch,rel)) return -1;
            if (!sqlite3_changes(db)) return fail(out,"Unknown file");
        } else {
            if (rc || st.is_dir) return fail(out,"Expected a readable file");
            if (czgit_save_blob(db,path,hash,out) ||
                czgit_exec(db,"INSERT OR REPLACE INTO staged VALUES(?,?,?)",q->branch,rel,hash)) return -1;
        }
#endif
        if (czgit_exec(db,"DELETE FROM staged WHERE branch=?1 AND path=?2 AND hash IS "
#ifdef CZ_CZGITFS
                       "cz_head(?1,?2)",
#else
                       "(SELECT hash FROM files JOIN tips USING(rev) WHERE name=?1 AND path=?2)",
#endif
                    q->branch,rel)) return -1;
    }
    if (!discarded) return 0;
#ifdef CZ_CZGITFS
    if (czgit_packed(db)) return czgit_collect_candidates(db,"SELECT hash FROM discarded");
#endif
    return czgit_exec(db,"DELETE FROM blobs WHERE hash IN (SELECT hash FROM discarded) "
#ifdef CZ_CZGITFS
                      "AND NOT EXISTS (SELECT 1 FROM overlay WHERE hash=blobs.hash) "
#endif
                      "AND NOT EXISTS (SELECT 1 FROM staged WHERE hash=blobs.hash) "
                      "AND NOT EXISTS (SELECT 1 FROM held WHERE hash=blobs.hash) "
                      "AND NOT EXISTS (SELECT 1 FROM files WHERE hash=blobs.hash)");
}

static bool valid_branch(const char *name)
{
    return strlen(name)<128 && cz_utf8_validate(name,strlen(name)) && !(!*name || *name=='-' || strpbrk(name," ~^:?*[\\\r\n\t") || strstr(name,"..") ||
        name[0]=='/' || name[strlen(name)-1]=='/' || strstr(name,"//"));
}

/* The expected ID guards stale GUI selections. Deleting a ref does not
 * erase the global log. Only filter-repo rewrites stored revisions. */
static int edit_branch(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    const char *name=q->branch;
    char tree[48];
    if (czgit_tree(db,name,tree)) return -1;
    if (q->op==CZGIT_RENAME) {
        if (!sqlite3_table_column_metadata(db,"main","hunt","branch",NULL,NULL,NULL,NULL,NULL) &&
            czgit_exec(db,"SELECT 1 FROM hunt WHERE branch=?",name)) return fail(out,"Finish bisect first");
        if (!valid_branch(q->path)) return fail(out,"Invalid branch name");
        if (czgit_exec(db,"UPDATE tips SET name=? WHERE name=? AND rev=(SELECT id FROM revisions WHERE oid=?)",
                    q->path,name,q->oid) || sqlite3_changes(db)!=1)
            return fail(out,"Branch moved or name taken");
        if ((*tree && czgit_exec(db,"UPDATE worktrees SET branch=? WHERE branch=?",q->path,name)) ||
            czgit_exec(db,"UPDATE staged SET branch=? WHERE branch=?",q->path,name)) return -1;
        if (czgit_exec(db,"UPDATE moves SET branch=? WHERE branch=?",q->path,name) ||
            czgit_exec(db,"UPDATE initial SET name=? WHERE name=?",q->path,name) ||
            czgit_remote_branch(db,name,q->path)) return -1;
        snprintf(out->text,sizeof out->text,"renamed %s to %s",name,q->path);
        return 0;
    }
    if (*tree) return fail(out,"Branch checked out");
    if (q->op==CZGIT_DELETE) {
        if (czgit_exec(db,"WITH RECURSIVE live(id) AS (SELECT rev FROM tips WHERE name<>?1 "
                       "UNION SELECT parent FROM live JOIN links USING(id) WHERE parent IS NOT NULL) "
                       "DELETE FROM tips WHERE name=?1 AND rev IN live AND rev=(SELECT id FROM revisions WHERE oid=?2) "
                       "AND NOT EXISTS(SELECT 1 FROM staged WHERE branch=?1)",name,q->oid)) return -1;
    } else if (czgit_exec(db,"DELETE FROM tips WHERE name=?1 AND rev=(SELECT id FROM revisions WHERE oid=?2) "
                          "AND (SELECT count(*) FROM tips)>1 AND NOT EXISTS(SELECT 1 FROM staged WHERE branch=?1)",
                       name,q->oid)) return -1;
    if (!sqlite3_changes(db)) return fail(out,"Not merged, last branch, staged or moved");
    if (czgit_remote_branch(db,name,NULL) ||
        (q->op==CZGIT_FORCE_DELETE && czgit_retire(db,q->oid))) return -1;
    snprintf(out->text,sizeof out->text,"deleted %s",name);
    return 0;
}

int czgit_record(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    bool init=q->op==CZGIT_INIT;
    const char *name=init ? "main" : q->branch;
    if (!valid_branch(name))
        return fail(out,"Invalid branch name");

    if (q->op==CZGIT_RENAME || q->op==CZGIT_DELETE || q->op==CZGIT_FORCE_DELETE)
        return edit_branch(db,q,out);
    if (init) {
#ifdef CZ_CZGITFS
        if (czgit_storage_init(db)) return -1;
#endif
        if (sqlite3_exec(db,schema,NULL,NULL,NULL)) return -1;
    } else if (q->op==CZGIT_BRANCH) {
        if (czgit_exec(db,"INSERT INTO tips SELECT ?1,id,'','',(SELECT candidate FROM "
                       "(SELECT 0 candidate UNION ALL SELECT 1 UNION ALL SELECT 2 UNION ALL SELECT 3) "
                       "ORDER BY (SELECT count(*) FROM tips WHERE lane=candidate),candidate LIMIT 1) "
                       "FROM revisions WHERE oid=?2 AND (SELECT count(*) FROM tips)<?3+0",
                    name,q->oid,CZ__STR(CZGIT_BRANCHES)) || sqlite3_changes(db)!=1)
            return fail(out,"Cannot create branch: duplicate, limit or missing base");
        snprintf(out->text,sizeof out->text,"branch %s %.10s",name,q->oid);
        return 0;
    }

    bool merge=q->op==CZGIT_MERGE;
    bool amend=q->op==CZGIT_RECORD && (q->slot==CZ_AMEND || q->slot==CZ_KEEP_MSG);
    bool record=q->op==CZGIT_RECORD || merge;
    char tree[48]="";
    if (!init && czgit_tree(db,name,tree)) return -1;
    if (record || q->op==CZGIT_STAGE || q->op==CZGIT_UNSTAGE) {
        if (!*tree || strcmp(tree,q->other)) return fail(out,"Worktree changed");
        if (!record) return stage(db,q,out);
    }
    if (q->op==CZGIT_RECORD && q->slot==CZ_GUARDED_COMMIT) {
        char token[65];
        if (czgit_index_token(db,name,token)<=0 || strcmp(token,q->path))
            return fail(out,"Index changed; review again");
    }
    const char *msg=init ? "Initial empty tree" : q->message;
    if (amend) {
        /* A czgit store has one immutable root at revision zero. */
        sqlite3_stmt *check;
        if (sqlite3_prepare_v2(db,"SELECT parent FROM revisions WHERE oid=?",-1,&check,NULL)) return -1;
        sqlite3_bind_text(check,1,q->oid,-1,SQLITE_STATIC);
        bool root=sqlite3_step(check)!=SQLITE_ROW || sqlite3_column_type(check,0)==SQLITE_NULL;
        sqlite3_finalize(check);
        if (root) return fail(out,"Cannot amend repository root");
    }
    char previous[sizeof q->message];
    if (amend && q->slot==CZ_KEEP_MSG) {
        sqlite3_stmt *st;
        if (sqlite3_prepare_v2(db,"SELECT message FROM revisions WHERE oid=?",-1,&st,NULL)) return -1;
        sqlite3_bind_text(st,1,q->oid,-1,SQLITE_STATIC);
        const char *value=sqlite3_step(st)==SQLITE_ROW ? (const char *)sqlite3_column_text(st,0) : NULL;
        bool ok=value && strlcpy(previous,value,sizeof previous)<sizeof previous;
        sqlite3_finalize(st);
        if (!ok) return fail(out,"Cannot reuse message");
        msg=previous;
    }
    if (!msg[strspn(msg," \t\r\n")] || !cz_utf8_validate(msg,strlen(msg)))
        return fail(out,"Message required");
    char normalized[CZ_PATH_MAX], hash[65]="";
    const char *path="";
    if (!init && !record) {
        char root[64]="/sd";
        if (*tree) snprintf(root,sizeof root,CZGIT_ROOT "%s",tree);
        size_t n=strlen(root);
        if (cz_path_join(normalized,sizeof normalized,root,q->path) ||
            strncmp(normalized,root,n) || normalized[n]!='/' ||
            (!*tree && (!strncasecmp(normalized,CZGIT_DB,strlen(CZGIT_DB)) ||
                        !strncasecmp(normalized,CZGIT_ROOT,strlen(CZGIT_ROOT)))))
            return fail(out,"File outside branch worktree");
        path=normalized+n+1;
        if (q->op==CZGIT_COMMIT &&
#ifdef CZ_CZGITFS
            !czgitfs_object(db,normalized,hash) &&
#endif
            czgit_save_blob(db,normalized,hash,out)) return -1;
#ifdef CZ_CZGITFS
        /* The single-path rm command changes history only. A checked-out
         * file remains visible as an untracked file, just as on FAT. */
        if (q->op==CZGIT_REMOVE && *tree &&
            czgit_exec(db,"INSERT OR IGNORE INTO overlay SELECT tree,path,hash,mtime FROM working "
                          "WHERE tree=? AND path=?",tree,path)) return -1;
#endif
    }

    time_t now=cz_wallclock();
    struct tm tm;
    char stamp[24],oid[65];
    gmtime_r(&now,&tm);
    strftime(stamp,sizeof stamp,"%Y-%m-%d %H:%M",&tm);
    cz_sha256_ctx ctx;
    u8 digest[32];
    cz_sha256_init(&ctx);
    /* A reordered/reworded pick can otherwise collide with an existing
     * commit produced by this branch within the same clock minute. */
    if (amend) cz_sha256_update(&ctx,"amend",6);
    if (record && !merge && q->slot!=CZ_GUARDED_COMMIT && *q->path) cz_sha256_update(&ctx,q->path,strlen(q->path)+1);
    /* Distinguish identical sibling patches replayed onto one parent. */
    if (record && q->dest) {
        char source[24];
        snprintf(source,sizeof source,"graph/%d",q->dest);
        cz_sha256_update(&ctx,source,strlen(source)+1);
    }
    if (merge) cz_sha256_update(&ctx,(const u8 *)q->path,65);
    const char *parts[]={q->oid,name,path,hash,msg,stamp};
    for (unsigned i=0;i<sizeof parts/sizeof parts[0];i++)
        cz_sha256_update(&ctx,(const u8 *)parts[i],strlen(parts[i])+1);
    if (!init) {
        sqlite3_stmt *s;
        if (sqlite3_prepare_v2(db,"SELECT path,coalesce(hash,'') FROM staged WHERE branch=? ORDER BY path",
                              -1,&s,NULL)) return -1;
        sqlite3_bind_text(s,1,name,-1,SQLITE_STATIC);
        int rc, count=0;
        while ((rc=sqlite3_step(s))==SQLITE_ROW) {
            count++;
            for (int i=0;i<2;i++) {
                const u8 *part=sqlite3_column_text(s,i);
                if (!part) { sqlite3_finalize(s); return -1; }
                cz_sha256_update(&ctx,part,strlen((const char *)part)+1);
            }
        }
        sqlite3_finalize(s);
        if (rc!=SQLITE_DONE) return -1;
        if (!record && count) return fail(out,"Staged changes: use commit -m");
        if (record && !merge && !amend && !count) return fail(out,"Nothing staged");
    }
    cz_sha256_final(&ctx,digest);
    czgit_hex(digest,oid);

    if (init) {
        if (czgit_exec(db,"INSERT INTO revisions VALUES(0,?,?,?3,?3,0,NULL)",oid,stamp,msg) ||
            czgit_exec(db,"INSERT INTO tips VALUES('main',0,'','',0)")) return -1;
    } else {
        /* The expected tip also protects a GUI selection held across CLI edits. */
        if (czgit_exec(db,"INSERT INTO revisions SELECT (SELECT min(id)-1 FROM revisions),"
                       "?1,?2,substr(?3,1,instr(?3||char(10),char(10))-1),?3,t.lane,t.rev "
                       "FROM tips t JOIN revisions r ON r.id=t.rev "
                       "WHERE t.name=?4 AND r.oid=?5",oid,stamp,msg,name,q->oid)) return -1;
        if (sqlite3_changes(db)!=1) return fail(out,"Branch moved; reopen history");
#ifdef CZ_CZGITFS
        if (czgit_packed(db)) {
            int changed=czgit_snapshot_tree(db,name,record,path,q->op==CZGIT_REMOVE ? NULL : hash);
            if (changed<0) return -1;
            if (!changed && !merge && !amend) return fail(out,"No changes");
        } else
#endif
        {
            if (czgit_exec(db,"INSERT INTO files SELECT (SELECT min(id) FROM revisions),path,hash "
                           "FROM files WHERE rev=(SELECT rev FROM tips WHERE name=?)",name)) return -1;
            if (record) {
                if (czgit_exec(db,"DELETE FROM files WHERE rev=(SELECT min(id) FROM revisions) AND "
                               "path IN (SELECT path FROM staged WHERE branch=?)",name) ||
                    czgit_exec(db,"INSERT INTO files SELECT (SELECT min(id) FROM revisions),path,hash "
                               "FROM staged WHERE branch=? AND hash IS NOT NULL",name) ||
                    czgit_exec(db,"DELETE FROM staged WHERE branch=?",name)) return -1;
            } else if (q->op==CZGIT_REMOVE) {
                if (czgit_exec(db,"DELETE FROM files WHERE rev=(SELECT min(id) FROM revisions) AND path=?",path))
                    return -1;
            } else if (czgit_exec(db,"INSERT INTO files VALUES((SELECT min(id) FROM revisions),?,?) "
                                 "ON CONFLICT(rev,path) DO UPDATE SET hash=excluded.hash "
                                 "WHERE hash<>excluded.hash",path,hash)) return -1;
            if (!merge && !amend && !sqlite3_changes(db)) return fail(out,"No changes");
        }
        /* Keep the old snapshot and all other refs. Only the replacement
         * inherits both parents of the original revision. */
        if (amend && (czgit_exec(db,"UPDATE revisions SET parent=(SELECT parent FROM revisions WHERE oid=?) "
                                 "WHERE id=(SELECT min(id) FROM revisions)",q->oid) ||
            czgit_exec(db,"INSERT INTO merges SELECT (SELECT min(id) FROM revisions),m.parent FROM merges m "
                          "JOIN revisions r USING(id) WHERE r.oid=?",q->oid))) return -1;
        if (merge && (czgit_exec(db,"INSERT INTO main.merges SELECT (SELECT min(id) FROM revisions),id "
                                  "FROM revisions WHERE oid=?",q->path) || sqlite3_changes(db)!=1)) return -1;
        if (czgit_exec(db,"UPDATE tips SET rev=(SELECT min(id) FROM revisions),summary='',checks='' "
                       "WHERE name=?",name)) return -1;
    }
    snprintf(out->text,sizeof out->text,"commit %s %.10s",name,oid);
    return 0;
}

int czgit_change(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    if (sqlite3_exec(db,"PRAGMA synchronous=FULL; BEGIN IMMEDIATE",NULL,NULL,NULL)) return -1;
    /* Index-only transactions cannot move a ref or create a reflog entry. */
    if (q->op==CZGIT_STAGE || q->op==CZGIT_UNSTAGE) {
        if (!czgit_record(db,q,out) && !sqlite3_exec(db,"COMMIT",NULL,NULL,NULL)) return 0;
        goto rollback;
    }
    if ((q->op==CZGIT_INIT || !czgit_snapshot(db)) &&
#ifdef CZ_CZGITFS
        (q->op!=CZGIT_RECORD || !czgitfs_before_commit(db,q->branch)) &&
#endif
        !czgit_record(db,q,out) &&
#ifdef CZ_CZGITFS
        ((q->op!=CZGIT_RECORD && q->op!=CZGIT_COMMIT && q->op!=CZGIT_REMOVE) ||
         !czgitfs_after_commit(db,q->branch)) &&
#endif
        !(q->op==CZGIT_INIT ? sqlite3_exec(db,"COMMIT",NULL,NULL,NULL) :
          czgit_logged_commit(db,q->op==CZGIT_RENAME ? "rename" :
                              q->op==CZGIT_RECORD && (q->slot==CZ_AMEND || q->slot==CZ_KEEP_MSG) ? "commit (amend)" : "commit"))) return 0;
rollback:
    if (!*out->error) fail(out,sqlite3_errmsg(db));
    sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
    return -1;
}
#endif
