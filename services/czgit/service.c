#ifdef CZ_CZGIT
#include <cz/czgit.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/port.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>
#include <cz/czgit_net.h>

extern void czgit_query(const czgit_request_t *, czgit_reply_t *);

static void serve(void *arg)
{
    cz_msg_t msg;
    czgit_request_t q;
    static czgit_reply_t out;
    int n;
    while ((n = cz_port_recv(arg, &msg, &q, sizeof q, -1)) >= 0) {
        if (n != sizeof q || q.offset < 0 || q.oid[64] || q.other[64] ||
            q.branch[127] || q.message[511] || q.path[511] || q.repo[CZGIT_REPO-1]) {
            cz_port_reply(arg, &msg, NULL, 0);
            continue;
        }
        czgit_query(&q, &out);
        cz_port_reply(arg, &msg, &out, sizeof out);
    }
}

static int start_czgit(void)
{
    int err;
#ifdef CZ_CZGITFS
    extern int czgitfs_mount(void);
    err=czgitfs_mount();
    if (err) return err;
#endif
    cz_port_t *port = cz_port_create(CZGIT_PORT, 4, sizeof(czgit_request_t), &err);
    if (!port) return err;
    if (cz_thread_create("czgit", serve, port, 128*1024, CZ_PRIO_NORMAL)) return 0;
    cz_port_close(port);
    return -CZ_ENOMEM;
}
CZ_INIT(start_czgit, CZ_INIT_SERVICE);

int czgit_read(const czgit_request_t *request, czgit_reply_t *result)
{
    int n = cz_port_call(CZGIT_PORT, request, sizeof *request, result, sizeof *result, -1);
    if (n != sizeof *result) strcpy(result->error, "czgit service unavailable");
    return result->error[0] ? -1 : 0;
}

static int resolve(const char *repo, const czgit_history_t *h, const char *ref, char *oid)
{
    for (int i = 0; i < h->branches; i++) {
        if (!strcmp(h->tips[i].name, ref)) {
            strcpy(oid, h->items[h->tips[i].rev].oid);
            return 0;
        }
    }
    if (!*ref || strlen(ref)>64) return -1;
    czgit_request_t q={.op=CZGIT_LOOKUP};
    strcpy(q.oid,ref);
    strcpy(q.repo,repo);
    czgit_reply_t *result=cz_malloc(sizeof *result);
    if (!result) return -1;
    int rc=czgit_read(&q,result);
    if (!rc) strcpy(oid,result->text);
    cz_free(result);
    return rc;
}

static int stash_args(czgit_request_t *q, int argc, char **argv)
{
    int i=2;
    q->op=CZGIT_STASH_PUSH;
    if (i<argc && argv[i][0]!='-') {
        const char *sub=argv[i++];
        if (!strcmp(sub,"list")) return i==argc ? (q->op=CZGIT_STASH_LIST,0) : -1;
        if (!strcmp(sub,"show")) q->op=CZGIT_STASH_SHOW;
        else if (!strcmp(sub,"apply")) q->op=CZGIT_STASH_APPLY;
        else if (!strcmp(sub,"pop")) q->op=CZGIT_STASH_POP;
        else if (!strcmp(sub,"drop")) q->op=CZGIT_STASH_DROP;
        else if (strcmp(sub,"push")) return -1;
    }
    if (q->op==CZGIT_STASH_PUSH) {
        for (;i<argc;i++) {
            if (!strcmp(argv[i],"-u") || !strcmp(argv[i],"--include-untracked")) strcpy(q->other,"-u");
            else if (!strcmp(argv[i],"-m") && i+1<argc) {
                if (strlcpy(q->message,argv[++i],sizeof q->message)>=sizeof q->message) return -1;
            } else return -1;
        }
        return 0;
    }
    if (i<argc && !strcmp(argv[i],"--index") && q->op!=CZGIT_STASH_DROP) i++;
    if (i==argc) return 0;
    if (i+1!=argc) return -1;
    const char *p=argv[i];
    bool ref=!strncmp(p,"stash@{",7);
    if (ref) p+=7;
    if (*p<'0' || *p>'9') return -1;
    while (*p>='0' && *p<='9') {
        if (q->slot>99999999) return -1;
        q->slot=q->slot*10+(*p++-'0');
    }
    return strcmp(p,ref ? "}" : "");
}

static int row_number(const char *p)
{
    int n=0;
    while (*p) {
        if (*p<'0' || *p>'9' || n>99999999) return -1;
        n=10*n+(*p++-'0');
    }
    return n;
}

