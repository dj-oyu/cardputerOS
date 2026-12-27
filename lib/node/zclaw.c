#ifdef CZ_ZCLAW
#include <cz/proc.h>
#include <cz/kernel.h>
#define AGENT "/sd/zclaw/agent.mjs"
static int agent_task;
static bool agent_finished;
#include <cz/mem.h>
#include <cz/esbuild.h>
#include <cz/services.h>
#include <cz/speak.h>
#include <cz/tgl.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/vfs.h>
#include <cz/zclaw.h>
#include <cz/czgit_ui.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include "view.h"
#include "sora_session.h"

/* Only one request owns prompt and result. No UI objects or JS references
 * cross VM lifetimes. The process outlives Tab/HOME, never steals focus. */
extern int cz_sora_run(cz_tty_t *, int, char **);
static cz_sora_state_t sora;

/* Bounded display summaries only. Never copy source, stdout or a raw tool
 * request into the launcher. No filesystem access from the animation loop. */
static u64 edit_until;
static void activity_begin(const char *label,bool editing)
{
    cz_sora_activity_t *a=&sora.activity;
    unsigned slot=a->count++%CZ_SORA_LINES;
    strlcpy(a->line[slot],label,sizeof a->line[slot]);
    a->result[slot]=0;
    a->editing=editing;
    a->started=cz_time_ms();
    a->finished=0;
    // A small write can finish between two frames and the next tool can
    // immediately replace the activity. Keep its visual cue independently.
    if (editing) edit_until=a->started+2000;
}

static void activity_end(bool failed)
{
    cz_sora_activity_t *a=&sora.activity;
    if (!a->count || a->finished) return;
    a->result[(a->count-1)%CZ_SORA_LINES]=failed?2:1;
    a->finished=cz_time_ms();
}
static char prompt[sizeof sora.draft], answer[sizeof sora.reply];
static char original[sizeof sora.draft];
static cz_proc_t *owner;
static cz_pid_t owner_pid;
static bool cancelled;
enum request_kind { MESSAGE, PROPOSE_EDIT, REVIEW, ASK, AUTO, SAVE_EDIT, DROP_EDIT };
static enum request_kind request_kind;
static char project[17];
static char reviewed_index[65], reviewed_head[65], reviewed_branch[128];
#ifdef CZ_ZCLAW_LONG_TEST
static char *sample;
#endif
static cz_sem_t decision;
static unsigned ticket;
static char *details;
static bool granted;

/* Only the agent thread waits. The view may be closed and reopened while
 * waiting. A response to an older prompt must never approve the next tool. */
static bool approve_tool(const oxide_arg_t *arg)
{
    if (!cz_sora_enabled() || cz_proc_stopping()) return false;
    if (request_kind==REVIEW || request_kind==AUTO) return true;
    if (request_kind!=ASK) return false;
    if (!arg->len || arg->len>65536 || memchr(arg->data,0,arg->len)) return false;
    details=cz_malloc(arg->len+1);
    if (!details) return false;
    memcpy(details,arg->data,arg->len+1);
    cz_sem_init(&decision,0);
    if (!++ticket) ++ticket;
    granted=false;
    sora.awaiting=true;
    cz_ui_request_redraw();
    u64 until=cz_time_ms()+300000;
    while (sora.awaiting && !cz_proc_stopping() && cz_time_ms()<until)
        cz_sem_wait(&decision,1000);
    sora.awaiting=false;
    cz_free(details);
    details=NULL;
    cz_ui_request_redraw();
    return granted && !cz_proc_stopping() && cz_sora_enabled();
}
/* A proposal lives across chat VM teardown, only for the selected file. */
static struct {
    char *before, *after, *preview;
    size_t size, length;
} edit;

static void discard_edit(void)
{
    cz_free(edit.before);
    cz_free(edit.after);
    cz_free(edit.preview);
    memset(&edit,0,sizeof edit);
}

static bool proposal(int argc,const oxide_arg_t *args)
{
    if (argc!=3 || strncmp(sora.path,"/wt/",4) || request_kind!=PROPOSE_EDIT) return false;
    char **fields[]={&edit.before,&edit.after,&edit.preview};
    discard_edit();
    for (int i=0;i<3;i++) {
        size_t n=args[i].len;
        const char *s=args[i].data;
        if (args[i].kind==OX_STR && n && n<=(i==2?2048:16384) && !memchr(s,0,n))
            *fields[i]=cz_malloc(n+1);
        if (!*fields[i]) { discard_edit(); return false; }
        memcpy(*fields[i],s,n+1);
        if (i==0) edit.size=n;
        if (i==1) edit.length=n;
    }
    return true;
}

