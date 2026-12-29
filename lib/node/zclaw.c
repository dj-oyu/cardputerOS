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
#include <cz/web.h>
#include <cz/zclaw.h>
#include <cz/czgit_ui.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include "view.h"
static unsigned page_question(const char *message);
#include "zclaw_session.h"

/* Only one request owns prompt and result. No UI objects or JS references
 * cross VM lifetimes. The process outlives Tab/HOME, never steals focus. */
extern int cz_zclaw_run(cz_tty_t *, int, char **);
static cz_zclaw_state_t zclaw;

/* Bounded display summaries only. Never copy source, stdout or a raw tool
 * request into the launcher. No filesystem access from the animation loop. */
static u64 edit_until;
static void activity_begin(const char *label,bool editing)
{
    cz_zclaw_activity_t *a=&zclaw.activity;
    unsigned slot=a->count++%CZ_ZCLAW_LINES;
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
    cz_zclaw_activity_t *a=&zclaw.activity;
    if (!a->count || a->finished) return;
    a->result[(a->count-1)%CZ_ZCLAW_LINES]=failed?2:1;
    a->finished=cz_time_ms();
}
static char prompt[sizeof zclaw.draft], answer[sizeof zclaw.reply];
static char original[sizeof zclaw.draft];
static cz_proc_t *owner;
static cz_pid_t owner_pid;
static bool cancelled, reply_failed;
enum request_kind { MESSAGE, PROPOSE_EDIT, REVIEW, ASK, AUTO, SAVE_EDIT, DROP_EDIT };
static enum request_kind request_kind;
static char project[17];
static char reviewed_index[65], reviewed_head[65], reviewed_branch[128];
#ifdef CZ_ZCLAW_LONG_TEST
static char *sample;
#endif
static char *page;                  /* of the request: cz_zclaw_ask_page() */
static cz_sem_t decision;
static unsigned ticket;
/* External shell submissions can reuse the same mounted chat VM. */
static unsigned external_request;
static char *details;
static bool granted;

/* Only the agent thread waits. The view may be closed and reopened while
 * waiting. A response to an older prompt must never approve the next tool. */