static int rebase_ref(const char *repo, const czgit_history_t *h, const char *head, const char *ref, char *oid)
{
    if (!strcmp(ref,"HEAD")) { strcpy(oid,head); return 0; }
    if (strncmp(ref,"HEAD~",5)) return resolve(repo,h,ref,oid);
    czgit_request_t q={.op=CZGIT_LOOKUP,.offset=row_number(ref+5)};
    if (!ref[5] || q.offset<0) return -1;
    strcpy(q.oid,head);
    strcpy(q.repo,repo);
    czgit_reply_t *out=cz_malloc(sizeof *out);
    if (!out) return -1;
    int rc=czgit_read(&q,out);
    if (!rc) strcpy(oid,out->text);
    cz_free(out);
    return rc;
}

static int edit_args(czgit_request_t *q, int argc, char **argv)
{
    q->op=CZGIT_TODO;
    if (argc==3) return 0;
    if (argc<5 || (q->offset=row_number(argv[4]))<1) return -1;
    const char *names[]={"","move","pick","squash","fixup","drop","reword"};
    for (int i=CZ_MOVE;i<=CZ_REWORD;i++) if (!strcmp(argv[3],names[i])) q->slot=i;
    if (q->slot==CZ_MOVE) return argc==6 && (q->dest=row_number(argv[5]))>0 ? 0 : -1;
    if (q->slot!=CZ_REWORD) return q->slot && argc==5 ? 0 : -1;
    for (int i=5;i<argc;i++) {
        if ((i>5 && strlcat(q->message," ",sizeof q->message)>=sizeof q->message) ||
            strlcat(q->message,argv[i],sizeof q->message)>=sizeof q->message) return -1;
    }
    return argc>5 ? 0 : -1;
}

/* One vocabulary for dispatch, per-command help and error recovery.
 * Reject unknown verbs before opening the DB (even on a fresh SD). */
typedef struct { const char *name, *args; bool extended; } verb_t;
static const verb_t verbs[] = {
    {"init","[NAME]",false},
    {"repo","[list] | remove NAME [--force]",false},
    {"status","[--short|--porcelain|--porcelain=v2]",false},
    {"diff","[--cached|--staged] [--name-only|--stat] | [--name-only|--stat] REF REF",false},
    {"add","FILE...",false},
    {"restore","--staged FILE...",false},
    {"commit","[--amend] -m MSG | --amend --no-edit | BRANCH FILE MSG",false},
    {"rm","BRANCH FILE MSG",false},
    {"log","[--oneline] [-n N] [--grep=TEXT] [--format=FMT] [REF]",true},
    {"show","REF",false},
    {"checks","REF",false},
    {"ls-files","",false},
    {"rev-parse","[--short|--verify] REF | --show-toplevel | --is-inside-work-tree | --abbrev-ref HEAD",false},
    {"clone","URL|OWNER/REPO [NAME] [-b BRANCH] [--depth N | --full]",false},
    {"fetch","[REMOTE [BRANCH]]",false},
    {"pull","[--ff-only] [REMOTE [BRANCH]]",false},
    {"push","[-u] [--force] [REMOTE [NAME[:NAME]]] | --delete REMOTE NAME",false},
    {"remote","[-v] | add NAME URL | set-url NAME URL | remove NAME",true},
    {"ls-remote","[REMOTE | URL]",false},
    {"auth","[HOST [USER] | --remove HOST]",false},
    {"config","user.name|user.email [VALUE]",false},
    {"branch","[-r] | [NAME REF] | -m OLD NEW | -d NAME | -D NAME",false},
    {"checkout","BRANCH [NAME]",false},
    {"switch","BRANCH [NAME]",false},
    {"worktree","list | add NAME BRANCH | remove NAME",false},
    {"merge","[--ff-only] REF",false},
    {"revert","REF",false},
    {"cherry-pick","REF",false},
    {"stash","[push [-u] [-m MSG] | list | show [N] | apply [N] | pop [N] | drop [N]]",false},
    {"reset","[--soft|--mixed|--hard] [REF]",true},
    {"reflog","[BRANCH]",true},
    {"clean","-n|-f [-d]",true},
    {"mv","OLD NEW",true},
    {"grep","[-n] TEXT [REF]",true},
    {"blame","[REF] FILE",true},
    {"tag","[NAME [REF] | -d NAME]",true},
    {"describe","[--tags] [REF]",true},
    {"bisect","start BAD GOOD | good|bad|log|reset",true},
    {"range-diff","A..B C..D",true},
    {"archive","-o /sd/NAME.tar REF",true},
    {"bundle","create /sd/NAME.bundle REF|--all",true},
    {"rebase","[-i] [-r | --rebase-merges] [--onto NEW] UPSTREAM | --continue | --skip | --abort\n    --edit-todo [move N M | pick N | squash N | fixup N | drop N | reword N MSG]",false},
    {"resolve","[ours | theirs | edit TEXT | undo | --continue | --abort]",false},
    {"count-objects","",false},
    {"fsck","",false},
    {"gc","[--dry-run] [--aggressive] [--prune=now]",false},
    {"filter-repo","--path PATH --invert-paths [--dry-run | --force]",false}
};

