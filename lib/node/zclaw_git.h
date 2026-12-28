/* Private to the single active ZClaw request. No shell evaluation, global
 * cwd changes or automatic staging. All paths resolve in the selected VFS. */
static int git_error(char *msg,const char *why)
{
    snprintf(msg,RESULT_CAP,"git: %s",why);
    return -1;
}

static const czgit_tip_t *git_tip(const czgit_history_t *h,const char *name,bool tree)
{
    for (int i=0;i<h->branches;i++) {
        const czgit_tip_t *t=&h->tips[i];
        if (t->rev<(unsigned)h->count && !strcmp(tree?t->tree:t->name,name)) return t;
    }
    return NULL;
}

static int git_pages(czgit_request_t *q,czgit_reply_t *out,char *msg)
{
    char token[65]="";
    do {
        if (czgit_read(q,out)) return git_error(msg,out->error);
        if (q->op==CZGIT_CACHED) {
            if (!q->offset) strcpy(token,out->token);
            if (strcmp(token,out->token)) return git_error(msg,"Index changed; retry diff --cached");
        }
        size_t n=strlen(out->text);
        if ((!n && out->more) || q->offset+n>=RESULT_CAP)
            return git_error(msg,"Output too large; use status --short or a smaller stage");
        memcpy(msg+q->offset,out->text,n+1);
        q->offset+=n;
    } while (out->more);
    if (q->op==CZGIT_CACHED && *msg) {
        strcpy(reviewed_index,token);
        strcpy(reviewed_head,q->oid);
        strcpy(reviewed_branch,q->branch);
    }
    return 0;
}