const cz_sora_state_t *cz_sora_state(void) { return &sora; }
bool cz_sora_enabled(void) { return cz_setting_get_int("sora.enabled", 1) != 0; }
enum cz_sora_skin cz_sora_skin(void)
{
    int id=cz_setting_get_int("sora.skin",SKIN_SORA);
    return id>=0 && id<SKIN_COUNT ? id : SKIN_SORA;
}
const char *cz_sora_name(enum cz_sora_skin skin)
{
#define SKIN_NAME(id,name) [SKIN_##id]=name,
    static const char *const names[]={CZ_SORA_SKINS(SKIN_NAME)};
#undef SKIN_NAME
    return names[(unsigned)skin<SKIN_COUNT?skin:SKIN_SORA];
}
int cz_sora_fps(void)
{
    return cz_setting_get_int("sora.fps",15)==30 ? 30 : 15;
}
int cz_sora_timeout(void)
{
    return CZ_CLAMP(cz_setting_get_int("sora.timeout",30),10,120);
}

void cz_sora_clear(void)
{
    if (!sora.busy && !chat.flushing) { chat_reset(); discard_edit(); memset(&sora,0,sizeof sora); edit_until=0; }
}

bool cz_sora_from_editor(const char *path)
{
    cz_stat_t st;
    if (!cz_sora_enabled() || cz_stat(CZ_SORA_APP,&st) || sora.busy ||
        strlen(path)>=sizeof sora.path || cz_app_launch("zclaw",NULL)) return false;
    discard_edit();
    strlcpy(sora.path,path,sizeof sora.path);
    return true;
}

void cz_sora_open_file(void)
{
    if (cz_zcode_from_sora(sora.path)) cz_ui_toast("zcodeを開けません", 1200);
}

const char *cz_sora_voice(void)
{
    const char *v = cz_setting_get("sora.voice", "");
    return *v && cz_speak_available() ? v : NULL;
}

bool cz_sora_stop(void)
{
    if (cz_speak_audible()) { cz_speak_stop(); return true; }
    /* Saving or dropping an edit is over in a moment and must not stop halfway. */
    if (!sora.busy || cancelled || request_kind==SAVE_EDIT || request_kind==DROP_EDIT) return false;
    const cz_pid_t pid = owner_pid;
    if (request_kind!=MESSAGE && request_kind!=PROPOSE_EDIT &&
        !cz_ui_confirm("ZClaw","作業を中止しますか？")) return true;
    if (sora.busy && pid && pid==owner_pid) { cancelled=true; cz_proc_kill(pid,CZ_SIGTERM); }
    return true;
}

static bool play_asked;
bool cz_sora_play_asked(void)
{
    const bool r = play_asked;
    play_asked = false;
    return r;
}

/* Sora sees one still picture of a sketch; this is for the user. */
int cz_sora_play(void)
{
    const size_t n = strlen(sora.path);
    if (n < 3 || strcmp(sora.path + n - 2, ".c")) { cz_ui_toast("再生できるスケッチがありません", 1500); return 0; }
    /* One sketch runs at a time, and Sora is trying hers. */
    if (sora.busy) { cz_ui_toast("ZClawの作業が終わったら再生できます", 1500); return 0; }
    char path[sizeof sora.path];
    strlcpy(path, sora.path, sizeof path);
    char *text = NULL;
    size_t len = 0;
    if (cz_read_file(path, &text, &len)) { cz_ui_toast("ファイルを開けません", 1500); return 0; }
    tgl_error_t err = {0};
    node_river_pause();
    const int rc = tgl_preview(path, text, len, &err);
    node_river_resume();
    cz_free(text);
    if (rc == 1) {
        char line[160];
        snprintf(line, sizeof line, "%d: %s", err.line, err.msg);
        cz_ui_toast(line, 3000);
    }
    cz_ui_request_redraw();
    return rc < 0 ? -1 : 0;
}

void cz_sora_review(void)
{
    if (strncmp(sora.path,"/wt/",4)) {
        if (cz_app_launch("czgit",NULL)) cz_ui_toast("czgitを開けません",1200);
        return;
    }
    char path[sizeof sora.path];
    strlcpy(path, sora.path, sizeof path);
    czgit_ui_file(path, NULL, NULL);
    cz_ui_request_redraw();
}

