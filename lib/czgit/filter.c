#ifdef CZ_CZGIT
#include "store.h"
#include <cz/crypto.h>
#include <cz/utf8.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>

/* Rewrite in parent-first order. Do not include old IDs or removed content
 * in the new IDs. Keep even empty commits and incorporate the stable row
 * number so parallel branches with identical messages stay distinct. */
static int digest_rows(sqlite3_stmt *s, int id, cz_sha256_ctx *ctx, bool required)
{
    if (sqlite3_bind_int(s,1,id)) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        required=false;
        for (int i=0;i<sqlite3_column_count(s);i++) {
            const u8 *text=sqlite3_column_text(s,i);
            if (!text) return -1;
            cz_sha256_update(ctx,text,sqlite3_column_bytes(s,i)+1);
        }
    }
    return rc==SQLITE_DONE && !required && !sqlite3_reset(s) ? 0 : -1;
}

static int rewrite(sqlite3 *db)
{
    sqlite3_stmt *rows=NULL,*meta=NULL,*files=NULL,*update=NULL;
    int result=-1;
    if (sqlite3_prepare_v2(db,"SELECT id FROM affected ORDER BY id DESC",-1,&rows,NULL) ||
        sqlite3_prepare_v2(db,"SELECT id,coalesce((SELECT oid FROM revisions p WHERE p.id=r.parent),''),"
                              "stamp,message,coalesce((SELECT p.oid FROM merges m JOIN revisions p ON p.id=m.parent WHERE m.id=r.id),'') FROM revisions r WHERE id=?",-1,&meta,NULL) ||
        sqlite3_prepare_v2(db,"SELECT path,hash FROM files WHERE rev=? ORDER BY path",-1,&files,NULL) ||
        sqlite3_prepare_v2(db,"UPDATE revisions SET oid=lower(hex(?)) WHERE id=?",-1,&update,NULL)) goto done;
    int rc;
    while ((rc=sqlite3_step(rows))==SQLITE_ROW) {
        int id=sqlite3_column_int(rows,0);
        u8 digest[32];
        cz_sha256_ctx ctx;
        cz_sha256_init(&ctx);
        if (digest_rows(meta,id,&ctx,true) || digest_rows(files,id,&ctx,false)) goto done;
        cz_sha256_final(&ctx,digest);
        if (sqlite3_bind_blob(update,1,digest,sizeof digest,SQLITE_TRANSIENT) ||
            sqlite3_bind_int(update,2,id) || sqlite3_step(update)!=SQLITE_DONE ||
            sqlite3_changes(db)!=1 || sqlite3_reset(update)) goto done;
    }
    if (rc==SQLITE_DONE) result=0;
done:
    sqlite3_finalize(rows);
    sqlite3_finalize(meta);
    sqlite3_finalize(files);
    sqlite3_finalize(update);
    return result;
}

static int run_path(sqlite3 *db, const char *sql, const char *path)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    bool ok=!sqlite3_bind_text(s,1,path,-1,SQLITE_STATIC) && sqlite3_step(s)==SQLITE_DONE;
    sqlite3_finalize(s);
    return ok ? 0 : -1;
}

/* Match one literal repository-relative path. A trailing slash selects
 * descendants only. SQLite substr counts UTF-8 characters like length. */
#define MATCH "(path=?1 OR (substr(?1,-1)='/' AND substr(path,1,length(?1))=?1))"