static bool approve_tool(const oxide_arg_t *arg,bool always)
{
    if (!cz_zclaw_enabled() || cz_proc_stopping()) return false;
    if (request_kind!=REVIEW && request_kind!=AUTO && request_kind!=ASK) return false;
    if (request_kind!=ASK && !always) return true;
    if (!arg->len || arg->len>65536 || memchr(arg->data,0,arg->len)) return false;
    details=cz_malloc(arg->len+1);
    if (!details) return false;
    memcpy(details,arg->data,arg->len+1);
    cz_sem_init(&decision,0);
    if (!++ticket) ++ticket;
    granted=false;
    node_chat_picture(NULL,0);
    zclaw.awaiting=true;
    cz_ui_request_redraw();
    u64 until=cz_time_ms()+300000;
    while (zclaw.awaiting && !cz_proc_stopping() && cz_time_ms()<until)
        cz_sem_wait(&decision,1000);
    zclaw.awaiting=false;
    cz_free(details);
    details=NULL;
    cz_ui_request_redraw();
    return granted && !cz_proc_stopping() && cz_zclaw_enabled();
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
    if (argc!=3 || strncmp(zclaw.path,"/wt/",4) || request_kind!=PROPOSE_EDIT) return false;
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

const cz_zclaw_state_t *cz_zclaw_state(void) { return &zclaw; }
bool cz_zclaw_enabled(void) { return cz_setting_get_int("zclaw.enabled", 1) != 0; }
enum cz_zclaw_skin cz_zclaw_skin(void)
{
    int id=cz_setting_get_int("zclaw.skin",SKIN_SORA);
    return id>=0 && id<SKIN_COUNT ? id : SKIN_SORA;
}
const char *cz_zclaw_name(enum cz_zclaw_skin skin)
{
#define SKIN_NAME(id,slug,name) [SKIN_##id]=name,
    static const char *const names[]={CZ_ZCLAW_SKINS(SKIN_NAME)};
#undef SKIN_NAME
    return names[(unsigned)skin<SKIN_COUNT?skin:SKIN_SORA];
}
const char *cz_zclaw_entry(void)
{
#define SKIN_ENTRY(id,slug,name) [SKIN_##id]="/sd/zclaw/ui/" #slug ".js",
    static const char *const paths[]={CZ_ZCLAW_SKINS(SKIN_ENTRY)};
#undef SKIN_ENTRY
    return paths[cz_zclaw_skin()];
}
int cz_zclaw_fps(void)
{
    return cz_setting_get_int("zclaw.fps",15)==30 ? 30 : 15;
}
int cz_zclaw_timeout(void)
{
    return CZ_CLAMP(cz_setting_get_int("zclaw.timeout",30),10,120);
}

void cz_zclaw_clear(void)
{
    if (!zclaw.busy && !chat.flushing) { chat_reset(); discard_edit(); memset(&zclaw,0,sizeof zclaw); edit_until=0; }
}

bool cz_zclaw_from_editor(const char *path)
{
    cz_stat_t st;
    if (!cz_zclaw_enabled() || cz_stat(cz_zclaw_entry(),&st) || zclaw.busy ||
        strlen(path)>=sizeof zclaw.path || cz_app_launch("zclaw",NULL)) return false;
    discard_edit();
    strlcpy(zclaw.path,path,sizeof zclaw.path);
    return true;
}

void cz_zclaw_open_file(void)
{
    const size_t len=strlen(zclaw.path);
    if (len && zclaw.path[len-1]=='/') { cz_ui_toast("ファイルを選んでください",1200); return; }
    if (cz_zcode_from_zclaw(zclaw.path)) cz_ui_toast("zcodeを開けません", 1200);
}

const char *cz_zclaw_voice(void)
{
    const char *v = cz_setting_get("zclaw.voice", "");
    return *v && cz_speak_available() ? v : NULL;
}

bool cz_zclaw_stop(void)
{
    if (cz_speak_audible()) { cz_speak_stop(); return true; }
    /* Saving or dropping an edit is over in a moment and must not stop halfway. */
    if (!zclaw.busy || cancelled || request_kind==SAVE_EDIT || request_kind==DROP_EDIT) return false;
    const cz_pid_t pid = owner_pid;
    if (request_kind!=MESSAGE && request_kind!=PROPOSE_EDIT &&
        !cz_ui_confirm("ZClaw","作業を中止しますか？")) return true;
    if (zclaw.busy && pid && pid==owner_pid) { cancelled=true; cz_proc_kill(pid,CZ_SIGTERM); }
    return true;
}

static bool play_asked;
bool cz_zclaw_play_asked(void)
{
    const bool r = play_asked;
    play_asked = false;
    return r;
}

/* The agent sees one still picture of a sketch; this is for the user. */
int cz_zclaw_play(void)
{
    const size_t n = strlen(zclaw.path);
    if (n < 3 || strcmp(zclaw.path + n - 2, ".c")) { cz_ui_toast("再生できるスケッチがありません", 1500); return 0; }
    /* One sketch runs at a time, and the agent is testing its sketch. */
    if (zclaw.busy) { cz_ui_toast("ZClawの作業が終わったら再生できます", 1500); return 0; }
    char path[sizeof zclaw.path];
    strlcpy(path, zclaw.path, sizeof path);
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

void cz_zclaw_review(void)
{
    if (strncmp(zclaw.path,"/wt/",4)) {
        if (cz_app_launch("czgit",NULL)) cz_ui_toast("czgitを開けません",1200);
        return;
    }
    char path[sizeof zclaw.path];
    strlcpy(path, zclaw.path, sizeof path);
    czgit_ui_file(path, NULL, NULL);
    cz_ui_request_redraw();
}

/* Shared by the split launcher and chat. Modal confirmation, IME and
 * context-dependent Esc / Tab belong to the calling screen. */
enum cz_zclaw_key_result cz_zclaw_shortcut(const cz_key_event_t *key)
{
    const bool press=key->action==CZ_KEY_PRESSED;
    if (key->code==CZ_KEY_F5) {
        if (press && cz_zclaw_play()) return ZCLAW_LEAVE;
    } else if (key->mods & CZ_MOD_CTRL) {
        switch (key->code) {
        case CZ_KEY_H: if (press && cz_zclaw_history()) return ZCLAW_LEAVE; break;
        case CZ_KEY_O: if (press) cz_zclaw_open_file(); break;
        case CZ_KEY_K: if (press) cz_zclaw_review(); break;
        default: return ZCLAW_UNHANDLED;
        }
    } else return ZCLAW_UNHANDLED;
    if (press) cz_ui_request_redraw();
    return ZCLAW_HANDLED;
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
    if (request_kind!=MESSAGE || *prompt=='/') cz_zclaw_flush();
    u64 start=cz_time_ms();
    cz_pm_hold(CZ_PM_HOLD_WAIT);
    bool online=cz_setting_get_int("zclaw.online",1)!=0;
    zclaw.provider[0]=zclaw.model[0]=zclaw.result[0]=0;
    zclaw.expression_end=0;
    cz_tty_t tty = {.write=quiet, .read=empty, .get_size=dims};
    int rc = 1;
    owner = cz_proc_self();
    owner_pid = cz_proc_getpid();
    if (request_kind==MESSAGE && *prompt!='/' && cz_zclaw_voice()) cz_speak_prepare();     /* loads while the server thinks */
    else cz_speak_stop();
    answer[0] = 0;
    reply_failed=false;
    bool jsx=!strncmp(prompt,"/jsx ",5), hono=!strncmp(prompt,"/hono ",6);
    bool apply=request_kind==SAVE_EDIT;
    if (!apply) discard_edit();
    bool dev=request_kind==ASK || request_kind==AUTO || request_kind==REVIEW;
    agent_task=0;
    zclaw.activity=(cz_zclaw_activity_t){0};
    edit_until=0;
    reviewed_index[0]=0;
    agent_finished=false;
    if (dev) {
        char *args[]={"node",AGENT,project,prompt,request_kind==REVIEW?"review":request_kind==ASK?"ask":"auto",NULL};
        cz_stat_t st;
        if (!online) strlcpy(answer,"外部通信がオフです。",sizeof answer);
        else if (cz_stat("/sd/zclaw/inference.json",&st))
            strlcpy(answer,"推論サーバーが未設定だよ。設定の「ホームとZClaw」→「推論サーバー」で、接続先を教えてね。",sizeof answer);
        else rc=cz_zclaw_run(&tty,5,args);
        if (!agent_finished) {
            rc=1;
            if (!*answer) strlcpy(answer,"開発処理が中断されました。",sizeof answer);
            if (agent_task) cz_zclaw_event(agent_task,4,"中断",answer,"","","",0,true);
        }
    } else if (apply) {
        if (!edit.before) strlcpy(answer,"修正案がありません。",sizeof answer);
        else {
            rc=cz_replace_unchanged(zclaw.path,edit.before,edit.size,edit.after,edit.length);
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
            rc = cz_zclaw_run(&tty, jsx||hono?6:5, args);
            if (!rc) {
                snprintf(zclaw.path, sizeof zclaw.path, "/wt/%.16s/%.16s.js%s", tree, name,jsx?"x":"");
                snprintf(answer, sizeof answer, "%s.js%s を作ったよ！", name,jsx?"x":"");
            } else strlcpy(answer, "生成失敗。作業名と接続を確認してね。", sizeof answer);
        } else strlcpy(answer, "/make 作業名 アプリ名 指示", sizeof answer);
    } else {
        char timeout[8];
        snprintf(timeout,sizeof timeout,"%d",online?cz_zclaw_timeout():0);
        char *args[] = {"node", CZ_ZCLAW_CHAT, prompt, timeout,
                        request_kind==PROPOSE_EDIT?"propose":NULL, NULL};
#ifdef CZ_ZCLAW_LONG_TEST
        if (sample && !strcmp(prompt,"@longchat")) { args[2]=sample; args[3]="300"; }
#endif
        rc = cz_zclaw_run(&tty, args[4]?5:4, args);
    }
    cz_tty_release(&tty);
    chat_cancel();
    cz_free(page);
    page=NULL;
    owner = NULL;
    if (zclaw.verification==3) zclaw.verification=2;
    owner_pid = 0;
    if (cancelled) {
        rc=1;
        strlcpy(answer,"取り消したよ",sizeof answer);
        strlcpy(zclaw.result,"取消",sizeof zclaw.result);
    }
    strlcpy(zclaw.reply, *answer ? answer : "応答なし。SDを確認してね。", sizeof zclaw.reply);
    if (!*zclaw.result) strlcpy(zclaw.result,rc?"失敗":"完了",sizeof zclaw.result);
    if (!zclaw.expression_end && (rc || jsx || hono || !strncmp(prompt,"/make",5))) {
        strlcpy(zclaw.expression,rc?"worry":"happy",sizeof zclaw.expression);
        zclaw.expression_end=cz_time_ms()+3000;
    }
    zclaw.elapsed_ms=cz_time_ms()-start;
    if (!agent_task && !chat.recorded) {
        cz_zclaw_flush();
        cz_zclaw_record(original,rc!=0 || reply_failed);
    }
    if (dev) cz_printk("zclaw agent DONE task=%d result=%s\n",agent_task,zclaw.result);
    activity_end(true); /* interrupted in the middle of a tool */
    cz_pm_release(CZ_PM_HOLD_WAIT);
    zclaw.busy = false;
    CZ_LOGI("zclaw","request finished in %lu ms",(unsigned long)zclaw.elapsed_ms);
    const char *voice=cz_zclaw_voice();
    if (voice && *answer && !cancelled && cz_zclaw_enabled()) cz_speak(zclaw.reply,voice);
    else cz_speak_stop();
    const cz_app_t *fg = cz_ui_foreground();
    zclaw.unread = true;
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
    if (zclaw.busy || chat.flushing || !cz_zclaw_enabled()) return false;
    strlcpy(prompt,text,sizeof prompt);
    zclaw.request_tokens=zclaw.input_tokens=zclaw.output_tokens=0;
    node_chat_picture(NULL,0);
    zclaw.verification=0;
    request_kind=kind;
    zclaw.speaker=cz_zclaw_skin();
    cz_proc_spec_t spec = {.name="zclaw", .main=request, .prio=CZ_PRIO_NORMAL,
                           .stack_size=3u<<20, .flags=CZ_PROC_F_AUTOREAP};
    if (cz_proc_spawn(&spec) <= 0) {
        strlcpy(zclaw.reply,"起動できません",sizeof zclaw.reply);
        return false;
    }
    zclaw.busy=true;
    cancelled=false;
    zclaw.draft[0]=zclaw.live[0]=0;
    return true;
}

static bool select_workspace(const char *tree)
{
    if (zclaw.busy || edit.before) return false;
    if (!*tree) { zclaw.path[0]=0; return true; }
    char dir[32];
    cz_stat_t st;
    if (strlen(tree)>=sizeof project ||
        strspn(tree,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-@")!=strlen(tree)) return false;
    snprintf(dir,sizeof dir,"/wt/%s",tree);
    if (cz_stat(dir,&st) || !st.is_dir || zclaw.busy || edit.before) return false;
    size_t len=strlen(dir);
    if (strncmp(zclaw.path,dir,len) || zclaw.path[len]!='/')
        snprintf(zclaw.path,sizeof zclaw.path,"%s/",dir);
    return true;
}

bool cz_zclaw_ask(const char *tree, const char *text)
{
    cz_stat_t st;
    if (!*text || strlen(text) >= sizeof prompt || cz_stat(cz_zclaw_entry(), &st) || !cz_zclaw_enabled() || zclaw.busy) return false;
    if (tree) {
        char dir[32];
        if (!*tree || strlen(tree) >= sizeof project ||
            strspn(tree, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-@") != strlen(tree)) return false;
        snprintf(dir, sizeof dir, "/wt/%s", tree);
        if (cz_stat(dir, &st) || !st.is_dir) return false;
        strlcpy(project, tree, sizeof project);
        discard_edit();
        snprintf(zclaw.path, sizeof zclaw.path, "/wt/%s/", tree);        /* The chat UI takes the worktree from here */
    }
    if (!start_request(text, tree ? AUTO : MESSAGE)) return false;
    // --say opens a conversation. Subsequent input must not target the last sketch.
    if (!tree) zclaw.path[0]=0;
    ++external_request;
    return !cz_app_launch("zclaw", NULL);
}

/* Of a message with a page behind the question: how long the question is. */
static unsigned page_question(const char *message)
{
    size_t n=strlen(prompt);
    return page && !strncmp(message,prompt,n) ? (unsigned)n : 0;
}

bool cz_zclaw_undecided(void) { return edit.before!=NULL; }

int cz_zclaw_ask_page(const char *question, const char *text, bool open)
{
    cz_stat_t st;
    if (!*question) question="このページを要約して";
    if (strlen(question)>=sizeof prompt || *question=='/' || !*text) return -CZ_EINVAL;
    if (!cz_zclaw_enabled() || !cz_setting_get_int("zclaw.online",1)) return -CZ_EPERM;
    if (cz_stat(cz_zclaw_entry(),&st)) return -CZ_ENOENT;
    if (zclaw.busy || chat.flushing || page || edit.before) return -CZ_EBUSY;
    page=strdup(text);
    if (!page) return -CZ_ENOMEM;
    if (!start_request(question,MESSAGE)) {
        cz_free(page);
        page=NULL;
        return -CZ_ENOMEM;
    }
    zclaw.path[0]=0;
    ++external_request;
    return open ? cz_app_launch("zclaw",NULL) : 0;
}

static void exchange(int argc,const oxide_arg_t *args,oxide_result_t *out)
{
    if (argc && args[0].kind==OX_BOOL) {
        if (!args[0].value) out->text=zclaw.path;
        else if (argc==2 && owner && owner==cz_proc_self()) {
            if (args[1].kind!=OX_STR || args[1].len>=sizeof zclaw.live || !strcmp(zclaw.live,args[1].data)) return;
            strlcpy(zclaw.live,args[1].data,sizeof zclaw.live);
            const cz_app_t *fg=cz_ui_foreground();
            if (fg && !strcmp(fg->id,"launcher")) cz_ui_request_tick();
        } else if (argc==1) out->text=zclaw.busy?zclaw.live:cz_speak_audible()?"speaking":NULL;
        return;
    }
    if (argc && args[0].kind==OX_NUM) {
        u64 now=cz_time_ms();
        if (now>=zclaw.expression_end) return;
        static char face[96];
        snprintf(face,sizeof face,"{\"key\":\"%s\",\"seconds\":%u.%03u}",zclaw.expression,
            (unsigned)((zclaw.expression_end-now)/1000),(unsigned)((zclaw.expression_end-now)%1000));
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
                read_label(args[1],zclaw.result,sizeof zclaw.result);
                read_label(args[2],zclaw.provider,sizeof zclaw.provider);
                read_label(args[3],zclaw.model,sizeof zclaw.model);
                // A handled inference error still returns normally from the VM.
                reply_failed=argc==7 && args[6].kind==OX_BOOL && args[6].value;
                if (argc==6 || argc==7) {
                    double seconds=args[5].value;
                    read_label(args[4],zclaw.expression,sizeof zclaw.expression);
                    if (args[5].kind==OX_NUM && seconds>=0.25 && seconds<=60)
                        zclaw.expression_end=cz_time_ms()+(u64)(seconds*1000);
                }
            }
        } else if (n < sizeof zclaw.draft) {
            strlcpy(zclaw.draft, s, sizeof zclaw.draft);
            if (argc==2 && n) sent=start_request(s,MESSAGE);
            if (argc==4 && n && !zclaw.busy && args[2].kind==OX_STR && args[3].kind==OX_STR) {
                const char *mode=args[2].data, *target=args[3].data;
                if (!strcmp(mode,"propose") && !strncmp(target,"/wt/",4) && !strcmp(target,zclaw.path))
                    sent=start_request(s,PROPOSE_EDIT);
                if ((!strcmp(mode,"ask") || !strcmp(mode,"review") || !strcmp(mode,"auto")) &&
                    args[3].len && args[3].len<sizeof project &&
                    strspn(target,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-@")==args[3].len) {
                    strlcpy(project,target,sizeof project);
                    sent=start_request(s,!strcmp(mode,"review")?REVIEW:!strcmp(mode,"ask")?ASK:AUTO);
                }
            }
        }
        out->kind=OX_BOOL; out->value=sent; return;
    }
    if (cz_proc_self()!=owner) zclaw.unread = false;
    if (!zclaw.busy) out->text=zclaw.reply;
}

#ifdef CZ_ZCLAW_LONG_TEST
#include "../../tests/integration/longchat.inc"
#endif

static void chat_main(void *arg)
{
    cz_stat_t st;
    if (!cz_zclaw_enabled()) { cz_ui_message("ZClaw", "設定でZClawを有効にしてください"); return; }
    const char *entry=cz_zclaw_entry();
    if (cz_stat(entry, &st)) { cz_ui_message("ZClaw", "SDにアバターがありません"); return; }
    // Free conversation from Tour. Preserve work in progress and pending edits.
    if (arg && !strcmp(arg,"talk") && !zclaw.busy && !edit.before) zclaw.path[0]=0;
    node_view_show(entry);
}
/* Retain the original layout preference across firmware upgrades. */
bool cz_zclaw_home(void) { return cz_setting_get_int("home.split",1)!=0; }
static bool chat_listed(void) { return !cz_zclaw_home() && cz_zclaw_enabled(); }

CZ_APP(zclaw, .title="ZClaw", .main=chat_main, .glyph='Z', .available=chat_listed,
       .flags=CZ_APP_F_FULLSCREEN|CZ_APP_F_TEXT_INPUT);

extern bool oxide_step(const char *, size_t, int, int *);
static const char *git_status(void)
{
    czgit_request_t q;
    czgit_reply_t *out = cz_malloc(sizeof(*out));
    if (!out) return NULL;
    const char *value=NULL;
    if (!czgit_file_status(zclaw.path, &q, out)) {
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
#define PAGE_CAP (256u<<10)
#include "zclaw_git.h"
#include "zclaw_tests.h"

extern int cz_ts_query(const char *,size_t,char *,size_t,const char *,u32,const char *,const char *);

static const char *agent_tool(const oxide_arg_t *argv,oxide_result_t *out)
{
    const char *op=argv[0].data,*path=argv[1].data,*q=argv[2].data;
    if (request_kind!=ASK && request_kind!=AUTO && request_kind!=REVIEW) return "No active worktree";
    if (request_kind==REVIEW && strcmp(op,"git") && strcmp(op,"check") &&
        strcmp(op,"hover") && strcmp(op,"definition") && strcmp(op,"web")) return "Read-only worktree";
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
#ifdef CZ_WEB
        } else if (!strcmp(op,"web")) {
            /* No cookies, and of private networks only the host of this address. */
            rc=argv[1].len==strlen(path) ? cz_web_read(path,!strcmp(q,"links"),PAGE_CAP,&js,msg,RESULT_CAP) : -CZ_EINVAL;
            if (rc>0) rc=0;
#endif
        } else if (!strcmp(op,"test")) {
            rc=observe_tests(msg);
        } else if (!strcmp(op,"probe")) {
            char entry[sizeof project + sizeof "/wt//App.tsx"];
            snprintf(entry,sizeof entry,"/wt/%s/App.tsx",project);
            if (strcmp(path,entry) || argv[1].len!=strlen(entry))
                strlcpy(msg,"Run App.tsx in the active worktree",RESULT_CAP);
            else
                rc=cz_zclaw_probe(entry,q,msg,RESULT_CAP);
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

const char *zclaw_bridge(const char *path,node_view_t *view,int op,int argc,const oxide_arg_t *args,oxide_result_t *out)
{
    bool own=owner && owner==cz_proc_self() && !view;
    int role=node_view_is_chat(view)?2:
        own && path && !strcmp(path,AGENT)?4:own?3:1;
    if (op==2) {out->kind=OX_NUM;out->value=role;return NULL;}
    if (op==3 && argc==2 && args[0].kind==OX_STR && args[0].len<=192 && args[1].kind==OX_NUM) {
        int result;
        if (!oxide_step(args[0].data,args[0].len,(int)args[1].value,&result)) return "Invalid Oxide action";
        out->kind=OX_NUM;out->value=result;return NULL;
    }
    if (role==1) return "Not a ZClaw session";
    if (op==19 && role==2 && !argc) {out->kind=OX_NUM;out->value=cz_zclaw_fps();return NULL;}
    if (op==20 && role==2 && !argc) {
        out->kind=OX_BOOL;
        out->value=(zclaw.activity.editing && !zclaw.activity.finished) || cz_time_ms()<edit_until;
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
    if (op==14 && role==3 && path && !strcmp(path,CZ_ZCLAW_CHAT) && request_kind==MESSAGE)
        return chat_bridge(argc,args,out);
    if (op==15 && role==2 && !argc) {
        out->kind=OX_BOOL;
        if (!zclaw.busy && !chat.flushing && cz_zclaw_flush()) { chat_reset(); out->value=1; }
        return NULL;
    }
    if (op==18 && role==2 && !argc) {
        play_asked=true;                    /* the preview belongs to the UI thread */
        cz_ui_request_tick();
        return NULL;
    }
    if (op==13) {
        if (role==4 && argc==2 && args[0].kind==OX_STR && !strcmp(args[0].data,"preview") &&
            args[1].kind==OX_BUF) {
            node_chat_picture(args[1].data,args[1].len);
            return NULL;
        }
        if (role==2 && argc==1 && args[0].kind==OX_STR && !strcmp(args[0].data,"windows")) {
            if (!zclaw.busy && !chat.flushing) out->text=cz_zclaw_usage_windows(chat.dirty);
            return NULL;
        }
        if (own && argc==4 && args[0].kind==OX_STR && !strcmp(args[0].data,"usage") &&
            args[1].kind==OX_NUM && args[2].kind==OX_NUM && args[3].kind==OX_NUM) {
            double total=args[1].value,in=args[2].value,out_count=args[3].value;
            if (total>0 && total<=2147483647-zclaw.request_tokens) {
                zclaw.request_tokens+=(int)total;
                if (zclaw.input_tokens>=0 && in>=0 && out_count>=0 && in+out_count==total) {
                    zclaw.input_tokens+=(int)in;
                    zclaw.output_tokens+=(int)out_count;
                } else zclaw.input_tokens=-1;
            } else zclaw.input_tokens=-1;
            return NULL;
        }
        if (argc && args[0].kind==OX_STR && !strcmp(args[0].data,"lamp")) {
            if (role==4 && argc==2 && args[1].kind==OX_NUM &&
                args[1].value>=0 && args[1].value<=4) {
                zclaw.verification=(unsigned)args[1].value;
                cz_ui_request_tick();
            }
            return NULL;
        }
        /* The page asked about; "" if the chat has one from before. */
        if (role==3 && argc==1 && args[0].kind==OX_STR && !strcmp(args[0].data,"page")) {
            if (page) out->text=page;
            else if (request_kind==MESSAGE && chat.paged) out->text="";
            return NULL;
        }
        if (role==4 && argc==1 && args[0].kind==OX_STR && !strcmp(args[0].data,"web")) {
            out->kind=OX_BOOL;
#ifdef CZ_WEB
            out->value=1;
#endif
            return NULL;
        }
        /* Asks the user also where the mode would not: a page of a site that nobody named. */
        if (role==4 && argc==2 && args[0].kind==OX_STR && !strcmp(args[0].data,"always") && args[1].kind==OX_STR) {
            out->kind=OX_BOOL;
            out->value=approve_tool(args+1,true);
            return NULL;
        }
        if (role==4 && argc==1 && args[0].kind==OX_STR) {
            out->kind=OX_BOOL;
            out->value=approve_tool(args,false);
        } else if (role==2 && argc==2 && args[0].kind==OX_STR && !strcmp(args[0].data,"workspace") && args[1].kind==OX_STR) {
            out->kind=OX_BOOL;
            out->value=args[1].len==strlen(args[1].data) && select_workspace(args[1].data);
        } else if (role==2 && argc==1 && args[0].kind==OX_STR && !strcmp(args[0].data,"request")) {
            out->kind=OX_NUM;
            out->value=external_request;
        } else if (role==2 && !argc) {
            out->kind=OX_NUM;
            out->value=zclaw.awaiting?(double)ticket:!zclaw.busy?0:request_kind==REVIEW?-1:request_kind==ASK?-2:request_kind==AUTO?-3:0;
        } else if (role==2 && argc && args[0].kind==OX_NUM && zclaw.awaiting && args[0].value==ticket) {
            if (argc==1) out->text=details;
            else if (argc==2 && args[1].kind==OX_BOOL) {
                granted=args[1].value!=0;
                zclaw.awaiting=false;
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
        else if (!zclaw.busy) out->text=edit.preview;
        return NULL;
    }
    if (op==6) {out->text=zclaw.draft;return NULL;}
    if (op==8) {out->kind=OX_BOOL;out->value=cz_setting_get_int("zclaw.motion",1)!=0;return NULL;}
    if (op==25 && !argc) {out->text=cz_zclaw_name(own?zclaw.speaker:cz_zclaw_skin());return NULL;}
    if (op==21 && (role==2 || role==4) && !argc) {
#define SKIN_SLUG(id,slug,name) [SKIN_##id]=#slug,
        static const char *const slugs[]={CZ_ZCLAW_SKINS(SKIN_SLUG)};
#undef SKIN_SLUG
        out->text=slugs[own?zclaw.speaker:cz_zclaw_skin()];
        return NULL;
    }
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
    id=cz_zclaw_event(agent_task,kind,s[0],s[1],s[2],s[3],s[4],tokens,finish);
    if (id>=0) {
        agent_task=id;
        agent_finished=finish;
        if (kind==3) strlcpy(zclaw.path,s[2],sizeof zclaw.path);
    }
    cz_printk("zclaw task=%d kind=%d %s tokens=%d\n",id,kind,s[0],tokens);
    if (id<0) return "history write failed";
    out->kind=OX_NUM;out->value=id;
    return NULL;
}
#endif