static int quiet(cz_tty_t *t, const void *buf, size_t n) { return (int)n; }
static int empty(cz_tty_t *t, void *buf, size_t n, int ms)
{
    if (ms < 0 || cz_proc_stopping()) return -CZ_ECLOSED;
    if (ms > 0 && cz_proc_sleep_ms((u32)ms)) return -CZ_ECLOSED;
    return 0;
}
static void dims(cz_tty_t *t, int *w, int *h) { *w = 42; *h = 7; }

static char *word(char **p)
{
    while (**p == ' ') ++*p;
    char *s = *p;
    while (**p && **p != ' ') ++*p;
    if (**p) *(*p)++ = 0;
    return s;
}

static int request(void *arg)
{
    strlcpy(original,prompt,sizeof original);
    chat.recorded=false;
    if (request_kind!=MESSAGE || *prompt=='/') cz_sora_flush();
    u64 start=cz_time_ms();
    cz_pm_hold(CZ_PM_HOLD_WAIT);
    bool online=cz_setting_get_int("sora.online",1)!=0;
    sora.provider[0]=sora.model[0]=sora.result[0]=0;
    sora.expression_end=0;
    cz_tty_t tty = {.write=quiet, .read=empty, .get_size=dims};
    int rc = 1;
    owner = cz_proc_self();
    owner_pid = cz_proc_getpid();
    if (request_kind==MESSAGE && *prompt!='/' && cz_sora_voice()) cz_speak_prepare();     /* loads while the server thinks */
    else cz_speak_stop();
    answer[0] = 0;
    bool jsx=!strncmp(prompt,"/jsx ",5), hono=!strncmp(prompt,"/hono ",6);
    bool apply=request_kind==SAVE_EDIT;
    if (!apply) discard_edit();
    bool dev=request_kind==ASK || request_kind==AUTO || request_kind==REVIEW;
    agent_task=0;
    sora.activity=(cz_sora_activity_t){0};
    edit_until=0;
    reviewed_index[0]=0;
    agent_finished=false;
    if (dev) {
        char *args[]={"node",AGENT,project,prompt,request_kind==REVIEW?"review":request_kind==ASK?"ask":"auto",NULL};
        cz_stat_t st;
        if (!online) strlcpy(answer,"外部通信がオフです。",sizeof answer);
        else if (cz_stat("/sd/zclaw/inference.json",&st))
            strlcpy(answer,"推論サーバーが未設定だよ。設定の「ホームとZClaw」→「推論サーバー」で、接続先を教えてね。",sizeof answer);
        else rc=cz_sora_run(&tty,5,args);
        if (!agent_finished) {
            rc=1;
            if (!*answer) strlcpy(answer,"開発処理が中断されました。",sizeof answer);
            if (agent_task) cz_sora_event(agent_task,4,"中断",answer,"","","",0,true);
        }
    } else if (apply) {
        if (!edit.before) strlcpy(answer,"修正案がありません。",sizeof answer);
        else {
            rc=cz_replace_unchanged(sora.path,edit.before,edit.size,edit.after,edit.length);
            strlcpy(answer,!rc?"保存したよ。Ctrl+Oで確認してね。":
                    rc==-CZ_EAGAIN?"元の内容が変わったので中止しました。":"保存できませんでした。",sizeof answer);
        }
        discard_edit();
    } else if (request_kind==DROP_EDIT) {
        rc=0;
        strlcpy(answer,"修正案を破棄しました。",sizeof answer);
    } else if (request_kind==MESSAGE && (jsx || hono || !strncmp(prompt, "/make ", 6))) {
        char *goal = prompt + (jsx?5:6);
        char *tree = word(&goal);
        char *name = word(&goal);
        goal += strspn(goal, " ");
        char *args[] = {"node", "/sd/zclaw/make.mjs", tree, name,
                        jsx?"--jsx":hono?"--hono":goal, jsx||hono?goal:NULL, NULL};
        if (!online && strcmp(goal,"--demo") && strcmp(goal,"--motion") && strcmp(goal,"--studio")) {
            strlcpy(answer,"外部通信がオフです。",sizeof answer);
        } else if (*tree && *name && *goal) {
            rc = cz_sora_run(&tty, jsx||hono?6:5, args);
            if (!rc) {
                snprintf(sora.path, sizeof sora.path, "/wt/%.16s/%.16s.js%s", tree, name,jsx?"x":"");
                snprintf(answer, sizeof answer, "%s.js%s を作ったよ！", name,jsx?"x":"");
            } else strlcpy(answer, "生成失敗。作業名と接続を確認してね。", sizeof answer);
        } else strlcpy(answer, "/make 作業名 アプリ名 指示", sizeof answer);
    } else {
        char timeout[8];
        snprintf(timeout,sizeof timeout,"%d",online?cz_sora_timeout():0);
        char *args[] = {"node", CZ_SORA_CHAT, prompt, timeout,
                        request_kind==PROPOSE_EDIT?"propose":NULL, NULL};
#ifdef CZ_ZCLAW_LONG_TEST
        if (sample && !strcmp(prompt,"@longchat")) { args[2]=sample; args[3]="300"; }
#endif
        rc = cz_sora_run(&tty, args[4]?5:4, args);
    }
    cz_tty_release(&tty);
    chat_cancel();
    owner = NULL;
    owner_pid = 0;
    if (cancelled) {
        rc=1;
        strlcpy(answer,"取り消したよ",sizeof answer);
        strlcpy(sora.result,"取消",sizeof sora.result);
    }
    strlcpy(sora.reply, *answer ? answer : "応答なし。SDを確認してね。", sizeof sora.reply);
    if (!*sora.result) strlcpy(sora.result,rc?"失敗":"完了",sizeof sora.result);
    if (!sora.expression_end && (rc || jsx || hono || !strncmp(prompt,"/make",5))) {
        strlcpy(sora.expression,rc?"worry":"happy",sizeof sora.expression);
        sora.expression_end=cz_time_ms()+3000;
    }
    sora.elapsed_ms=cz_time_ms()-start;
    if (!agent_task && !chat.recorded) {
        cz_sora_flush();
        cz_sora_record(original,rc!=0);
    }
    if (dev) cz_printk("zclaw agent DONE task=%d result=%s\n",agent_task,sora.result);
    activity_end(true); /* interrupted in the middle of a tool */
    cz_pm_release(CZ_PM_HOLD_WAIT);
    sora.busy = false;
    CZ_LOGI("zclaw","request finished in %lu ms",(unsigned long)sora.elapsed_ms);
    const char *voice=cz_sora_voice();
    if (voice && *answer && !cancelled && cz_sora_enabled()) cz_speak(sora.reply,voice);
    else cz_speak_stop();
    const cz_app_t *fg = cz_ui_foreground();
    sora.unread = true;
    if (fg && !strcmp(fg->id, "launcher")) cz_ui_request_tick();
    return rc;
}