static int git_dispatch(const char *tree,const char *cmd,char *msg,czgit_reply_t *out)
{
    czgit_request_t q={.op=CZGIT_HISTORY};
    if (!*tree || strpbrk(cmd,"\r\n\t") || strlen(cmd)>511)
        return git_error(msg,"Expected one single-line git command (max 511 bytes)");
    czgit_repo_of(tree,q.repo);
    if (czgit_read(&q,out)) return git_error(msg,out->error);
    const czgit_history_t *h=&out->history;
    const czgit_tip_t *current=git_tip(h,tree,true);
    if (!strcmp(cmd,"branch") || !strcmp(cmd,"worktree list")) {
        bool trees=*cmd=='w';
        for (int i=0;i<h->branches;i++) {
            const czgit_tip_t *t=&h->tips[i];
            if (t->rev>=(unsigned)h->count || (trees && !*t->tree)) continue;
            size_t used=strlen(msg);
            snprintf(msg+used,RESULT_CAP-used,"%c %s%s%s%s %.10s\n",t==current?'*':' ',
                trees?CZGIT_ROOT:"",trees?t->tree:"",trees?" ":"",t->name,h->items[t->rev].oid);
        }
        return 0;
    }
    if (!current) return git_error(msg,"Unknown worktree; use worktree list and select with Ctrl+W");
    strcpy(q.branch,current->name);
    strcpy(q.oid,h->items[current->rev].oid);
    strcpy(q.other,tree);
    if (!strcmp(cmd,"status") || !strcmp(cmd,"status --short")) q.op=CZGIT_STATUS;
    else if (!strcmp(cmd,"diff")) q.op=CZGIT_PENDING;
    else if (!strcmp(cmd,"diff --cached") || !strcmp(cmd,"diff --staged")) {
        reviewed_index[0]=0;
        q.op=CZGIT_CACHED;
    } else if (!strcmp(cmd,"ls-files")) q.op=CZGIT_LS;
    else if (!strcmp(cmd,"log") || !strcmp(cmd,"log --oneline")) {
        q.op=CZGIT_COMMAND;
        strcpy(q.path,tree);
        strcpy(q.other,"log");
        strcpy(q.message,"--oneline\n-n\n16");
    } else if (!strcmp(cmd,"rev-parse HEAD") || !strcmp(cmd,"rev-parse --abbrev-ref HEAD")) {
        strcpy(msg,strstr(cmd,"--abbrev-ref")?q.branch:q.oid);
        return 0;
    }
    if (q.op!=CZGIT_HISTORY) return git_pages(&q,out,msg);
    if (request_kind==REVIEW) return git_error(msg,"Read-only: use status, diff, log, branch or worktree list");
    if (!strncmp(cmd,"add ",4) || !strncmp(cmd,"restore --staged ",17)) {
        const char *p=cmd+(*cmd=='a'?4:17);
        const char *ext=strrchr(p,'.');
        if (!ext || *p=='.' || *p=='-' || strspn(p,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")!=strlen(p) ||
            (strcmp(ext,".c") && strcmp(ext,".js") && strcmp(ext,".jsx") && strcmp(ext,".ts") && strcmp(ext,".tsx")))
            return git_error(msg,"Specify one root source file, e.g. add App.tsx or restore --staged App.tsx");
        q.op=*cmd=='a'?CZGIT_STAGE:CZGIT_UNSTAGE;
        if (snprintf(q.path,sizeof q.path,CZGIT_ROOT "%s/%s",tree,p)>=(int)sizeof q.path)
            return git_error(msg,"Path too long");
    } else if (!strncmp(cmd,"commit -m ",10) && cmd[10]) {
        if (!*reviewed_index || strcmp(reviewed_head,q.oid) || strcmp(reviewed_branch,q.branch))
            return git_error(msg,"Run diff --cached on the current HEAD first; commit includes the entire index");
        q.op=CZGIT_RECORD;
        q.slot=CZ_GUARDED_COMMIT;
        strcpy(q.path,reviewed_index);
        strcpy(q.message,cmd+10);
    } else {
        char buf[512];
        strcpy(buf,cmd);
        char *p=buf;
        char *verb=word(&p);
        char *name=word(&p);
        char *base=word(&p);
        char *extra=word(&p);
        if (*p || !*name || (*extra && strcmp(verb,"worktree")))
            return git_error(msg,"Use branch NAME [BASE], switch BRANCH, worktree add TREE BRANCH or merge --ff-only BRANCH");
        if (!strcmp(verb,"branch") && *name!='-') {
            q.op=CZGIT_BRANCH;
            if (strlcpy(q.branch,name,sizeof q.branch)>=sizeof q.branch) return git_error(msg,"Branch name too long");
        } else if (!strcmp(verb,"switch") && !*base) {
            q.op=CZGIT_CHECKOUT;
            strcpy(q.path,tree);
            base=name;
        } else if (!strcmp(verb,"worktree") && !strcmp(name,"add") && *base && *extra) {
            if (strlen(base)>16 || strspn(base,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=strlen(base))
                return git_error(msg,"Use a 1-16 character worktree name (letters, digits, _ or -)");
            q.op=CZGIT_ADD_TREE;
            strcpy(q.path,base);
            base=extra;
        } else if (!strcmp(verb,"merge") && !strcmp(name,"--ff-only") && *base) {
            q.op=CZGIT_FF;
            strcpy(q.path,tree);
        } else return git_error(msg,"Unsupported. Try status, diff, log, branch, switch, add FILE or commit -m MESSAGE");
        const czgit_tip_t *target=!*base || !strcmp(base,"HEAD")?current:git_tip(h,base,false);
        if (!target) return git_error(msg,"Unknown branch; use branch to list local names");
        if (q.op==CZGIT_FF) strcpy(q.other,h->items[target->rev].oid);
        else {
            strcpy(q.oid,h->items[target->rev].oid);
            if (q.op!=CZGIT_BRANCH) strcpy(q.branch,target->name);
        }
    }
    reviewed_index[0]=0;
    if (czgit_read(&q,out)) return git_error(msg,out->error);
    strcpy(msg,*out->text?out->text:"OK");
    return 0;
}

static int agent_git(const char *tree,const char *command,char *msg)
{
    czgit_reply_t *out=cz_malloc(sizeof *out);
    if (!out) return git_error(msg,"Out of memory");
    *msg=0;
    int rc=git_dispatch(tree,command,msg,out);
    cz_free(out);
    return rc;
}
