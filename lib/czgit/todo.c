#ifdef CZ_CZGIT
#include "resolve.h"
#include <cz/utf8.h>
#include <stdio.h>
#include <string.h>

static int fail(czgit_reply_t *out, const char *msg)
{
    strlcpy(out->error,msg,sizeof out->error);
    return -1;
}

/* Recover immutable slots from the source set, independent of the user's
 * permutation. A run ends at a fork, a merge or a tip. Sorting by the
 * youngest ID of each run keeps both dependencies ahead of every merge. */
int czgit_layout(sqlite3 *db, const char *tree)
{
    return czgit_exec(db,"CREATE TEMP TABLE nodes(id INTEGER PRIMARY KEY,p INTEGER,m INTEGER)") ||
        czgit_exec(db,"INSERT INTO nodes SELECT r.id,r.parent,m.parent FROM steps JOIN revisions r USING(oid) "
                      "LEFT JOIN merges m ON m.id=r.id WHERE tree=? AND pos>0",tree) ||
        czgit_exec(db,"CREATE TEMP TABLE layout(pos INTEGER PRIMARY KEY,id INTEGER UNIQUE,tail INTEGER)") ||
        czgit_exec(db,"WITH RECURSIVE edges(id,p) AS (SELECT id,p FROM nodes UNION ALL SELECT id,m FROM nodes "
                      "WHERE m IS NOT NULL), single(p) AS (SELECT p FROM edges GROUP BY p HAVING count(*)=1),"
                      "next(id,p) AS (SELECT n.id,n.p FROM nodes n JOIN single USING(p) JOIN nodes a ON a.id=n.p "
                      "WHERE n.m IS NULL AND a.m IS NULL AND n.id<n.p),"
                      "runs(id,tail) AS (SELECT id,id FROM nodes WHERE id NOT IN (SELECT p FROM next) "
                      "UNION ALL SELECT next.p,runs.tail FROM runs JOIN next USING(id)) "
                      "INSERT INTO layout SELECT row_number() OVER (ORDER BY tail DESC,id DESC),id,tail FROM runs") ||
        czgit_exec(db,"CREATE INDEX layout_tail ON layout(tail,pos)");
}

/* Store immutable source IDs rather than copying file contents. The
 * boundary selects the series, independently of the destination. */
int czgit_plan_create(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    czgit_request_t range=*q;
    int base,tip;
    if (*q->message && strlcpy(range.other,q->message,sizeof range.other)>=sizeof range.other) return -1;
    if (czgit_merge_base(db,&range,&base,&tip)<0) return fail(out,"Missing or multiple merge bases");
    char tree[48], stop[16],op[16],mode[16];
    if (czgit_tree(db,q->branch,tree) || !*tree || strcmp(tree,q->path)) return fail(out,"Worktree changed");
    snprintf(stop,sizeof stop,"%d",base);
    snprintf(op,sizeof op,"%d",CZGIT_REBASE);
    snprintf(mode,sizeof mode,"%d",q->slot);
    if (czgit_schema(db) || czgit_clear(db,tree) ||
        czgit_exec(db,"CREATE TABLE IF NOT EXISTS steps(tree TEXT,pos INTEGER,oid TEXT,action TEXT,"
                      "msg TEXT,PRIMARY KEY(tree,oid))") ||
        czgit_exec(db,"INSERT INTO pending SELECT ?1,?2,?3,?4,?5,?6,lower(hex(randomblob(16))) "
                      "FROM tips JOIN revisions ON id=rev WHERE name=?2 AND oid=?3 "
                      "AND EXISTS(SELECT 1 FROM revisions WHERE oid=?4) "
                      "AND NOT EXISTS(SELECT 1 FROM staged WHERE branch=?2)",
                   tree,q->branch,q->oid,q->other,op,mode) || sqlite3_changes(db)!=1)
        return fail(out,"Branch moved or index not empty");
    if (q->slot>=CZ_MERGES) {
        if (czgit_exec(db,"INSERT INTO steps VALUES(?,0,?,'upstream',NULL)",tree,range.other)) return -1;
        if (!czgit_planning(q->slot)) return 0;
        if (czgit_exec(db,"WITH RECURSIVE a(id) AS (SELECT id FROM revisions WHERE oid=?1 UNION "
                          "SELECT parent FROM links JOIN a USING(id)),"
                          "b(id) AS (SELECT id FROM revisions WHERE oid=?2 UNION "
                          "SELECT parent FROM links JOIN b USING(id)) "
                          "INSERT INTO steps SELECT ?3,1,oid,'pick',NULL FROM a JOIN revisions USING(id) "
                          "WHERE id NOT IN b",q->oid,range.other,tree)) return -1;
        if (!sqlite3_changes(db)) return fail(out,"No commits to edit");
        if (czgit_layout(db,tree)) return -1;
        return czgit_exec(db,"UPDATE steps SET pos=(SELECT pos FROM layout JOIN revisions USING(id) "
                             "WHERE revisions.oid=steps.oid) WHERE tree=? AND pos>0",tree);
    }
    if (czgit_exec(db,"WITH RECURSIVE chain(id) AS (SELECT id FROM revisions WHERE oid=?1 "
                      "UNION SELECT parent FROM revisions JOIN chain USING(id) WHERE parent>id AND id<CAST(?2 AS INTEGER)) "
                      "INSERT INTO steps SELECT ?3,row_number() OVER (ORDER BY id DESC),oid,'pick',NULL "
                      "FROM chain JOIN revisions USING(id) WHERE id<CAST(?2 AS INTEGER)",q->oid,stop,tree)) return -1;
    int n=sqlite3_changes(db);
    if (!n && q->slot==CZ_PLANNING) return fail(out,"No commits to edit");
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT count(*),max(r.parent),count(m.id) FROM steps JOIN revisions r USING(oid) "
                              "LEFT JOIN merges m ON m.id=r.id WHERE tree=?",-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,tree,-1,SQLITE_STATIC);
    bool valid=sqlite3_step(s)==SQLITE_ROW && sqlite3_column_int(s,0)==n && !sqlite3_column_int(s,2)
        && (!n || sqlite3_column_int(s,1)==base);
    sqlite3_finalize(s);
    return valid ? 0 : fail(out,"Cannot rebase across a merge commit");
}