static void read_label(oxide_arg_t arg,char *out,size_t cap)
{
    if (arg.kind==OX_STR && arg.len<cap && strcspn(arg.data,"\r\n\t")==arg.len)
        strlcpy(out,arg.data,cap);
}

static bool start_request(const char *text, enum request_kind kind)
{
    if (sora.busy || chat.flushing || !cz_sora_enabled()) return false;
    strlcpy(prompt,text,sizeof prompt);
    request_kind=kind;
    sora.speaker=cz_sora_skin();
    cz_proc_spec_t spec = {.name="zclaw", .main=request, .prio=CZ_PRIO_NORMAL,
                           .stack_size=3u<<20, .flags=CZ_PROC_F_AUTOREAP};
    if (cz_proc_spawn(&spec) <= 0) {
        strlcpy(sora.reply,"起動できません",sizeof sora.reply);
        return false;
    }
    sora.busy=true;
    cancelled=false;
    sora.draft[0]=sora.live[0]=0;
    return true;
}

bool cz_sora_ask(const char *tree, const char *text)
{
    cz_stat_t st;
    if (!*text || strlen(text) >= sizeof prompt || cz_stat(CZ_SORA_APP, &st) || !cz_sora_enabled() || sora.busy) return false;
    if (tree) {
        char dir[32];
        if (!*tree || strlen(tree) >= sizeof project ||
            strspn(tree, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(tree)) return false;
        snprintf(dir, sizeof dir, "/wt/%s", tree);
        if (cz_stat(dir, &st) || !st.is_dir) return false;
        strlcpy(project, tree, sizeof project);
        discard_edit();
        snprintf(sora.path, sizeof sora.path, "/wt/%s/", tree);        /* Sora.js takes the worktree from here */
    }
    return start_request(text, tree ? AUTO : MESSAGE) && !cz_app_launch("zclaw", NULL);
}

static void exchange(int argc,const oxide_arg_t *args,oxide_result_t *out)
{
    if (argc && args[0].kind==OX_BOOL) {
        if (!args[0].value) out->text=sora.path;
        else if (argc==2 && owner && owner==cz_proc_self()) {
            if (args[1].kind!=OX_STR || args[1].len>=sizeof sora.live || !strcmp(sora.live,args[1].data)) return;
            strlcpy(sora.live,args[1].data,sizeof sora.live);
            const cz_app_t *fg=cz_ui_foreground();
            if (fg && !strcmp(fg->id,"launcher")) cz_ui_request_tick();
        } else if (argc==1) out->text=sora.busy?sora.live:cz_speak_audible()?"speaking":NULL;
        return;
    }
    if (argc && args[0].kind==OX_NUM) {
        u64 now=cz_time_ms();
        if (now>=sora.expression_end) return;
        static char face[96];
        snprintf(face,sizeof face,"{\"key\":\"%s\",\"seconds\":%u.%03u}",sora.expression,
            (unsigned)((sora.expression_end-now)/1000),(unsigned)((sora.expression_end-now)%1000));
        out->text=face;
        return;
    }
    bool sent=false;
    if (argc && args[0].kind==OX_STR) {
        size_t n=args[0].len;
        const char *s=args[0].data;
        if (owner && owner == cz_proc_self()) {
            if (n < sizeof answer) strlcpy(answer, s, sizeof answer);
            if (argc>=4) {
                read_label(args[1],sora.result,sizeof sora.result);
                read_label(args[2],sora.provider,sizeof sora.provider);
                read_label(args[3],sora.model,sizeof sora.model);
                if (argc==6) {
                    double seconds=args[5].value;
                    read_label(args[4],sora.expression,sizeof sora.expression);
                    if (args[5].kind==OX_NUM && seconds>=0.25 && seconds<=60)
                        sora.expression_end=cz_time_ms()+(u64)(seconds*1000);
                }
            }
        } else if (n < sizeof sora.draft) {
            strlcpy(sora.draft, s, sizeof sora.draft);
            if (argc==2 && n) sent=start_request(s,MESSAGE);
            if (argc==4 && n && !sora.busy && args[2].kind==OX_STR && args[3].kind==OX_STR) {
                const char *mode=args[2].data, *target=args[3].data;
                if (!strcmp(mode,"propose") && !strncmp(target,"/wt/",4) && !strcmp(target,sora.path))
                    sent=start_request(s,PROPOSE_EDIT);
                if ((!strcmp(mode,"ask") || !strcmp(mode,"review") || !strcmp(mode,"auto")) &&
                    args[3].len && args[3].len<sizeof project &&
                    strspn(target,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==args[3].len) {
                    strlcpy(project,target,sizeof project);
                    sent=start_request(s,!strcmp(mode,"review")?REVIEW:!strcmp(mode,"ask")?ASK:AUTO);
                }
            }
        }
        out->kind=OX_BOOL; out->value=sent; return;
    }
    if (cz_proc_self()!=owner) sora.unread = false;
    if (!sora.busy) out->text=sora.reply;
}

#ifdef CZ_ZCLAW_LONG_TEST
#include "../../tests/integration/longchat.inc"
#endif

static void chat_main(void *unused)
{
    cz_stat_t st;
    if (!cz_sora_enabled()) { cz_ui_message("ZClaw", "設定でZClawを有効にしてください"); return; }
    if (cz_stat(CZ_SORA_APP, &st)) { cz_ui_message("ZClaw", "SDにSora.jsがありません"); return; }
    node_view_show(CZ_SORA_APP);
}
/* Retain the original layout preference across firmware upgrades. */
bool cz_zclaw_home(void) { return cz_setting_get_int("home.split",1)!=0; }
static bool chat_listed(void) { return !cz_zclaw_home() && cz_sora_enabled(); }

CZ_APP(zclaw, .title="ZClaw", .main=chat_main, .glyph='Z', .available=chat_listed,
       .flags=CZ_APP_F_FULLSCREEN|CZ_APP_F_TEXT_INPUT);

extern bool oxide_step(const char *, size_t, int, int *);
static const char *git_status(void)
{
    czgit_request_t q;
    czgit_reply_t *out = cz_malloc(sizeof(*out));
    if (!out) return NULL;
    const char *value=NULL;
    if (!czgit_file_status(sora.path, &q, out)) {
        static char status[128];
        snprintf(status, sizeof status, "%s%s",
                 out->text[0]=='S' ? "ステージ済み" : "未ステージ",
                 out->text[1]=='?' ? "・未追跡" : out->text[1]=='-' ? "・作業差分なし" : "・作業差分あり");
        value=status;
    }
    cz_free(out);
    return value;
}

#define RESULT_CAP 32768
#include "sora_git.h"

extern int cz_ts_query(const char *,size_t,char *,size_t,const char *,u32,const char *,const char *);

static const char *agent_tool(const oxide_arg_t *argv,oxide_result_t *out)
{
    const char *op=argv[0].data,*path=argv[1].data,*q=argv[2].data;
    if (request_kind!=ASK && request_kind!=AUTO && request_kind!=REVIEW) return "No active worktree";
    if (request_kind==REVIEW && strcmp(op,"git") && strcmp(op,"check") &&
        strcmp(op,"hover") && strcmp(op,"definition")) return "Read-only worktree";
    char *msg=cz_malloc(RESULT_CAP),*js=NULL;
    int rc=-1;
    u32 pos=(u32)argv[3].value;
    if (!msg) return "Out of memory";
    *msg=0;
    if (op && path && q) {
        if (!strcmp(op,"git")) {
            if (!strcmp(path,project) && argv[1].len==strlen(path) && argv[2].len==strlen(q))
                rc=agent_git(path,q,msg);
            else strlcpy(msg,"git: use the active worktree",RESULT_CAP);
        } else if (!strcmp(op,"probe")) {
            extern int cz_sora_probe(const char *,const char *,char *,size_t);
            rc=cz_sora_probe(path,q,msg,RESULT_CAP);
        } else if (!strcmp(op,"replace")) {
            size_t n=strlen(q);
            if (pos<=n) rc=cz_replace_unchanged(path,q,pos,q+pos,n-pos);
            if (rc) strlcpy(msg,"更新競合または保存エラー",RESULT_CAP);
        }
        else {
            char *source=NULL;
            size_t len=0;
            if (!cz_read_file(path,&source,&len)) {
                if (!strcmp(op,"build")) {
                    cz_tty_t tty={.write=quiet,.read=empty,.get_size=dims};
                    rc=cz_esbuild_preview(&tty,path,source,len,msg,RESULT_CAP,&js);
                    cz_tty_release(&tty);
                } else {
                    rc=cz_ts_query(source,len,msg,RESULT_CAP,op,pos,q,path);
                    if (!strcmp(msg,"\n")) *msg=0;
                }
                cz_free(source);
            }
        }
    }
    if (!rc && js) {cz_free(msg);msg=js;} else cz_free(js);
    out->owned=msg;
    if (rc) return *msg?msg:"tool failed";
    out->text=msg;
    return NULL;
}

const char *sora_bridge(const char *path,bool view,int op,int argc,const oxide_arg_t *args,oxide_result_t *out)
{
    bool own=owner && owner==cz_proc_self() && !view;
    int role=view && path && !strcmp(path,CZ_SORA_APP)?2:
        own && path && !strcmp(path,AGENT)?4:own?3:1;
    if (op==2) {out->kind=OX_NUM;out->value=role;return NULL;}
    if (op==3 && argc==2 && args[0].kind==OX_STR && args[0].len<=192 && args[1].kind==OX_NUM) {
        int result;
        if (!oxide_step(args[0].data,args[0].len,(int)args[1].value,&result)) return "Invalid Oxide action";
        out->kind=OX_NUM;out->value=result;return NULL;
    }
    if (role==1) return "Not a Sora session";
    if (op==19 && role==2 && !argc) {out->kind=OX_NUM;out->value=cz_sora_fps();return NULL;}
    if (op==20 && role==2 && !argc) {
        out->kind=OX_BOOL;
        out->value=(sora.activity.editing && !sora.activity.finished) || cz_time_ms()<edit_until;
        return NULL;
    }
    if (op==22 && role==2 && !argc) {
        out->kind=OX_BOOL;
#ifdef CZ_RIG_JS
        out->kind=OX_NUM;
        out->value=2;
#elif defined(CZ_RIG_AUTO)
        out->value=1;
#else
        out->value=0;
#endif
        return NULL;
    }
    if (op==14 && role==3 && path && !strcmp(path,CZ_SORA_CHAT) && request_kind==MESSAGE)
        return chat_bridge(argc,args,out);
    if (op==15 && role==2 && !argc) {
        out->kind=OX_BOOL;
        if (!sora.busy && !chat.flushing && cz_sora_flush()) { chat_reset(); out->value=1; }
        return NULL;
    }
    if (op==18 && role==2 && !argc) {
        play_asked=true;                    /* the preview belongs to the UI thread */
        cz_ui_request_tick();
        return NULL;
    }
    if (op==13) {
        if (role==4 && argc==1 && args[0].kind==OX_STR) {
            out->kind=OX_BOOL;
            out->value=approve_tool(args);
        } else if (role==2 && !argc) {
            out->kind=OX_NUM;
            out->value=sora.awaiting?(double)ticket:!sora.busy?0:request_kind==REVIEW?-1:request_kind==ASK?-2:request_kind==AUTO?-3:0;
        } else if (role==2 && argc && args[0].kind==OX_NUM && sora.awaiting && args[0].value==ticket) {
            if (argc==1) out->text=details;
            else if (argc==2 && args[1].kind==OX_BOOL) {
                granted=args[1].value!=0;
                sora.awaiting=false;
                cz_sem_post(&decision);
                out->kind=OX_BOOL;
                out->value=1;
            }
        }
        return NULL;
    }
    if (op==4) {exchange(argc,args,out);return NULL;}
    if (op==5) {
        if (own) {out->kind=OX_BOOL;out->value=proposal(argc,args);}
        else if (role==2 && argc==1 && args[0].kind==OX_BOOL) {
            bool save=args[0].value!=0;
            out->kind=OX_BOOL;
            out->value=edit.before && start_request(save?"修正案を保存":"修正案を破棄",
                                                     save?SAVE_EDIT:DROP_EDIT);
        }
        else if (!sora.busy) out->text=edit.preview;
        return NULL;
    }
    if (op==6) {out->text=sora.draft;return NULL;}
    if (op==8) {out->kind=OX_BOOL;out->value=cz_setting_get_int("sora.motion",1)!=0;return NULL;}
    if (op==25 && !argc) {out->text=cz_sora_name(own?sora.speaker:cz_sora_skin());return NULL;}
    if (op==21 && (role==2 || role==4) && !argc) {out->kind=OX_NUM;out->value=own?sora.speaker:cz_sora_skin();return NULL;}
    if (op==17 && role==2 && !argc) {
        /* Match Home, including the legacy setting, independently of VM TZ. */
        int offset=cz_setting_get_int("time.tz_offset_min",cz_setting_get_int("time.tz_min",0));
        out->kind=OX_NUM; out->value=CZ_CLAMP(offset,-720,840);
        return NULL;
    }
    if (op==9 && own) {out->text=git_status();return NULL;}
    if (role!=4) return "Not the development agent";
    if (op==11 && argc==2 && args[0].kind==OX_STR && args[1].kind==OX_BOOL) {
        activity_begin(args[0].data,args[1].value!=0);
        return NULL;
    }
    if (op==10 && argc==4 && args[0].kind==OX_STR && args[1].kind==OX_STR &&
        args[2].kind==OX_STR && args[3].kind==OX_NUM) return agent_tool(args,out);
    if (op!=11 || argc!=8) return "Invalid tool arguments";
    int kind=(int)args[0].value,tokens=(int)args[6].value,id;
    const char *s[5];
    for (int i=0;i<5;i++) {
        if (args[i+1].kind!=OX_STR) return "Invalid log record";
        s[i]=args[i+1].data;
    }
    bool finish=args[7].value!=0;
    if (kind==2 || kind==4 || kind==5) activity_end(kind==4);
    id=cz_sora_event(agent_task,kind,s[0],s[1],s[2],s[3],s[4],tokens,finish);
    if (id>=0) {
        agent_task=id;
        agent_finished=finish;
        if (kind==3) strlcpy(sora.path,s[2],sizeof sora.path);
    }
    cz_printk("zclaw task=%d kind=%d %s tokens=%d\n",id,kind,s[0],tokens);
    if (id<0) return "history write failed";
    out->kind=OX_NUM;out->value=id;
    return NULL;
}
#endif
