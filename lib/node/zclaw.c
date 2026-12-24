#ifdef CZ_ZCLAW
#include <cz/proc.h>
#include <cz/mem.h>
#include "quickjs.h"
#include <cz/services.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/vfs.h>
#include <cz/zclaw.h>
#include <cz/czgit_ui.h>
#include <string.h>
#include <stdio.h>
#include "view.h"

/* Only one request owns prompt and result. No UI objects or JS references
 * cross VM lifetimes. The process outlives Tab/HOME, never steals focus. */
extern int cz_sora_run(cz_tty_t *, int, char **);
static cz_sora_state_t sora;
static char prompt[sizeof sora.draft], answer[sizeof sora.reply];
static cz_proc_t *owner;

const cz_sora_state_t *cz_sora_state(void) { return &sora; }
bool cz_sora_enabled(void) { return cz_setting_get_int("sora.enabled", 1) != 0; }
int cz_sora_timeout(void)
{
    return CZ_CLAMP(cz_setting_get_int("sora.timeout",30),10,120);
}

void cz_sora_clear(void)
{
    if (!sora.busy) memset(&sora,0,sizeof sora);
}

bool cz_sora_from_editor(const char *path)
{
    cz_stat_t st;
    if (!cz_sora_enabled() || cz_stat(CZ_SORA_APP,&st) || sora.busy ||
        strlen(path)>=sizeof sora.path || cz_app_launch("zclaw",NULL)) return false;
    strlcpy(sora.path,path,sizeof sora.path);
    return true;
}

void cz_sora_open_file(void)
{
    static char opening[sizeof sora.path];
    if (!*sora.path) { cz_app_launch("zcode",NULL); return; }
    strlcpy(opening, sora.path, sizeof opening);
    if (cz_app_launch("zcode", opening)) cz_ui_toast("zcodeを開けません", 1200);
}