static void syntax(cz_tty_t *tty, const char *cmd, const verb_t *v)
{
    cz_tty_printf(tty,"%s %s%s%s\n",cmd,v->name,*v->args?" ":"",v->args);
}

static int unsupported(cz_tty_t *tty, const char *cmd, const char *name)
{
    cz_tty_printf(tty,"czgit: unsupported command '%.40s' (git = czgit)\n",name);
    if (!strcmp(name,"-C"))
        cz_tty_printf(tty,"Run cd DIR first, then %s status --short\n",cmd);
    else if (!strcmp(name,"--no-pager"))
        cz_tty_puts(tty,"Omit --no-pager; output is already plain text.\n");
    else if (!strcmp(name,"stage"))
        cz_tty_printf(tty,"Try: %s add FILE\n",cmd);
    else if (!strcmp(name,"unstage"))
        cz_tty_printf(tty,"Try: %s restore --staged FILE\n",cmd);
    else if (!strcmp(name,"rev-list"))
        cz_tty_printf(tty,"For local history try: %s log --oneline\n",cmd);
    else
        cz_tty_printf(tty,"Supported commands: %s help\n",cmd);
    return 1;
}

static int repositories(cz_tty_t *tty, int argc, char **argv, czgit_request_t *q, czgit_reply_t *out)
{
    if (argc==2 || (argc==3 && !strcmp(argv[2],"list"))) {
        char names[CZGIT_REPOS][CZGIT_REPO], path[80];
        int n=czgit_repo_list(names,CZGIT_REPOS);
        for (int i=0;i<n;i++) {
            cz_stat_t st;
            if (czgit_repo_file(names[i],path,sizeof path) || cz_stat(path,&st)) continue;
            cz_tty_printf(tty,"%s %s %u KiB\n",*names[i] ? names[i] : CZGIT_LOCAL,path,(unsigned)((st.size+1023)/1024));
        }
        if (!n) cz_tty_puts(tty,"No repository yet: git clone URL, or git init NAME\n");
        return 0;
    }
    bool force=argc==5 && !strcmp(argv[4],"--force");
    if (strcmp(argv[2],"remove") || argc<4 || (argc==5 && !force) || argc>5) return CZGIT_NOT_NET;
    q->op=CZGIT_DESTROY;
    q->slot=force;
    if (strlcpy(q->repo,strcmp(argv[3],CZGIT_LOCAL) ? argv[3] : "",sizeof q->repo)>=sizeof q->repo || !*argv[3])
        strcpy(out->error,"No such repository");
    else if (!czgit_read(q,out)) {
        cz_tty_printf(tty,"%s\n",out->text);
        return 0;
    }
    cz_tty_printf(tty,"czgit: %s\n",out->error);
    if (!force && czgit_repo_exists(q->repo)) cz_tty_printf(tty,"git repo remove %s --force deletes it with everything in it\n",argv[3]);
    return 1;
}