int czgit_filter(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    const char *path=q->path;
    size_t len=strlen(path);
    char normal[CZ_PATH_MAX];
    if (!len || *path=='/' || strpbrk(path,"\\:\r\n") || !cz_utf8_validate(path,len) ||
        cz_path_join(normal,sizeof normal,"/",path) || strcmp(normal,"/")==0 ||
        strlen(normal+1)!=len-(path[len-1]=='/') || strncmp(normal+1,path,strlen(normal+1))) {
        strcpy(out->error,"Use a literal relative file or folder/");
        return -1;
    }
    bool apply=q->op==CZGIT_FILTER;
    const char *begin=apply ? "PRAGMA secure_delete=ON; PRAGMA synchronous=FULL; BEGIN IMMEDIATE" : "BEGIN";
    if (sqlite3_exec(db,begin,NULL,NULL,NULL)) goto fail;
    if (sqlite3_exec(db,"CREATE TEMP TABLE affected(id INTEGER PRIMARY KEY);"
                        "CREATE TEMP TABLE removed(hash TEXT PRIMARY KEY)",NULL,NULL,NULL) ||
        run_path(db,"WITH RECURSIVE changed(id) AS (SELECT rev FROM files WHERE " MATCH
                    " UNION SELECT r.id FROM changed c JOIN links r ON r.parent=c.id)"
                    " INSERT INTO affected SELECT id FROM changed",path)) goto fail;
    int commits=sqlite3_changes(db);
    if (run_path(db,"INSERT OR IGNORE INTO removed SELECT hash FROM files WHERE " MATCH
                    " UNION SELECT hash FROM held WHERE " MATCH
                    " UNION SELECT hash FROM staged WHERE hash IS NOT NULL AND " MATCH,path)) goto fail;
    int blobs=sqlite3_changes(db);
    sqlite3_stmt *s=NULL;
    if (sqlite3_prepare_v2(db,"SELECT (SELECT count(*) FROM files WHERE " MATCH "),"
                              "(SELECT count(*) FROM staged WHERE " MATCH "),"
                              "(SELECT count(*) FROM removed WHERE hash IN "
                              "(SELECT hash FROM files WHERE NOT " MATCH
                              " UNION SELECT hash FROM held WHERE NOT " MATCH
#ifdef CZ_CZGITFS
                              " UNION SELECT hash FROM working WHERE hash<>'' "
#endif
                              " UNION SELECT hash FROM staged WHERE NOT " MATCH ")),"
                              "(SELECT count(*) FROM saves WHERE " MATCH ")",-1,&s,NULL)) goto fail;
    if (sqlite3_bind_text(s,1,path,-1,SQLITE_STATIC) || sqlite3_step(s)!=SQLITE_ROW) {
        sqlite3_finalize(s);
        goto fail;
    }
    int entries=sqlite3_column_int(s,0), staged=sqlite3_column_int(s,1), shared=sqlite3_column_int(s,2);
    int saved=sqlite3_column_int(s,3);
    sqlite3_finalize(s);
    if (apply && commits && !sqlite3_table_column_metadata(db,"main","git_commits","rev",NULL,NULL,NULL,NULL,NULL) &&
        czgit_exec(db,"SELECT 1 FROM git_commits WHERE rev IN affected LIMIT 1")) {
        sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
        strcpy(out->error,"These commits are on a server; filter them on a PC");
        return -1;
    }
    if (apply && (entries || staged || saved)) {
        /* Draft replacement text can itself contain the filtered bytes. */
        if (!sqlite3_table_column_metadata(db,"main","pending","tree",NULL,NULL,NULL,NULL,NULL)) {
            int state=czgit_draft_active(db,NULL);
            if (state>0) {
                sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
                strcpy(out->error,"Finish or abort czgit resolve before filtering");
                return -1;
            }
            if (state<0 || sqlite3_exec(db,"DELETE FROM pending",NULL,NULL,NULL)) goto fail;
        }
#ifdef CZ_CZGITFS
        /* Removing history must leave the checked-out bytes as untracked files. */
        if (run_path(db,"INSERT OR IGNORE INTO overlay SELECT tree,path,hash,mtime FROM working WHERE " MATCH,path) ||
            run_path(db,"DELETE FROM overlay WHERE hash IS NULL AND " MATCH,path)) goto fail;
#endif
#ifdef CZ_CZGITFS
        if (czgit_packed(db)) {
            /* A directory is only shared at the same prefix. Filtering is
             * a global rewrite, so remove the edge in every version. */
            if (run_path(db,"DELETE FROM edges WHERE (dir,name) IN (SELECT dir,name FROM "
                           "(SELECT dir,name,prefix||name path FROM edges JOIN dirs ON dir=id "
                           "WHERE obj IS NOT NULL) WHERE " MATCH ")",path)) goto fail;
        } else
#endif
        if (run_path(db,"DELETE FROM files WHERE " MATCH,path)) goto fail;
        if (run_path(db,"DELETE FROM staged WHERE " MATCH,path) ||
            run_path(db,"DELETE FROM saves WHERE " MATCH,path) ||
            sqlite3_exec(db,"DELETE FROM shelves WHERE id NOT IN (SELECT sid FROM saves)",NULL,NULL,NULL) ||
#ifdef CZ_CZGITFS
            (czgit_packed(db) ? czgit_collect_candidates(db,"SELECT hash FROM removed") :
#endif
            sqlite3_exec(db,"DELETE FROM blobs WHERE hash IN removed AND "
                            "NOT EXISTS(SELECT 1 FROM files WHERE files.hash=blobs.hash) AND "
#ifdef CZ_CZGITFS
                            "NOT EXISTS(SELECT 1 FROM overlay WHERE hash=blobs.hash) AND "
#endif
                            "NOT EXISTS(SELECT 1 FROM held WHERE hash=blobs.hash) AND "
                            "NOT EXISTS(SELECT 1 FROM staged WHERE staged.hash=blobs.hash)",NULL,NULL,NULL)
#ifdef CZ_CZGITFS
            )
#endif
            || sqlite3_exec(db,"UPDATE tips SET summary='',checks='' WHERE rev IN affected",NULL,NULL,NULL) ||
            rewrite(db)) goto fail;
    }
    if (sqlite3_exec(db,"COMMIT",NULL,NULL,NULL)) goto fail;
    snprintf(out->text,sizeof out->text,
             "%s %s: entries=%d staged=%d rewrite=%d purge=%d shared=%d stash_paths=%d\nWorking files unchanged",
             apply?"Filtered":"Dry run",path,entries,staged,commits,blobs-shared,shared,saved);
    return 0;
fail:
    strcpy(out->error,"History filter failed");
    sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
    return -1;
}
#endif