void cz_sora_review(void)
{
    if (strncmp(sora.path,"/wt/",4)) {
        if (cz_app_launch("czgit",NULL)) cz_ui_toast("czgit.appが必要です",1200);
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
    u64 start=cz_time_ms();
    bool online=cz_setting_get_int("sora.online",1)!=0;
    sora.provider[0]=sora.model[0]=sora.result[0]=0;
    sora.expression_end=0;
    cz_tty_t tty = {.write=quiet, .read=empty, .get_size=dims};
    int rc = 1;
    owner = cz_proc_self();
    answer[0] = 0;
    bool jsx=!strncmp(prompt,"/jsx ",5), hono=!strncmp(prompt,"/hono ",6);
    if (jsx || hono || !strncmp(prompt, "/make ", 6)) {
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
        char *args[] = {"node", CZ_SORA_CHAT, prompt, timeout, NULL};
        rc = cz_sora_run(&tty, 4, args);
    }
    cz_tty_release(&tty);
    owner = NULL;
    strlcpy(sora.reply, *answer ? answer : "応答なし。SDを確認してね。", sizeof sora.reply);
    if (!*sora.result) strlcpy(sora.result,rc?"失敗":"完了",sizeof sora.result);
    if (!sora.expression_end && (rc || jsx || hono || !strncmp(prompt,"/make",5))) {
        strlcpy(sora.expression,rc?"worry":"happy",sizeof sora.expression);
        sora.expression_end=cz_time_ms()+3000;
    }
    sora.elapsed_ms=cz_time_ms()-start;
    sora.busy = false;
    const cz_app_t *fg = cz_ui_foreground();
    sora.unread = true;
    if (fg && !strcmp(fg->id, "launcher")) cz_ui_request_redraw();
    return rc;
}

static void read_label(JSContext *ctx, JSValueConst value, char *out, size_t capacity)
{
    if (!JS_IsString(value)) return;
    size_t n;
    const char *s=JS_ToCStringLen(ctx,&n,value);
    if (!s) return;
    if (n<capacity && strcspn(s,"\r\n\t")==n) strlcpy(out,s,capacity);
    JS_FreeCString(ctx,s);
}

static JSValue exchange(JSContext *ctx, JSValueConst self, int argc, JSValueConst *args)
{
    if (argc && JS_IsBool(args[0])) return JS_NewString(ctx,sora.path);
    if (argc && JS_IsNumber(args[0])) {
        u64 now=cz_time_ms();
        if (now>=sora.expression_end) return JS_NULL;
        JSValue face=JS_NewObject(ctx);
        JS_SetPropertyStr(ctx,face,"key",JS_NewString(ctx,sora.expression));
        JS_SetPropertyStr(ctx,face,"seconds",JS_NewFloat64(ctx,(sora.expression_end-now)/1000.0));
        return face;
    }
    bool sent=false;
    if (argc && JS_IsString(args[0])) {
        size_t n;
        const char *s = JS_ToCStringLen(ctx, &n, args[0]);
        if (!s) return JS_EXCEPTION;
        if (owner && owner == cz_proc_self()) {
            if (n < sizeof answer) strlcpy(answer, s, sizeof answer);
            if (argc>=4) {
                read_label(ctx,args[1],sora.result,sizeof sora.result);
                read_label(ctx,args[2],sora.provider,sizeof sora.provider);
                read_label(ctx,args[3],sora.model,sizeof sora.model);
                if (argc==6) {
                    double seconds;
                    read_label(ctx,args[4],sora.expression,sizeof sora.expression);
                    if (!JS_ToFloat64(ctx,&seconds,args[5]) && seconds>=0.25 && seconds<=60)
                        sora.expression_end=cz_time_ms()+(u64)(seconds*1000);
                }
            }
        } else if (n < sizeof sora.draft) {
            strlcpy(sora.draft, s, sizeof sora.draft);
            if (argc > 1 && n && !sora.busy && cz_sora_enabled()) {
                strlcpy(prompt, s, sizeof prompt);
                cz_proc_spec_t spec = {.name="zclaw", .main=request, .prio=CZ_PRIO_NORMAL,
                                       .stack_size=1u<<20, .flags=CZ_PROC_F_AUTOREAP};
                if (cz_proc_spawn(&spec) > 0) {
                    sora.busy = true;
                    sent=true;
                    sora.draft[0] = 0;
                } else strlcpy(sora.reply, "起動できません", sizeof sora.reply);
            }
        }
        JS_FreeCString(ctx, s);
        return JS_NewBool(ctx,sent);
    }
    if (cz_proc_self()!=owner) sora.unread = false;
    return sora.busy ? JS_NULL : JS_NewString(ctx,sora.reply);
}

static void chat_main(void *unused)
{
    cz_stat_t st;
    if (!cz_sora_enabled()) { cz_ui_message("ZClaw", "設定でZClawを有効にしてください"); return; }
    if (cz_stat(CZ_SORA_APP, &st)) { cz_ui_message("ZClaw", "SDにSora.jsがありません"); return; }
    node_view_show(CZ_SORA_APP);
}
CZ_APP(zclaw, .title="ZClaw", .main=chat_main,
       .flags=CZ_APP_F_HIDDEN|CZ_APP_F_FULLSCREEN|CZ_APP_F_TEXT_INPUT);

extern bool oxide_step(const char *, size_t, int, int *);
void *take(size_t n) { return cz_malloc(n); }
void *oxide_resize(void *p, size_t size) { return cz_realloc(p, size); }
void give(void *p) { cz_free(p); }
void report(const char *s) { cz_printk("oxide %s\n", s); }
void panic_report(void) { cz_printk("oxide panic\n"); }
void publish_code(const void *p, size_t size) {
    cz_dcache_clean(p, size);
    __asm__ volatile("ic iallu\n dsb sy\n isb" ::: "memory");
}
int native_poll(void) {
    if (cz_should_yield() && !cz_proc_stopping()) cz_yield();
    return cz_proc_stopping();
}

// Oxide has process-global compiler state. Never retain it across JS calls.
static JSValue step(JSContext *ctx, JSValueConst self, int argc, JSValueConst *args) {
    static bool busy;
    (void)self;
    int x, result;
    if (argc != 2 || !JS_IsString(args[0]) || !JS_IsNumber(args[1]))
        return JS_ThrowTypeError(ctx, "oxideStep(program, state)");
    if (JS_ToInt32(ctx, &x, args[1])) return JS_EXCEPTION;
    size_t n;
    const char *s = JS_ToCStringLen(ctx, &n, args[0]);
    if (!s) return JS_EXCEPTION;
    bool ok = false;
    if (n <= 192 && !__atomic_test_and_set(&busy, __ATOMIC_ACQUIRE)) {
        ok = oxide_step(s, n, x, &result);
        __atomic_clear(&busy, __ATOMIC_RELEASE);
    }
    JS_FreeCString(ctx, s);
    if (!ok) return JS_ThrowInternalError(ctx, "invalid or unavailable Oxide action");
    return JS_NewInt32(ctx, result);
}

static JSValue git_status(JSContext *ctx, JSValueConst self, int argc, JSValueConst *args)
{
    czgit_request_t q;
    czgit_reply_t *out = cz_malloc(sizeof(*out));
    if (!out) return JS_ThrowOutOfMemory(ctx);
    JSValue value = JS_NULL;
    if (!czgit_file_status(sora.path, &q, out)) {
        char status[128];
        snprintf(status, sizeof status, "%s%s",
                 out->text[0]=='S' ? "ステージ済み" : "未ステージ",
                 out->text[1]=='?' ? "・未追跡" : out->text[1]=='-' ? "・作業差分なし" : "・作業差分あり");
        value = JS_NewString(ctx,status);
    }
    cz_free(out);
    return value;
}

void zclaw_bind(JSContext *ctx, const char *path, bool view) {
    JSValue g = JS_GetGlobalObject(ctx);
    if ((view && !strcmp(path, CZ_SORA_APP)) || (owner && owner == cz_proc_self())) {
        JS_SetPropertyStr(ctx, g, "soraExchange", JS_NewCFunction(ctx, exchange, "soraExchange", 2));
        if (!view && !strcmp(path,CZ_SORA_CHAT))
            JS_SetPropertyStr(ctx, g, "soraGitStatus", JS_NewCFunction(ctx, git_status, "soraGitStatus", 0));
        if (view) {
            JS_SetPropertyStr(ctx, g, "soraDraft", JS_NewString(ctx, sora.draft));
#ifdef CZ_IME_SKK
            JS_SetPropertyStr(ctx, g, "soraIme", JS_NewString(ctx,cz_setting_get_int("ime.alt_j",0)?"Alt+J":"Ctrl+Space"));
#else
            JS_SetPropertyStr(ctx, g, "soraIme", JS_NewString(ctx,""));
#endif
            JS_SetPropertyStr(ctx, g, "soraMotion", JS_NewBool(ctx, cz_setting_get_int("sora.motion", 1)));
        }
    }
    JS_SetPropertyStr(ctx, g, "oxideStep", JS_NewCFunction(ctx, step, "oxideStep", 2));
    JS_FreeValue(ctx, g);
}
#endif