static int command(cz_tty_t *tty, int argc, char **argv)
{
    char shifted[80];
    const char *cwd=cz_shell_cwd(tty);
    if (argc>3 && !strcmp(argv[1],"--repo")) {
        /* as if in its worktree, also when it has none */
        snprintf(shifted,sizeof shifted,strcmp(argv[2],CZGIT_LOCAL) ? CZGIT_ROOT "%.47s" : "/sd",argv[2]);
        if (!czgit_repo_exists(strcmp(argv[2],CZGIT_LOCAL) ? argv[2] : "")) {
            cz_tty_printf(tty,"czgit: no repository %.47s (git repo lists them)\n",argv[2]);
            return 1;
        }
        cwd=shifted;
        argv[2]=argv[0];
        argv+=2;
        argc-=2;
    }
    const char *cmd=argv[0];
    bool help=argc<2 || !strcmp(argv[1],"help") || !strcmp(argv[1],"--help") || !strcmp(argv[1],"-h");
    if (help && argc<=2) {
        cz_tty_puts(tty,"git = czgit. Use help with a command for its syntax.\nOutside of " CZGIT_ROOT "NAME: git --repo NAME COMMAND\n");
        for (size_t i=0;i<sizeof verbs/sizeof verbs[0];i++) syntax(tty,cmd,&verbs[i]);
        return 0;
    }
    const char *name=argv[help?2:1];
    const verb_t *verb=NULL;
    for (size_t i=0;i<sizeof verbs/sizeof verbs[0];i++)
        if (!strcmp(name,verbs[i].name)) { verb=&verbs[i]; break; }
    if (!verb) return unsupported(tty,cmd,name);
    if (help || (argc==3 && (!strcmp(argv[2],"--help") || !strcmp(argv[2],"-h")))) {
        syntax(tty,cmd,verb);
        return 0;
    }
    if (argc==3 && !strcmp(name,"branch") && !strcmp(argv[2],"--show-current")) {
        cz_tty_printf(tty,"czgit: unsupported branch option. Try: %s rev-parse --abbrev-ref HEAD\n",cmd);
        return 1;
    }
    if (argc>2 && (!strcmp(name,"switch") || !strcmp(name,"checkout")) && argv[2][0]=='-') {
        cz_tty_printf(tty,"czgit: expected an existing branch. List branches: %s branch\n",cmd);
        syntax(tty,cmd,verb);
        return 1;
    }
    int net=czgit_net(tty,cwd,argc,argv);
    if (net>=0) return net;
    if (net!=CZGIT_NOT_NET) {
        cz_tty_puts(tty,"czgit: unsupported option or invalid arguments. Usage:\n");
        syntax(tty,cmd,verb);
        return 1;
    }
    czgit_request_t q = {0};
    czgit_reply_t *out = cz_malloc(sizeof *out);
    if (!out) return 1;
    int status = 1;
    if (!strcmp(name,"repo")) {
        memset(out,0,sizeof *out);
        status=repositories(tty,argc,argv,&q,out);
        if (status==CZGIT_NOT_NET) { status=1; goto usage; }
        goto done;
    }
    if (!strcmp(name,"init")) {
        if (argc>3 || (argc==3 && strlcpy(q.repo,argv[2],sizeof q.repo)>=sizeof q.repo)) goto usage;
        q.op=CZGIT_INIT;
        if (!*q.repo) goto write;
        if (czgit_read(&q,out)) goto error;
        q.op=CZGIT_HISTORY;
        if (czgit_read(&q,out)) goto error;
        q.op=CZGIT_CHECKOUT;
        strcpy(q.branch,"main");
        strcpy(q.oid,out->history.newest);
        strcpy(q.path,q.repo);
        goto write;
    }
    if (czgit_repo_pick(cwd,q.repo,out->error)) goto error;
    if (!strcmp(name,"add") || (!strcmp(name,"restore") && argc>2 && !strcmp(argv[2],"--staged"))) {
        for (int i=!strcmp(name,"add")?2:3;i<argc;i++)
            if (argv[i][0]=='-') goto usage;
    }
    /* Bypass history loading so fsck can diagnose broken refs. */
    if (argc==2 && (!strcmp(argv[1],"count-objects") || !strcmp(argv[1],"fsck"))) {
        q.op=!strcmp(argv[1],"fsck") ? CZGIT_FSCK : CZGIT_COUNT;
        goto write;
    }
    if (!strcmp(argv[1],"gc")) {
        bool preview=false, compact=false;
        for (int i=2;i<argc;i++) {
            if (!strcmp(argv[i],"--dry-run")) preview=true;
            else if (!strcmp(argv[i],"--aggressive")) compact=true;
            else if (!strcmp(argv[i],"--prune=now")) strcpy(q.other,"now");
            else goto usage;
        }
        q.op=preview ? CZGIT_PLAN : compact ? CZGIT_VACUUM : CZGIT_GC;
        goto write;
    }
    if (czgit_read(&q, out)) goto error;
    const czgit_history_t *h = &out->history;
    bool extended=!strcmp(out->token,"cli-v2");
    if ((verb->extended || (argc==3 && !strcmp(name,"branch") && !strcmp(argv[2],"-r"))) && (strcmp(name,"log") || argc!=2)) {
        q.op=CZGIT_COMMAND;
        strcpy(q.other,argv[1]);
        size_t root=strlen(CZGIT_ROOT);
        for (int i=0;i<h->branches;i++) {
            const czgit_tip_t *t=&h->tips[i];
            size_t n=strlen(t->tree);
            if (n && !strncmp(cwd,CZGIT_ROOT,root) && !strncmp(cwd+root,t->tree,n) &&
                (!cwd[root+n] || cwd[root+n]=='/')) {
                strcpy(q.branch,t->name);
                strcpy(q.path,t->tree);
                strcpy(q.oid,h->items[t->rev].oid);
                break;
            }
        }
        for (int i=2;i<argc;i++) {
            if (!*argv[i] || strpbrk(argv[i],"\r\n") ||
                (i>2 && strlcat(q.message,"\n",sizeof q.message)>=sizeof q.message) ||
                strlcat(q.message,argv[i],sizeof q.message)>=sizeof q.message) goto invalid;
        }
        if (!strcmp(argv[1],"log")) {
            if (!extended || !h->writable) goto incompatible;
            goto pages;
        }
        goto write;
    }
    int files=0;
    const char *onto=NULL,*upstream=NULL;
    if (!strcmp(argv[1],"rebase") && argc>=3) {
        if (!strcmp(argv[2],"--edit-todo")) {
            if (edit_args(&q,argc,argv)) goto usage;
        } else if (argc==3 && argv[2][0]=='-') {
            q.op=CZGIT_RESOLVE;
            q.offset=CZGIT_REBASE;
            if (!strcmp(argv[2],"--continue")) q.slot=CZ_CONTINUE;
            else if (!strcmp(argv[2],"--abort")) q.slot=CZ_ABORT;
            else if (!strcmp(argv[2],"--skip")) q.slot=CZ_SKIP;
            else goto usage;
        } else {
            q.op=CZGIT_REBASE;
            bool interactive=false;
            int graph=0;
            for (int i=2;i<argc;i++) {
                if (!strcmp(argv[i],"-i") && !interactive) interactive=true;
                else if (!graph && (!strcmp(argv[i],"-r") || !strcmp(argv[i],"--rebase-merges") ||
                                    !strcmp(argv[i],"--rebase-merges=no-rebase-cousins"))) graph=CZ_MERGES;
                else if (!graph && !strcmp(argv[i],"--rebase-merges=rebase-cousins")) graph=CZ_COUSINS;
                else if (!strcmp(argv[i],"--onto") && !onto && i+1<argc) onto=argv[++i];
                else if (argv[i][0]!='-' && !upstream) upstream=argv[i];
                else goto usage;
            }
            if (!upstream) goto usage;
            if (interactive && graph) q.slot=graph==CZ_COUSINS ? CZ_EDIT_COUSINS : CZ_EDIT_MERGES;
            else q.slot=graph ? graph : interactive ? CZ_PLANNING : onto ? CZ_PLANNED : CZ_LINEAR;
        }
    } else if (!strcmp(argv[1],"resolve")) {
        q.op=CZGIT_RESOLVE;
        if (argc>=4 && !strcmp(argv[2],"edit")) {
            q.slot=CZ_EDIT;
            for (int i=3;i<argc;i++) {
                if ((i>3 && strlcat(q.message," ",sizeof q.message)>=sizeof q.message) ||
                    strlcat(q.message,argv[i],sizeof q.message)>=sizeof q.message) goto invalid;
            }
        } else if (argc==3) {
            if (!strcmp(argv[2],"ours")) q.slot=CZ_OURS;
            else if (!strcmp(argv[2],"theirs")) q.slot=CZ_THEIRS;
            else if (!strcmp(argv[2],"undo")) q.slot=CZ_UNDO;
            else if (!strcmp(argv[2],"--continue")) q.slot=CZ_CONTINUE;
            else if (!strcmp(argv[2],"--abort")) q.slot=CZ_ABORT;
            else goto usage;
        } else if (argc!=2) goto usage;
    } else if (!strcmp(argv[1],"stash")) {
        if (stash_args(&q,argc,argv)) goto usage;
        if (q.op==CZGIT_STASH_DROP) goto write;
        if (q.op==CZGIT_STASH_LIST || q.op==CZGIT_STASH_SHOW) {
            do {
                if (czgit_read(&q,out)) goto error;
                if (*out->text) cz_tty_printf(tty,"%s\n",out->text);
                if (q.op==CZGIT_STASH_SHOW) {
                    q.offset+=5;
                    strcpy(q.other,out->stash_id);
                } else q.slot++;
            } while (out->more);
            goto success;
        }
    } else if (argc==3 && !strcmp(argv[1],"revert")) q.op=CZGIT_REVERT;
    else if (argc==3 && !strcmp(argv[1],"cherry-pick")) q.op=CZGIT_PICK;
    else if (!strcmp(argv[1],"status")) {
        q.op=CZGIT_STATUS;
        if (argc==3 && !strcmp(argv[2],"--porcelain=v2")) q.slot=CZ_V2;
        else if (argc!=2 && (argc!=3 || (strcmp(argv[2],"--short") && strcmp(argv[2],"--porcelain")))) goto usage;
    } else if (!strcmp(argv[1],"ls-files") && argc==2) q.op=CZGIT_LS;
    else if (!strcmp(argv[1],"diff")) {
        q.op=CZGIT_PENDING;
        int i=2;
        for (;i<argc && argv[i][0]=='-';i++) {
            if (!q.slot && !strcmp(argv[i],"--stat")) q.slot=CZ_STAT;
            else if (!q.slot && !strcmp(argv[i],"--name-only")) q.slot=CZ_NAMES;
            else if (q.op==CZGIT_PENDING && (!strcmp(argv[i],"--cached") || !strcmp(argv[i],"--staged"))) q.op=CZGIT_CACHED;
            else goto usage;
        }
        if (i<argc) {
            if (argc-i!=2 || q.op!=CZGIT_PENDING) goto usage;
            if (q.slot && !extended) goto incompatible;
            if (q.slot && !h->writable) goto usage;
            q.op=CZGIT_DIFF;
            if (strcmp(argv[i],"HEAD") && strncmp(argv[i],"HEAD~",5) &&
                strcmp(argv[i+1],"HEAD") && strncmp(argv[i+1],"HEAD~",5)) {
                if (resolve(q.repo,h,argv[i],q.oid) || resolve(q.repo,h,argv[i+1],q.other)) goto unknown;
                goto pages;
            }
            files=i;
        }
    } else if (!strcmp(argv[1],"rev-parse")) q.op=CZGIT_LOOKUP;
    else if (!strcmp(argv[1],"commit") && argc>=3 && !strcmp(argv[2],"--amend")) {
        q.op=CZGIT_RECORD;
        if (argc==4 && !strcmp(argv[3],"--no-edit")) q.slot=CZ_KEEP_MSG;
        else if (argc>=5 && !strcmp(argv[3],"-m")) q.slot=CZ_AMEND;
        else goto usage;
    }
    else if (!strcmp(argv[1],"add") && argc>=3) { q.op=CZGIT_STAGE; files=2; }
    else if (!strcmp(argv[1],"restore") && argc>=4 && !strcmp(argv[2],"--staged")) {
        q.op=CZGIT_UNSTAGE;
        files=3;
    } else if (!strcmp(argv[1],"commit") && argc>=4 && !strcmp(argv[2],"-m")) q.op=CZGIT_RECORD;
    else if (argc==3 && !strcmp(argv[1],"merge")) q.op=CZGIT_MERGE;
    else if (!strcmp(argv[1],"merge") && argc==4 && !strcmp(argv[2],"--ff-only")) q.op=CZGIT_FF;
    if (!extended && q.slot<0) goto incompatible;
    if (q.op!=CZGIT_HISTORY) {
        const czgit_tip_t *t=NULL;
        if (!strncmp(cwd,CZGIT_ROOT,strlen(CZGIT_ROOT))) {
            const char *dir=cwd+strlen(CZGIT_ROOT);
            size_t len=strcspn(dir,"/");
            for (int i=0;len && i<h->branches;i++)
                if (strlen(h->tips[i].tree)==len && !strncmp(dir,h->tips[i].tree,len)) t=&h->tips[i];
        }
        if (!t) { cz_tty_puts(tty,"Run inside a czgit worktree\n"); goto done; }
        strcpy(q.branch,t->name);
        strcpy(q.oid,h->items[t->rev].oid);
        if (q.op==CZGIT_LOOKUP) {
            if (argc==3 && !strcmp(argv[2],"--show-toplevel")) cz_tty_printf(tty,CZGIT_ROOT "%s\n",t->tree);
            else if (argc==3 && !strcmp(argv[2],"--is-inside-work-tree")) cz_tty_puts(tty,"true\n");
            else if (argc==4 && !strcmp(argv[2],"--abbrev-ref") && !strcmp(argv[3],"HEAD"))
                cz_tty_printf(tty,"%s\n",t->name);
            else {
                bool brief=argc==4 && !strcmp(argv[2],"--short");
                if (argc!=3 && !brief && !(argc==4 && !strcmp(argv[2],"--verify"))) goto usage;
                if (rebase_ref(q.repo,h,q.oid,argv[argc-1],q.other)) goto unknown;
                cz_tty_printf(tty,brief ? "%.10s\n" : "%s\n",q.other);
            }
            goto success;
        }
        if (q.op==CZGIT_DIFF) {
            if (rebase_ref(q.repo,h,q.oid,argv[files+1],q.other) ||
                rebase_ref(q.repo,h,h->items[t->rev].oid,argv[files],q.oid)) goto unknown;
            goto pages;
        }
        if (q.op>=CZGIT_REVERT) {
            if (q.op==CZGIT_REBASE) {
                if (rebase_ref(q.repo,h,q.oid,onto ? onto : upstream,q.other) ||
                    (onto && rebase_ref(q.repo,h,q.oid,upstream,q.message))) goto unknown;
            } else if (q.op==CZGIT_REVERT || q.op==CZGIT_PICK || q.op==CZGIT_MERGE) {
                if (!strcmp(argv[2],"HEAD")) strcpy(q.other,q.oid);
                else if (resolve(q.repo,h,argv[2],q.other)) goto unknown;
            }
            strcpy(q.path,t->tree);
            goto write;
        }
        if (q.op==CZGIT_FF) {
            if (resolve(q.repo,h,argv[3],q.other)) goto unknown;
            strcpy(q.path,t->tree);
            goto write;
        }
        strcpy(q.other,t->tree);
        if (q.op==CZGIT_RECORD) {
            int start=q.slot ? 4 : 3;
            for (int i=start;i<argc;i++) {
                if (i>start && strlcat(q.message," ",sizeof q.message)>=sizeof q.message) goto invalid;
                if (strlcat(q.message,argv[i],sizeof q.message)>=sizeof q.message) goto invalid;
            }
            goto write;
        }
        if (files) {
            for (int i=files;i<argc;i++) {
                char path[sizeof q.path];
                if (cz_shell_path(tty,argv[i],path,sizeof path)<0 || strchr(path,'\n') ||
                    (i>files && strlcat(q.path,"\n",sizeof q.path)>=sizeof q.path) ||
                    strlcat(q.path,path,sizeof q.path)>=sizeof q.path) goto invalid;
            }
            goto write;
        }
        goto pages;
    }
    if (argc>=2 && !strcmp(argv[1],"worktree")) {
        if (argc==2 || (argc==3 && !strcmp(argv[2],"list"))) {
            for (int i=0;i<h->branches;i++) {
                const czgit_tip_t *t=&h->tips[i];
                if (*t->tree) cz_tty_printf(tty,CZGIT_ROOT "%s %s %.10s\n",t->tree,t->name,h->items[t->rev].oid);
            }
            goto success;
        }
        if (argc==5 && !strcmp(argv[2],"add")) q.op=CZGIT_ADD_TREE;
        else if (argc==4 && !strcmp(argv[2],"remove")) q.op=CZGIT_DROP_TREE;
        else goto usage;
        if (strlcpy(q.path,argv[3],sizeof q.path)>=sizeof q.path) goto invalid;
        if (q.op==CZGIT_DROP_TREE) goto write;
    } else if ((argc==3 || argc==4) && (!strcmp(argv[1],"checkout") || !strcmp(argv[1],"switch"))) {
        q.op=CZGIT_CHECKOUT;
        if (argc==3 && cwd!=shifted && !strncmp(cwd,CZGIT_ROOT,strlen(CZGIT_ROOT))) {
            const char *name=cwd+strlen(CZGIT_ROOT);
            size_t n=strcspn(name,"/");
            if (!n || n>=sizeof q.path) goto invalid;
            memcpy(q.path,name,n);
        } else if (strlcpy(q.path,argc==4 ? argv[3] : *q.repo ? q.repo : "work",sizeof q.path)>=sizeof q.path) goto invalid;
    }
    if (q.op==CZGIT_CHECKOUT || q.op==CZGIT_ADD_TREE) {
        const char *name=q.op==CZGIT_CHECKOUT ? argv[2] : argv[4];
        if (resolve(q.repo,h,name,q.oid)) goto unknown;
        if (strlcpy(q.branch,name,sizeof q.branch)>=sizeof q.branch) goto invalid;
        goto write;
    }
    if (argc==2 && !strcmp(argv[1],"branch")) {
        for (int i=0;i<h->branches;i++)
            cz_tty_printf(tty,"%s %.10s\n",h->tips[i].name,h->items[h->tips[i].rev].oid);
        goto success;
    }
    if (!strcmp(argv[1],"filter-repo")) {
        q.op=CZGIT_PREVIEW;
        bool invert=false;
        for (int i=2;i<argc;i++) {
            if (!strcmp(argv[i],"--invert-paths")) invert=true;
            else if (!strcmp(argv[i],"--force")) q.op=CZGIT_FILTER;
            else if (!strcmp(argv[i],"--dry-run")) {
                if (q.offset) goto usage;
                q.offset=1;
            } else if (!strcmp(argv[i],"--path") && i+1<argc && !*q.path) {
                if (strlcpy(q.path,argv[++i],sizeof q.path)>=sizeof q.path) goto invalid;
            } else goto usage;
        }
        if (!invert || !*q.path || (q.offset && q.op==CZGIT_FILTER)) goto usage;
        q.offset=0;
        goto write;
    }
    if (!strcmp(argv[1],"branch") && ((argc==5 && !strcmp(argv[2],"-m")) ||
        (argc==4 && (!strcmp(argv[2],"-d") || !strcmp(argv[2],"-D"))))) {
        q.op=argc==5 ? CZGIT_RENAME : !strcmp(argv[2],"-D") ? CZGIT_FORCE_DELETE : CZGIT_DELETE;
        if (strlcpy(q.branch,argv[3],sizeof q.branch)>=sizeof q.branch ||
            (argc==5 && strlcpy(q.path,argv[4],sizeof q.branch)>=sizeof q.branch)) goto invalid;
        if (resolve(q.repo,h,q.branch,q.oid)) goto unknown;
        goto write;
    }
    if (argc==4 && !strcmp(argv[1],"branch")) {
        if (resolve(q.repo,h,argv[3],q.oid)) goto unknown;
        if (strlcpy(q.branch,argv[2],sizeof q.branch)>=sizeof q.branch) goto invalid;
        q.op=CZGIT_BRANCH;
        goto write;
    }
    if (argc>=5 && (!strcmp(argv[1],"commit") || !strcmp(argv[1],"rm"))) {
        q.op=!strcmp(argv[1],"commit") ? CZGIT_COMMIT : CZGIT_REMOVE;
        if (resolve(q.repo,h,argv[2],q.oid)) goto unknown;
        if (strlcpy(q.branch,argv[2],sizeof q.branch)>=sizeof q.branch ||
            cz_shell_path(tty,argv[3],q.path,sizeof q.path)<0) goto invalid;
        for (int i=4;i<argc;i++) {
            if (i>4 && strlcat(q.message," ",sizeof q.message)>=sizeof q.message) goto invalid;
            if (strlcat(q.message,argv[i],sizeof q.message)>=sizeof q.message) goto invalid;
        }
        goto write;
    }
    if (argc == 2 && !strcmp(argv[1], "log")) {
        int total=h->total;
        q.op=CZGIT_WALK;
        strcpy(q.oid,h->newest);
        do {
            if (czgit_read(&q,out)) goto error;
            if (h->total!=total) {
                cz_tty_puts(tty,"History changed during log\n");
                goto done;
            }
            for (int i=0;i<h->count;i++)
                cz_tty_printf(tty,"%.10s %s %s\n",h->items[i].oid,h->items[i].stamp,h->items[i].title);
            q.offset+=h->count;
        } while (q.offset<h->total);
    } else {
        if (argc == 3 && !strcmp(argv[1], "show")) q.op = CZGIT_MESSAGE;
        else if (argc == 3 && !strcmp(argv[1], "checks")) q.op = CZGIT_CHECKS;
        else if (argc == 4 && !strcmp(argv[1], "diff")) q.op = CZGIT_DIFF;
        else {
usage:
            cz_tty_puts(tty,"czgit: unsupported option or invalid arguments. Usage:\n");
            syntax(tty,cmd,verb);
            goto done;
        }
        if (resolve(q.repo,h, argv[2], q.oid) || (argc == 4 && resolve(q.repo,h, argv[3], q.other))) {
            goto unknown;
        }
        if (argc == 4 && !strcmp(q.oid, q.other)) goto success;
pages:
        do {
            if (czgit_read(&q, out)) goto error;
            cz_tty_puts(tty, out->text);
            q.offset += strlen(out->text);
        } while (out->more);
        if ((q.op==CZGIT_DIFF && !q.slot) || q.op==CZGIT_MESSAGE || q.op==CZGIT_CHECKS) cz_tty_puts(tty, "\n");
    }
    goto success;
incompatible:
    cz_tty_puts(tty,"Update czgitfs for this option\n");
    goto done;
unknown:
    cz_tty_puts(tty,"unknown or ambiguous ref\n");
    if (q.op==CZGIT_CHECKOUT)
        cz_tty_printf(tty,"A branch of the server: %s fetch origin NAME, then %s branch NAME origin/NAME\n",cmd,cmd);
    goto done;
invalid:
    cz_tty_puts(tty,"invalid path or argument too long\n");
    goto done;
write:
    if (czgit_read(&q,out)) goto error;
    if (q.op==CZGIT_COMMAND && out->more) {
        for (;;) {
            int bytes=strlen(out->text);
            if (!bytes && out->more) goto invalid;
            cz_tty_puts(tty,out->text);
            if (!out->more) break;
            q.offset+=bytes;
            if (czgit_read(&q,out)) goto error;
        }
        goto success;
    }
    if (out->total>0 && (q.op==CZGIT_TODO || q.op==CZGIT_REBASE)) {
        cz_tty_printf(tty,"%s %s\n",q.branch,out->operation);
        for (;;) {
            cz_tty_puts(tty,out->text);
            if (!out->more) break;
            q.op=CZGIT_TODO;
            q.slot=CZ_LIST;
            q.offset=out->first+CZ_TODO_ROWS;
            strcpy(q.other,out->token);
            if (czgit_read(&q,out)) goto error;
        }
        goto success;
    }
    if (out->conflict && !out->ready) cz_tty_printf(tty,"%s > %s  #%d\n",out->operation,q.branch,out->resolved+1);
    if (*out->text) cz_tty_printf(tty,"%s\n",out->text);
success:
    status = 0;
    goto done;
error:
    cz_tty_printf(tty, "czgit: %s\n", out->error);
    if (q.op==CZGIT_COMMAND) syntax(tty,cmd,verb);
done:
    cz_free(out);
    return status;
}
static int git_alias(cz_tty_t *tty, int argc, char **argv)
{
    return command(tty,argc,argv);
}
CZ_SHELL_CMD(git, "alias for czgit", git_alias);
CZ_SHELL_CMD(czgit, "Git repositories in /sd/git, worktrees in " CZGIT_ROOT, command);
#endif