static int page(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out, int start)
{
    sqlite3_stmt *s;
    const char *sql=out->graph ?
        "SELECT action,steps.oid,coalesce(msg,title),lane,"
        "(SELECT min(pos) FROM layout WHERE tail=l.tail),(SELECT max(pos) FROM layout WHERE tail=l.tail),"
        "n.m IS NOT NULL,(SELECT pos FROM layout WHERE id=n.p),(SELECT pos FROM layout WHERE id=n.m) "
        "FROM steps JOIN revisions r USING(oid) JOIN layout l USING(pos) JOIN nodes n ON n.id=l.id "
        "WHERE tree=? ORDER BY pos LIMIT ? OFFSET ?" :
        "SELECT action,steps.oid,coalesce(msg,title) FROM steps JOIN revisions USING(oid) "
        "WHERE tree=? ORDER BY pos LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->path,-1,SQLITE_STATIC);
    sqlite3_bind_int(s,2,CZ_TODO_ROWS);
    sqlite3_bind_int(s,3,start);
    int rc,n=0;
    out->first=start;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        czgit_step_t *row=&out->rows[n++];
        const char *title=(const char *)sqlite3_column_text(s,2);
        strlcpy(row->action,(const char *)sqlite3_column_text(s,0),sizeof row->action);
        strlcpy(row->oid,(const char *)sqlite3_column_text(s,1),sizeof row->oid);
        size_t len=cz_utf8_truncate(title,strcspn(title,"\r\n"),sizeof row->title-1);
        memcpy(row->title,title,len);
        char scope[64]="";
        if (out->graph) {
            row->lane=sqlite3_column_int(s,3)&3;
            row->first=sqlite3_column_int(s,4);
            row->last=sqlite3_column_int(s,5);
            row->merge=sqlite3_column_int(s,6);
            row->left=sqlite3_column_int(s,7);
            row->right=sqlite3_column_int(s,8);
            if (row->merge) snprintf(scope,sizeof scope,"merge %d+%d ",row->left,row->right);
            else snprintf(scope,sizeof scope,"[%d-%d] ",row->first,row->last);
        }
        size_t used=strlen(out->text);
        snprintf(out->text+used,sizeof out->text-used,"%d %s%s %s %s\n",start+n,scope,row->action,row->oid,row->title);
    }
    sqlite3_finalize(s);
    if (rc!=SQLITE_DONE || (n<CZ_TODO_ROWS && start+n<out->total)) return fail(out,"Missing plan commit");
    out->more=start+n<out->total;
    return 0;
}

