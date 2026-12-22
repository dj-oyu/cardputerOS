#ifdef CZ_CZGIT
#include "resolve.h"
#include <cz/utf8.h>
#include <stdio.h>
#include <string.h>

/* Only store the operation, fingerprint and explicit choices. The actual
 * three sides are regenerated inside a savepoint on each visit. */
static const char schema[]=
    "CREATE TABLE IF NOT EXISTS pending(tree TEXT PRIMARY KEY,branch TEXT,head TEXT,"
    "source TEXT,op INTEGER,slot INTEGER,token TEXT);"
    "CREATE TABLE IF NOT EXISTS decisions(tree TEXT,n INTEGER,token TEXT,choice INTEGER,"
    "edit TEXT,PRIMARY KEY(tree,n))";

int czgit_schema(sqlite3 *db)
{
    return sqlite3_exec(db,schema,NULL,NULL,NULL);
}

static const char *name(int op)
{
    switch (op) {
    case CZGIT_REBASE: return "rebase";
    case CZGIT_MERGE: return "merge";
    case CZGIT_REVERT: return "revert";
    case CZGIT_PICK: return "cherry-pick";
    case CZGIT_STASH_APPLY: return "stash apply";
    case CZGIT_STASH_POP: return "stash pop";
    default: return NULL;
    }
}

static int error(resolution_t *r, const char *msg)
{
    strlcpy(r->out->error,msg,sizeof r->out->error);
    return -1;
}

/* A rebase owns its worktree even before the first answer. Older
 * operations only reserve it once the user has saved a decision. */
int czgit_draft_active(sqlite3 *db, const char *tree)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,"SELECT 1 FROM pending p WHERE (?1 IS NULL OR p.tree=?1) AND "
        "(op=?2 OR EXISTS(SELECT 1 FROM decisions d WHERE d.tree=p.tree)) LIMIT 1",-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,tree,-1,SQLITE_STATIC);
    sqlite3_bind_int(s,2,CZGIT_REBASE);
    int rc=sqlite3_step(s);
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : rc==SQLITE_ROW ? 1 : -1;
}

int czgit_clear(sqlite3 *db, const char *tree)
{
    if (sqlite3_table_column_metadata(db,"main","pending","tree",NULL,NULL,NULL,NULL,NULL)) return 0;
    if (!sqlite3_table_column_metadata(db,"main","steps","tree",NULL,NULL,NULL,NULL,NULL) &&
        czgit_exec(db,"DELETE FROM steps WHERE tree=?",tree)) return -1;
    return czgit_exec(db,"DELETE FROM decisions WHERE tree=?",tree) ||
           czgit_exec(db,"DELETE FROM pending WHERE tree=?",tree);
}

static bool copy_col(sqlite3_stmt *s, int col, char *dst, size_t cap)
{
    const char *p=(const char *)sqlite3_column_text(s,col);
    return p && strlcpy(dst,p,cap)<cap;
}

int czgit_resume(resolution_t *r, czgit_request_t *q)
{
    const czgit_request_t *cmd=r->cmd;
    sqlite3_stmt *s;
    bool resume=cmd->op==CZGIT_RESOLVE;
    if (!resume && !name(q->op)) return 0;
    if (sqlite3_table_column_metadata(r->db,"main","pending","tree",NULL,NULL,NULL,NULL,NULL))
        return resume ? error(r,"No pending conflict") : 0;
    if (!resume) return czgit_draft_active(r->db,q->path) ? error(r,"Finish or abort czgit resolve first") : 0;
    if (sqlite3_prepare_v2(r->db,"SELECT branch,head,source,op,slot,token,"
        "(SELECT count(*) FROM decisions WHERE tree=?1) FROM pending WHERE tree=?1",-1,&s,NULL)) return -1;
    sqlite3_bind_text(s,1,cmd->path,-1,SQLITE_STATIC);
    int rc=sqlite3_step(s);
    if (rc!=SQLITE_ROW) {
        sqlite3_finalize(s);
        if (rc!=SQLITE_DONE) return -1;
        return error(r,"No pending conflict");
    }
    r->count=sqlite3_column_int(s,6);
    q->op=sqlite3_column_int(s,3);
    q->slot=sqlite3_column_int(s,4);
    bool ok=name(q->op) && copy_col(s,0,q->branch,sizeof q->branch) &&
        copy_col(s,1,q->oid,sizeof q->oid) && copy_col(s,2,q->other,sizeof q->other) &&
        copy_col(s,5,r->prior,sizeof r->prior);
    sqlite3_finalize(s);
    if (!ok || (*cmd->other && strcmp(cmd->other,r->prior))) return error(r,"Conflict changed; reopen");
    if (cmd->offset==CZGIT_REBASE && q->op!=CZGIT_REBASE) return error(r,"No rebase in progress");
    strcpy(r->out->token,r->prior);
    if (cmd->slot==CZ_ABORT) {
        if (czgit_clear(r->db,q->path)) return -1;
        strcpy(r->out->text,"Aborted");
        return 1;
    }
    if (strcmp(cmd->branch,q->branch) || strcmp(cmd->oid,q->oid))
        return error(r,"Branch changed; resolve --abort");
    if (q->op==CZGIT_REBASE && czgit_planning(q->slot) && cmd->slot!=CZ_CONTINUE)
        return error(r,"Open czgit rebase --edit-todo");
    if (cmd->slot==CZ_UNDO) {
        if (!r->count) return error(r,"Nothing to undo");
        if (czgit_exec(r->db,"DELETE FROM decisions WHERE tree=?1 AND n="
                            "(SELECT max(n) FROM decisions WHERE tree=?1)",q->path)) return -1;
        r->count--;
    }
    return 0;
}

