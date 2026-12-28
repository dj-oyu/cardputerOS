#ifdef CZ_CZGIT
#include "resolve.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>

#define NEXT CZGIT_ROOT ".next"
#define PREV CZGIT_ROOT ".prev"

/* NAME or REPO@NAME */
bool czgit_tree_name(const char *name)
{
    static const char set[]="abcdefghijklmnopqrstuvwxyz0123456789_-";
    size_t n=strspn(name,set);
    if (n && name[n]=='@' && name[n+1]) n+=1+strspn(name+n+1,set);
    return n && n<48 && !name[n];
}

/* Old v2 databases have no worktree table until the first checkout. */
int czgit_tree(sqlite3 *db, const char *branch, char tree[48])
{
    *tree=0;
    sqlite3_stmt *s;
    if (czgit_prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='worktrees'",&s))
        return -1;
    int rc=sqlite3_step(s);
    czgit_done(s);
    if (rc==SQLITE_DONE) return 0;
    if (rc!=SQLITE_ROW || czgit_prepare(db,"SELECT name FROM worktrees WHERE branch=?",&s))
        return -1;
    sqlite3_bind_text(s,1,branch,-1,SQLITE_STATIC);
    rc=sqlite3_step(s);
    if (rc==SQLITE_ROW) {
        const char *name=(const char *)sqlite3_column_text(s,0);
        if (name && czgit_tree_name(name)) {
            strcpy(tree,name);
            rc=SQLITE_DONE;
        }
    }
    czgit_done(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

static int revision(sqlite3 *db, const char *sql, const char *name, const char *oid, int *rev)
{
    sqlite3_stmt *s;
    if (czgit_prepare(db,sql,&s)) return -1;
    sqlite3_bind_text(s,1,name,-1,SQLITE_STATIC);
    if (oid) sqlite3_bind_text(s,2,oid,-1,SQLITE_STATIC);
    int rc=sqlite3_step(s);
    if (rc==SQLITE_ROW) *rev=sqlite3_column_int(s,0);
    czgit_done(s);
    return rc==SQLITE_ROW ? 1 : rc==SQLITE_DONE ? 0 : -1;
}

/* Count actual entries as well as checking all tracked bytes. Empty
 * untracked directories must not disappear during a switch either. */
int czgit_inventory(char *path, unsigned depth, sqlite3_stmt *insert, size_t prefix)
{
    cz_dir_t *d;
    if (depth>16 || cz_opendir(path,&d)) return -1;
    size_t base=strlen(path);
    int rc, count=0;
    cz_dirent_t e;
    while ((rc=cz_readdir(d,&e))>0) {
        if (!strcmp(e.name,".") || !strcmp(e.name,"..")) continue;
        if (base+strlen(e.name)+2>CZ_PATH_MAX) break;
        path[base]='/';
        strcpy(path+base+1,e.name);
        int n=1;
        if (e.is_dir) n=czgit_inventory(path,depth+1,insert,prefix);
        else if (insert) {
            if (sqlite3_bind_text(insert,1,path+prefix,-1,SQLITE_TRANSIENT) ||
                sqlite3_step(insert)!=SQLITE_DONE || sqlite3_reset(insert)) n=-1;
        }
        path[base]=0;
        if (n<0 || (!insert && n==0)) break;
        count+=n;
    }
    return cz_closedir(d) || rc ? -1 : count;
}

enum mode { BUILD, VERIFY, CLEAN };

#ifndef CZ_CZGITFS
static void prune(char *path, size_t base)
{
    char *slash;
    while ((slash=strrchr(path,'/')) && (size_t)(slash-path)>base) {
        *slash=0;
        if (cz_unlink(path)) break;
    }
}

static int materialize(char *path, const void *data, int size)
{
    char *end=strrchr(path,'/');
    *end=0;
    int rc=cz_mkdir_p(path);
    *end='/';
    cz_file_t *f;
    if (rc || cz_open(path,CZ_O_WRONLY|CZ_O_CREAT|CZ_O_EXCL,&f)) return -1;
    bool ok=(!size || cz_write(f,data,size)==size) && !cz_fsync(f);
    if (!cz_close(f) && ok) return 0;
    cz_unlink(path);
    return -1;
}

static int files(sqlite3 *db, int rev, const char *root, enum mode mode)
{
    char path[CZ_PATH_MAX];
    strcpy(path,root);
    int remaining=mode==VERIFY ? czgit_inventory(path,0,NULL,0) : 0;
    if (remaining<0) return -1;
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT path,data FROM files LEFT JOIN blobs USING(hash) WHERE rev=?",-1,&s,NULL))
        return -1;
    sqlite3_bind_int(s,1,rev);
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *rel=(const char *)sqlite3_column_text(s,0);
        int n=sqlite3_column_bytes(s,1);
        const void *data=sqlite3_column_blob(s,1);
        if (!rel || !*rel || *rel=='/' || strpbrk(rel,"\\:") ||
            sqlite3_column_type(s,1)!=SQLITE_BLOB || n>CZGIT_FILE_LIMIT || (n && !data) ||
            cz_path_join(path,sizeof path,root,rel) ||
            strncmp(path,root,strlen(root)) || path[strlen(root)]!='/' ||
            strcmp(path+strlen(root)+1,rel)) break;
        if (mode==BUILD) {
            if (materialize(path,data,n)) {
                prune(path,strlen(root));
                break;
            }
            continue;
        }
        cz_stat_t st;
        int err=cz_stat(path,&st);
        if (mode==CLEAN && err==-CZ_ENOENT) continue;
        if (err || st.is_dir || st.size!=(u64)n) break;
        char *buf=NULL;
        size_t len;
        bool same=!cz_read_file(path,&buf,&len) && len==(size_t)n && (!n || !memcmp(buf,data,n));
        cz_free(buf);
        if (!same) break;
        if (mode==VERIFY) remaining--;
        else {
            if (cz_unlink(path)) break;
            prune(path,strlen(root));
        }
    }
    sqlite3_finalize(s);
    if (rc!=SQLITE_DONE || remaining) return -1;
    return mode==CLEAN ? cz_unlink(root) : 0;
}

#endif
static int bind_tree(sqlite3 *db, const char *name, const char *branch)
{
    sqlite3_stmt *s;
    const char *sql=branch ?
        "INSERT INTO worktrees VALUES(?,?) ON CONFLICT(name) DO UPDATE SET branch=excluded.branch" :
        "DELETE FROM worktrees WHERE name=?";
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,name,-1,SQLITE_STATIC);
    if (branch) sqlite3_bind_text(s,2,branch,-1,SQLITE_STATIC);
    int rc=sqlite3_step(s);
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

/* Overlays hold every change in czgitfs; on the card only a comparison tells. */
bool czgit_trees_changed(sqlite3 *db)
{
#ifdef CZ_CZGITFS
    (void)db;
    return false;
#else
    sqlite3_stmt *s;
    if (sqlite3_table_column_metadata(db,"main","worktrees","name",NULL,NULL,NULL,NULL,NULL)) return false;
    if (sqlite3_prepare_v2(db,"SELECT worktrees.name,rev FROM worktrees JOIN tips ON tips.name=branch",-1,&s,NULL))
        return true;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        const char *name=(const char *)sqlite3_column_text(s,0);
        char root[64];
        cz_stat_t st;
        if (!name || !czgit_tree_name(name)) break;
        snprintf(root,sizeof root,CZGIT_ROOT "%s",name);
        if (cz_stat(root,&st)==-CZ_ENOENT) continue;
        if (files(db,sqlite3_column_int(s,1),root,VERIFY)) break;
    }
    sqlite3_finalize(s);
    return rc!=SQLITE_DONE;
#endif
}

int czgit_worktree(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    char name[CZGIT_REPO], root[64], other[48];
    if (czgit_repo_tree(q->repo,q->path,name)) {
        strcpy(out->error,"Use a worktree name (a-z, 0-9, _, -)");
        return -1;
    }
    if (!*q->repo && q->op!=CZGIT_DROP_TREE && czgit_repo_exists(name)) {
        strcpy(out->error,"A repository has this name");
        return -1;
    }
    snprintf(root,sizeof root,CZGIT_ROOT "%s",name);
    bool drop=q->op==CZGIT_DROP_TREE;
    int old=0, next=0;
#ifndef CZ_CZGITFS
    bool staged=false, saved=false, published=false;
    cz_stat_t st;
#endif
    const char *error="Worktree database error";
    if (sqlite3_exec(db,"PRAGMA synchronous=FULL; BEGIN IMMEDIATE;"
                        "CREATE TABLE IF NOT EXISTS worktrees(name TEXT PRIMARY KEY,branch TEXT UNIQUE NOT NULL)",
                        NULL,NULL,NULL)) goto fail;
#ifdef CZ_CZGITFS
    if (czgitfs_busy(name,drop)) { error="Open worktree handles"; goto fail; }
#else
    if (czgit_snapshot(db)) goto fail;
#endif
    int exists=revision(db,"SELECT rev FROM worktrees JOIN tips ON tips.name=branch WHERE worktrees.name=?",
                        name,NULL,&old);
    if (exists<0) goto fail;
    if (drop && !exists) { error="Unknown worktree"; goto fail; }
    if (exists && q->op==CZGIT_ADD_TREE) { error="Worktree already exists"; goto fail; }
    bool ff=q->op==CZGIT_FF;
    if (ff) {
        int expected;
        if (!exists || czgit_tree(db,q->branch,other) || strcmp(other,name) ||
            revision(db,"SELECT rev FROM tips JOIN revisions ON id=rev WHERE name=? AND oid=?",
                     q->branch,q->oid,&expected)!=1 || expected!=old) {
            error="Worktree changed";
            goto fail;
        }
        if (revision(db,"WITH RECURSIVE chain(id) AS (SELECT id FROM revisions WHERE oid=?1 "
                        "UNION SELECT parent FROM links JOIN chain USING(id) WHERE parent IS NOT NULL) "
                        "SELECT id FROM revisions WHERE oid=?1 AND (SELECT rev FROM tips WHERE name=?2) IN chain",
                     q->other,q->branch,&next)!=1) {
            error="Not a fast-forward";
            goto fail;
        }
    } else if (!drop) {
        if (revision(db,"SELECT rev FROM tips JOIN revisions ON id=rev WHERE name=? AND oid=?",
                     q->branch,q->oid,&next)!=1) { error="Branch missing or moved"; goto fail; }
        if (czgit_tree(db,q->branch,other)) goto fail;
        if (*other && !strcmp(other,name) && q->op==CZGIT_CHECKOUT) {
#ifndef CZ_CZGITFS
            if (cz_stat(root,&st) || !st.is_dir) { error="Worktree missing"; goto fail; }
#endif
            sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
            snprintf(out->text,sizeof out->text,"%s %s",root,q->branch);
            return 0;
        }
        if (*other) { error="Branch already checked out"; goto fail; }
    } else if (*q->branch && (czgit_tree(db,q->branch,other) || strcmp(other,name) ||
               revision(db,"SELECT rev FROM tips JOIN revisions ON id=rev WHERE name=? AND oid=?",
                        q->branch,q->oid,&old)!=1)) {
        error="Worktree changed";
        goto fail;
    }
    if (ff && next==old) {
        sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
        strcpy(out->text,"Already up to date");
        return 0;
    }
#ifndef CZ_CZGITFS
    if (cz_mkdir_p("/sd/wt") || cz_stat(NEXT,&st)!=-CZ_ENOENT || cz_stat(PREV,&st)!=-CZ_ENOENT) {
        error="Inspect /sd/wt staging directories";
        goto fail;
    }
    if (!exists && cz_stat(root,&st)!=-CZ_ENOENT) { error="Destination exists"; goto fail; }
#endif
    int pending;
    if (exists && !sqlite3_table_column_metadata(db,"main","hunt","branch",NULL,NULL,NULL,NULL,NULL) &&
        czgit_exec(db,"SELECT 1 FROM hunt JOIN worktrees USING(branch) WHERE name=?",name)) {
        error="Finish bisect first";
        goto fail;
    }
    if (exists && revision(db,"SELECT 1 FROM staged JOIN worktrees USING(branch) WHERE name=? LIMIT 1",
                           name,NULL,&pending)!=0) { error="Staged changes"; goto fail; }
    if (exists && !sqlite3_table_column_metadata(db,"main","pending","tree",NULL,NULL,NULL,NULL,NULL)) {
        if (czgit_draft_active(db,name)) {
            error="Finish or abort czgit resolve first";
            goto fail;
        }
        if (czgit_clear(db,name)) goto fail;
    }
#ifdef CZ_CZGITFS
    int unused;
    if (exists && revision(db,"SELECT 1 FROM overlay WHERE tree=? LIMIT 1",name,NULL,&unused)!=0) {
        error="Dirty worktree"; goto fail;
    }
    if (ff && czgit_snapshot(db)) goto fail;
#else
    if (exists && files(db,old,root,VERIFY)) { error="Dirty or unreadable worktree"; goto fail; }
#endif
    if (ff) {
        sqlite3_stmt *s;
        if (sqlite3_prepare_v2(db,"UPDATE tips SET rev=?,summary='',checks='' WHERE name=?",-1,&s,NULL)) goto fail;
        int failed=sqlite3_bind_int(s,1,next) || sqlite3_bind_text(s,2,q->branch,-1,SQLITE_STATIC) ||
                   sqlite3_step(s)!=SQLITE_DONE || sqlite3_changes(db)!=1;
        sqlite3_finalize(s);
        if (failed) goto fail;
    } else if (bind_tree(db,name,drop ? NULL : q->branch)) goto fail;
#ifdef CZ_CZGITFS
    if (ff ? czgit_logged_commit(db,"fast-forward") : sqlite3_exec(db,"COMMIT",NULL,NULL,NULL)) goto fail;
    czgitfs_switched(name);
    snprintf(out->text,sizeof out->text,"%s %s",root,drop ? "removed" : q->branch);
    return 0;
#else
    /* The original directory stays intact until the replacement is complete.
     * Never reuse leftovers from a failed rollback or an interrupted switch. */
    error="Cannot stage worktree";
    if (!drop) {
        if (cz_mkdir(NEXT)) goto fail;
        staged=true;
        if (files(db,next,NEXT,BUILD)) goto fail;
    }
    error="Cannot switch worktree";
    if (exists) {
        if (cz_rename(root,PREV)) goto fail;
        saved=true;
        if (files(db,old,PREV,VERIFY)) goto fail;
    }
    if (!drop) {
        if (cz_rename(NEXT,root)) goto fail;
        published=true;
        if (files(db,next,root,VERIFY)) goto fail;
    }
    if (czgit_logged_commit(db,"fast-forward")) goto fail;
    snprintf(out->text,sizeof out->text,"%s %s%s",root,drop ? "removed" : q->branch,
             saved && files(db,old,PREV,CLEAN) ? " (inspect .prev)" : "");
    return 0;

#endif
fail:
#ifndef CZ_CZGITFS
    if (published && cz_rename(root,NEXT)) error="Recovery required in /sd/wt";
    if (saved && cz_rename(PREV,root)) error="Recovery required in /sd/wt";
    if (staged && files(db,next,NEXT,CLEAN)) error="Inspect /sd/wt/.next";
#endif
    sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
    strcpy(out->error,error);
    return -1;
}
#endif