int czgit_plan_edit(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    static const char *const actions[]={"","","pick","squash","fixup","drop","reword"};
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT source,token,(SELECT count(*) FROM steps WHERE tree=?1 AND pos>0),slot "
                              "FROM pending WHERE tree=?1 AND branch=?2 AND head=?3 AND op=?4 AND slot IN (?5,?6,?7)",
                              -1,&s,NULL)) return fail(out,"No editable rebase");
    sqlite3_bind_text(s,1,q->path,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,2,q->branch,-1,SQLITE_STATIC);
    sqlite3_bind_text(s,3,q->oid,-1,SQLITE_STATIC);
    sqlite3_bind_int(s,4,CZGIT_REBASE);
    sqlite3_bind_int(s,5,CZ_PLANNING);
    sqlite3_bind_int(s,6,CZ_EDIT_MERGES);
    sqlite3_bind_int(s,7,CZ_EDIT_COUSINS);
    if (sqlite3_step(s)==SQLITE_ROW) {
        snprintf(out->operation,sizeof out->operation,"onto %.10s",sqlite3_column_text(s,0));
        strlcpy(out->token,(const char *)sqlite3_column_text(s,1),sizeof out->token);
        out->total=sqlite3_column_int(s,2);
        out->graph=sqlite3_column_int(s,3)!=CZ_PLANNING;
    }
    sqlite3_finalize(s);
    if (!out->total) return fail(out,"No editable rebase or branch moved");
    if (*q->other && strcmp(out->token,q->other)) return fail(out,"Plan changed; reopen");
    if (out->graph && q->op==CZGIT_TODO && czgit_layout(db,q->path)) return -1;
    if (q->slot==CZ_LIST) return q->offset<out->total ? page(db,q,out,q->offset) : fail(out,"Invalid plan page");
    if (q->offset<1 || q->offset>out->total) return fail(out,"Invalid plan row");
    int pos=q->offset;
    if (out->graph) {
        if (sqlite3_prepare_v2(db,"SELECT m IS NOT NULL,tail=(SELECT tail FROM layout WHERE pos=?2) "
                                  "FROM layout JOIN nodes USING(id) WHERE pos=?1",-1,&s,NULL)) return -1;
        sqlite3_bind_int(s,1,pos);
        sqlite3_bind_int(s,2,q->dest);
        bool valid=sqlite3_step(s)==SQLITE_ROW &&
            (!sqlite3_column_int(s,0) || q->slot==CZ_REWORD || q->slot==CZ_PICK) &&
            (q->slot!=CZ_MOVE || sqlite3_column_int(s,1));
        sqlite3_finalize(s);
        if (!valid) return fail(out,"Cannot cross a fork or merge");
    }
    char src[16],dst[16];
    snprintf(src,sizeof src,"%d",pos);
    if (q->slot==CZ_MOVE) {
        pos=q->dest;
        if (pos<1 || pos>out->total) return fail(out,"Invalid destination");
        snprintf(dst,sizeof dst,"%d",pos);
        if (czgit_exec(db,"UPDATE steps SET pos=CASE WHEN pos=?2 THEN ?3 WHEN ?2+0<?3+0 THEN pos-1 ELSE pos+1 END "
                          "WHERE tree=?1 AND pos BETWEEN min(?2+0,?3+0) AND max(?2+0,?3+0)",q->path,src,dst)) return -1;
    } else {
        if (q->slot<CZ_PICK || q->slot>CZ_REWORD) return -1;
        if (q->slot==CZ_REWORD && (!q->message[strspn(q->message," \r\n\t")] ||
            !cz_utf8_validate(q->message,strlen(q->message)))) return fail(out,"Message required");
        if (czgit_exec(db,"UPDATE steps SET action=?,msg=? WHERE tree=? AND pos=?",actions[q->slot],
                       q->slot==CZ_REWORD ? q->message : (const char *)NULL,q->path,src)) return -1;
    }
    const char *check=out->graph ?
        "SELECT 1 FROM (SELECT action,row_number() OVER (PARTITION BY tail ORDER BY pos) AS n "
        "FROM steps JOIN layout USING(pos) WHERE tree=? AND action!='drop') "
        "WHERE n=1 AND action NOT IN ('pick','reword') LIMIT 1" :
        "SELECT 1 FROM (SELECT action FROM steps WHERE tree=? AND action!='drop' ORDER BY pos LIMIT 1) "
        "WHERE action IN ('pick','reword')";
    if (sqlite3_prepare_v2(db,check,-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,q->path,-1,SQLITE_STATIC);
    bool ok=sqlite3_step(s)==(out->graph ? SQLITE_DONE : SQLITE_ROW);
    sqlite3_finalize(s);
    if (!ok) return fail(out,"First kept row must be pick or reword");
    czgit_blob(NULL,out->token,strlen(out->token),out->token);
    if (czgit_exec(db,"UPDATE pending SET token=? WHERE tree=?",out->token,q->path)) return -1;
    return page(db,q,out,(pos-1)/CZ_TODO_ROWS*CZ_TODO_ROWS);
}
#endif