static bool printable(fragment_t f)
{
    return f.data && !memchr(f.data,0,f.len) && cz_utf8_validate(f.data,f.len);
}

static void preview(char *dst, const char *label, fragment_t f)
{
    size_t n=strlen(dst);
    if (!f.data || !printable(f) || !f.len) {
        snprintf(dst+n,CZGIT_PAGE-n,"%s\n%s\n",label,!f.data ? "[deleted]" : !f.len ? "[empty]" : "[binary]");
        return;
    }
    size_t len=cz_utf8_truncate(f.data,f.len,1000);
    snprintf(dst+n,CZGIT_PAGE-n,"%s\n%.*s%s%s",label,(int)len,f.data,
             len<(size_t)f.len ? " ..." : "",len && f.data[len-1]=='\n' && len==(size_t)f.len ? "" : "\n");
}

int czgit_choice(resolution_t *r, int line, fragment_t base, fragment_t ours,
                 fragment_t theirs, fragment_t *chosen)
{
    const czgit_request_t *cmd=r->cmd;
    czgit_reply_t *out=r->out;
    char key[65], part[3][65]={{0}};
    fragment_t pieces[]={base,ours,theirs};
    for (int i=0;i<3;i++) if (pieces[i].data)
        czgit_blob(NULL,pieces[i].data,pieces[i].len,part[i]);
    char signature[1400];
    if (*r->step) r->layer=r->step;
    int n=snprintf(signature,sizeof signature,"%s\n%s\n%d/%d\n%s\n%s\n%s\n%s",
                   r->path,r->layer,line,r->seen,part[0],part[1],part[2],r->key);
    if (n<0 || n>=(int)sizeof signature) return -1;
    czgit_blob(NULL,signature,n,key);
    strcpy(r->key,key);
    int choice=0;
    if (r->seen<r->count) {
        sqlite3_stmt *s;
        if (sqlite3_prepare_v2(r->db,"SELECT choice,edit FROM decisions WHERE tree=? AND n=? AND token=?",
                               -1,&s,NULL)) return -1;
        sqlite3_bind_text(s,1,cmd->path,-1,SQLITE_STATIC);
        sqlite3_bind_int(s,2,r->seen);
        sqlite3_bind_text(s,3,key,-1,SQLITE_STATIC);
        bool found=sqlite3_step(s)==SQLITE_ROW && copy_col(s,1,r->edit,sizeof r->edit-2);
        if (found) choice=sqlite3_column_int(s,0);
        sqlite3_finalize(s);
        if (!found) return error(r,"Conflict changed; resolve --abort");
    } else if (cmd->op==CZGIT_RESOLVE && !r->answered &&
               (cmd->slot==CZ_OURS || cmd->slot==CZ_THEIRS || cmd->slot==CZ_EDIT || cmd->slot==CZ_SKIP)) {
        if (strcmp(key,r->prior)) return error(r,"Conflict changed; reopen");
        choice=cmd->slot;
        strcpy(r->edit,cmd->message);
        r->answered=true;
    } else {
        r->waiting=true;
        out->editable=line>0;
        if (*r->step && line) snprintf(out->text,sizeof out->text,"%s L%d  %s\n",r->path,line,r->subject);
        else if (*r->step) snprintf(out->text,sizeof out->text,"%s (file)  %s\n",r->path,r->subject);
        else if (line) snprintf(out->text,sizeof out->text,"%s   %s L%d\n",r->path,r->layer,line);
        else snprintf(out->text,sizeof out->text,"%s   %s (file)\n",r->path,r->layer);
        preview(out->text,"< ours",ours);
        preview(out->text,"> theirs",theirs);
        preview(out->text,"| base",base);
        snprintf(out->error,sizeof out->error,"Conflict: %.64s  (czgit resolve)",r->path);
        return -1;
    }
    r->seen++;
    if (choice==CZ_SKIP && *r->step) {
        r->skip=true;
        n=snprintf(signature,sizeof signature,"%s/skip",key);
        czgit_blob(NULL,signature,n,r->key);
        return -1;
    }
    if (choice==CZ_OURS) *chosen=ours;
    else if (choice==CZ_THEIRS) *chosen=theirs;
    else if (choice==CZ_EDIT && line>0 && cz_utf8_validate(r->edit,strlen(r->edit))) {
        fragment_t ref=base.len ? base : ours.len ? ours : theirs;
        if (ref.len && ref.data[ref.len-1]=='\n')
            strcat(r->edit,ref.len>1 && ref.data[ref.len-2]=='\r' ? "\r\n" : "\n");
        *chosen=(fragment_t){r->edit,(int)strlen(r->edit)};
    } else return error(r,"Choose ours or theirs");

    /* Include earlier decisions in the next prompt's identity. Undo and
     * re-answer in another client must invalidate an open confirmation. */
    char answer[65]="deleted";
    if (chosen->data) czgit_blob(NULL,chosen->data,chosen->len,answer);
    n=snprintf(signature,sizeof signature,"%s/%d/%s",key,choice,answer);
    czgit_blob(NULL,signature,n,r->key);
    size_t used=strlen(r->summary);
    if (sizeof r->summary-used>380) {
        const char *label=choice==CZ_OURS ? "ours" : choice==CZ_THEIRS ? "theirs" : "edit";
        const char *value=!chosen->data ? "[deleted]" : !chosen->len ? "[empty]" :
                          !printable(*chosen) ? "[binary]" : chosen->data;
        int len=value==chosen->data ? (int)cz_utf8_truncate(value,chosen->len,180) : (int)strlen(value);
        int pathlen=cz_utf8_truncate(r->path,strlen(r->path),100);
        snprintf(r->summary+used,sizeof r->summary-used,"%.*s  %s %s%d  %s\n%.*s%s%s",
                 pathlen,r->path,r->layer,line ? "L" : "#",line ? line : r->seen,label,len,value,
                 value==chosen->data && len<chosen->len ? " ..." : "",len && value[len-1]=='\n' ? "" : "\n");
    } else if (used && r->summary[used-1]!='.') strlcat(r->summary,"...",sizeof r->summary);
    return 0;
}

int czgit_pause(resolution_t *r, const czgit_request_t *q)
{
    const czgit_request_t *cmd=r->cmd;
    czgit_reply_t *out=r->out;
    char op[16],slot[16],seq[16];
    snprintf(op,sizeof op,"%d",q->op);
    snprintf(slot,sizeof slot,"%d",q->slot);
    snprintf(seq,sizeof seq,"%d",r->count);
    if (cmd->op==CZGIT_RESOLVE && cmd->slot==CZ_VIEW && !r->waiting && !r->seen)
        return error(r,"Conflict gone; resolve --abort");
    if (r->answered) {
        char choice[16];
        snprintf(choice,sizeof choice,"%d",cmd->slot);
        if (czgit_exec(r->db,"INSERT INTO decisions VALUES(?,CAST(? AS INTEGER),?,?,?)",
                       q->path,seq,r->prior,choice,cmd->message)) return -1;
    }
    if (!r->waiting) {
        if (r->seen<r->count || (((cmd->slot>=CZ_OURS && cmd->slot<=CZ_EDIT) || cmd->slot==CZ_SKIP) && !r->answered))
            return error(r,"Conflict changed; resolve --abort");
        /* Distinguish confirmation from the last question. */
        czgit_blob(NULL,r->key,strlen(r->key)+1,r->key);
        snprintf(out->text,sizeof out->text,"%s\nczgit resolve --continue",r->summary);
    }
    if (strcmp(r->prior,r->key) && (sqlite3_exec(r->db,schema,NULL,NULL,NULL) ||
        czgit_exec(r->db,"INSERT OR REPLACE INTO pending VALUES(?,?,?,?,?,?,?)",
                   q->path,q->branch,q->oid,q->other,op,slot,r->key))) return -1;
    if (q->op==CZGIT_REBASE && r->waiting)
        snprintf(out->operation,sizeof out->operation,"rebase %s",r->step);
    else snprintf(out->operation,sizeof out->operation,"%s %.10s",name(q->op),q->other);
    out->rebasing=q->op==CZGIT_REBASE;
    out->conflict=true;
    out->ready=!r->waiting;
    out->resolved=r->seen;
    strcpy(out->token,r->key);
    if (cmd->op==CZGIT_RESOLVE && cmd->slot!=CZ_CONTINUE) *out->error=0;
    return 0;
}
#endif
