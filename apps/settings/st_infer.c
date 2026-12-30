/* Settings > Home / ZClaw > inference servers: any number of them, one in use.  Every change is saved at once in
 * /sd/zclaw/servers/ID.json; /sd/zclaw/inference.json names the one in use.
 * The key is written there and nowhere else: not on the screen, in a log or in an argument. */
#ifdef CZ_ZCLAW
#include "settings.h"
#include "infer_cfg.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <cz/zclaw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TITLE "推論サーバー"
#define POINTER "/sd/zclaw/inference.json"
#define SERVERS "/sd/zclaw/servers"
enum { R_USE = 1, R_NAME, R_URL, R_API, R_MODEL, R_KEY, R_EFFORT, R_IMAGES, R_KEEP, R_TEST, R_CLEAR };
enum { NONE, READY, BROKEN };

static infer_cfg_t cfg;             /* the server whose page is open */
static char cfg_id[48];
static char active[48];             /* the server in use, or "" */
static char tested[24];

static int load(const char *path, infer_cfg_t *c)
{
    char *text = NULL;
    size_t n = 0;
    cz_stat_t st;
    memset(c, 0, sizeof(*c));
    if (cz_stat(path, &st)) return NONE;
    if (st.size > 4096 || cz_read_file(path, &text, &n)) return BROKEN;
    const int rc = strlen(text) == n ? infer_parse(text, c) : -1;
    memset(text, 0, n);
    cz_free(text);
    if (rc) memset(c, 0, sizeof(*c));
    return rc ? BROKEN : READY;
}

static bool store(const char *path, const infer_cfg_t *c)
{
    static char text[2048];
    const int rc = infer_format(c, text, sizeof(text)) ? -CZ_ENOSPC : cz_publish_file(path, text, strlen(text), false, NULL);
    memset(text, 0, sizeof(text));
    if (rc) ak_message(TITLE, "SD カードに保存できません");
    return !rc;
}

static const char *path_of(const char *id);

bool cz_zclaw_server(char *host, size_t n)
{
    static infer_cfg_t c;
    bool ok = load(POINTER, &c) == READY;
    if (ok && c.server[0]) {
        char id[sizeof(c.server)];
        strlcpy(id, c.server, sizeof(id));
        ok = infer_id_ok(id) && load(path_of(id), &c) == READY;
    }
    ok = ok && c.url[0];
    if (ok) infer_host(c.url, host, n);
    memset(&c, 0, sizeof(c));           /* it holds the key */
    return ok;
}

static const char *path_of(const char *id)
{
    static char path[96];
    snprintf(path, sizeof(path), SERVERS "/%s.json", id);
    return path;
}

static void save(void)
{
    tested[0] = 0;
    if (!store(path_of(cfg_id), &cfg)) load(path_of(cfg_id), &cfg);
}

static bool use(const char *id)
{
    static infer_cfg_t c;
    memset(&c, 0, sizeof(c));
    strlcpy(c.server, id, sizeof(c.server));
    if (!store(POINTER, &c)) return false;
    strlcpy(active, id, sizeof(active));
    return true;
}

/* A new file for cfg; its name becomes cfg_id. */
static bool create(void)
{
    const infer_service_t *v = infer_service(cfg.url);
    char id[40];
    cz_stat_t st;
    infer_id(v ? v->id : cfg.name, id, sizeof(id));
    strlcpy(cfg_id, id, sizeof(cfg_id));
    for (int i = 2; !cz_stat(path_of(cfg_id), &st); i++) snprintf(cfg_id, sizeof(cfg_id), "%s-%d", id, i);
    if (cz_mkdir_p(SERVERS)) { ak_message(TITLE, "SD カードに保存できません"); return false; }
    return store(path_of(cfg_id), &cfg);
}

static void default_name(void)
{
    const infer_service_t *v = infer_service(cfg.url);
    if (v) strlcpy(cfg.name, v->name, sizeof(cfg.name));
    else infer_host(cfg.url, cfg.name, sizeof(cfg.name));
}

/* Which server is in use.  A whole configuration in inference.json, as older versions wrote it, becomes a server. */
static void find_active(void)
{
    active[0] = 0;
    if (load(POINTER, &cfg) == READY) {
        if (infer_id_ok(cfg.server)) strlcpy(active, cfg.server, sizeof(active));
        else if (cfg.url[0] && !cfg.server[0]) {
            if (!cfg.name[0]) default_name();
            if (create()) use(cfg_id);
        }
    }
    memset(&cfg, 0, sizeof(cfg));
}

static bool busy(void)
{
    if (!cz_zclaw_state()->busy) return false;
    ak_message(TITLE, "ZClawが作業中です。終わってから変更してください");
    return true;
}

/* ---- connect.mjs: its lines ------------------------------------------------- */
static struct { char *p; size_t n, cap; } got;
static int take(cz_tty_t *t, const void *buf, size_t n)
{
    const size_t room = CZ_MIN(n, got.cap - 1 - got.n);
    memcpy(got.p + got.n, buf, room);
    got.p[got.n += room] = 0;
    return (int)n;
}
static int no_input(cz_tty_t *t, void *buf, size_t n, int ms)
{
    if (ms < 0) return -CZ_ECLOSED;
    if (ms) cz_sleep_ms((u32)ms);
    return 0;
}
static void size(cz_tty_t *t, int *w, int *h) { *w = 200; *h = 24; }
static int script(void *what)
{
    cz_tty_t tty = { .read = no_input, .write = take, .get_size = size };
    char line[192];
    snprintf(line, sizeof(line), "node /sd/zclaw/connect.mjs %s", (const char *)what);
    const int rc = cz_shell_exec(&tty, line);
    cz_tty_release(&tty);
    return rc;
}

/* The output of the script about the open server, to be freed; NULL after a message. */
static char *ask(const char *what, const char *part, const char *message)
{
    static char args[128];
    cz_stat_t st;
    if (!cz_setting_get_int("zclaw.online", 1)) { ak_message(TITLE, "「AI通信」の外部通信がオフです"); return NULL; }
    if (cz_stat("/sd/zclaw/connect.mjs", &st)) { ak_message(TITLE, "SD に connect.mjs がありません。ZClaw の更新が必要です"); return NULL; }
    got.cap = 16384;
    got.n = 0;
    if (!(got.p = cz_calloc(1, got.cap))) return NULL;
    snprintf(args, sizeof(args), "%s %s %s", what, cfg_id, part);
    ak_job_run(TITLE, message, script, args, 6000);
    return got.p;
}

static void test(void)
{
    if (!cfg.model[0]) { ak_message(TITLE, "先にモデルを選んでください"); return; }
    char *out = ask("test", "", "問い合わせ中…");
    if (!out) return;
    char *ok = strstr(out, "OK "), *fail = strstr(out, "FAIL "), *line = ok ? ok + 3 : fail ? fail + 5 : NULL;
    if (line) line[strcspn(line, "\r\n")] = 0;
    strlcpy(tested, ok ? "成功" : "失敗", sizeof(tested));
    ak_message(ok ? "接続できました" : "接続できません", line ? line : "確認用のスクリプトが動きませんでした");
    cz_free(out);
}

static void pick_model(void)
{
    enum { MAX = 40, FILTER = -2, TYPE = -3 };      /* MAX: as in connect.mjs */
    char part[40] = "";
    for (;;) {
        const char *names[MAX + 2];
        int n = 0, at = 0, i = TYPE;
        bool more = false;
        char *out = ask("models", part, "モデルの一覧を取得中…");
        if (!out) return;
        char *fail = strstr(out, "FAIL ");
        for (char *s = out, *next; s && *s; s = next) {
            next = strchr(s, '\n');
            if (next) *next++ = 0;
            s[strcspn(s, "\r")] = 0;
            if (!strcmp(s, "MORE")) more = true;
            if (n == MAX || strncmp(s, "MODEL ", 6)) continue;
            if (!strcmp(s + 6, cfg.model)) at = n;
            names[n++] = s + 6;
        }
        if (n) {
            int total = n;
            if (more) names[total++] = "名前の一部で探す";
            names[total++] = "手で入力";
            i = ak_menu("モデル", names, total, at);
            if (i >= n) i = more && i == n ? FILTER : TYPE;
        } else if (fail) {
            ak_message("一覧を取れません", fail + 5);
            if (part[0]) i = FILTER;
        }
        if (i >= 0) strlcpy(cfg.model, names[i], sizeof(cfg.model));
        cz_free(out);
        if (i == FILTER) {
            if (ak_input("モデルを探す", "名前の一部（例: flash）", part, sizeof(part), false) < 0) return;
            /* It goes into a command line. */
            size_t to = 0;
            for (const char *s = part; *s; s++)
                if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || strchr("._/:-", *s)) part[to++] = *s;
            part[to] = 0;
            continue;
        }
        if (i == TYPE) {
            char typed[sizeof(cfg.model)];
            strlcpy(typed, cfg.model, sizeof(typed));
            if (ak_input("モデル", "サーバーでのモデル名", typed, sizeof(typed), false) <= 0) return;
            strlcpy(cfg.model, typed, sizeof(cfg.model));
        }
        if (i != -1) save();
        return;
    }
}

/* A key over plain HTTP is asked about once for each server. */
static bool allow_plain(void)
{
    if (!cfg.key[0] || !infer_is_http(cfg.url)) cfg.plain = false;
    else if (!cfg.plain)
        cfg.plain = ak_confirm("暗号化されない接続", "HTTP では鍵がそのまま流れ、同じネットワークの人が読めます。この接続先に使いますか？");
    return !cfg.key[0] || !infer_is_http(cfg.url) || cfg.plain;
}

/* Whether the server at this address can keep a conversation, and what to say about it (NULL: it cannot). */
static const char *keeps(void)
{
    static char text[200];
    const infer_service_t *v = infer_service(cfg.url);
    const int api = infer_api(cfg.url);
    if (v ? !v->keeps || api != v->api : api != INFER_RESPONSES && api != INFER_INTERACTIONS) return NULL;
    if (v) snprintf(text, sizeof(text), "会話を %s のサーバーに残し（%s）、続きだけを送りますか？No なら毎回すべて送ります。", v->name, v->keeps);
    else snprintf(text, sizeof(text), "会話をサーバーに残し、続きだけを送りますか？No なら毎回すべて送ります。");
    return text;
}
static void ask_keep(void)
{
    const char *text = keeps();
    cfg.stateless = text && !ak_confirm("会話の保存", text);
}

static bool type_url(int api)
{
    char typed[sizeof(cfg.url)], url[sizeof(cfg.url)];
    strlcpy(typed, cfg.url, sizeof(typed));
    for (;;) {
        if (ak_input("接続先", "例: 192.168.0.10:8080 か https://example.com/v1", typed, sizeof(typed), false) <= 0) return false;
        if (!infer_url(typed, api, url, sizeof(url))) break;
        ak_message("接続先", "アドレスの形が正しくありません");
        if (cz_ui_should_quit()) return false;
    }
    if (cfg.url[0] && !infer_same_server(url, cfg.url)) {
        cfg.plain = false;
        if (cfg.key[0] && !ak_confirm("鍵", "前の接続先の鍵を、新しい接続先にも送りますか？")) cfg.key[0] = 0;
    }
    strlcpy(cfg.url, url, sizeof(cfg.url));
    if (!allow_plain()) cfg.key[0] = 0;
    return true;
}

static void edit_key(void)
{
    char typed[sizeof(cfg.key)] = "";
    const int n = ak_input("鍵", cfg.key[0] ? "新しい鍵（空のまま Enter で削除）" : "API キー", typed, sizeof(typed), true);
    if (n >= 0 && (n || cfg.key[0])) {
        strlcpy(cfg.key, typed, sizeof(cfg.key));
        if (allow_plain()) save();
        else load(path_of(cfg_id), &cfg);
    }
    memset(typed, 0, sizeof(typed));
}

/* ---- one server ----------------------------------------------------------------- */
static const struct { const char *value, *label; } efforts[] = {
    { "", "サーバーの既定" }, { "none", "なし" }, { "low", "少なめ" }, { "medium", "ふつう" }, { "high", "多め" },
};
static int effort_at(void)
{
    for (int i = 1; i < (int)CZ_ARRAY_SIZE(efforts); i++) if (!strcmp(cfg.effort, efforts[i].value)) return i;
    return 0;
}

static void build(ak_page_t *p)
{
    static const char *const apis[INFER_APIS] = { "Chat Completions", "Responses", "Anthropic Messages", "Gemini Interactions" };
    char host[48];
    const infer_service_t *v = infer_service(cfg.url);
    const bool on = !strcmp(cfg_id, active);
    ak_page_clear(p);
    infer_host(cfg.url, host, sizeof(host));
    ak_row_t *r = ak_row_add(p, AK_ROW_ACTION, R_USE, on ? "このサーバーを使用中" : "このサーバーを使う");
    r->on = on;
    ak_row_value(ak_row_add(p, AK_ROW_NAV, R_NAME, "名前"), "%s", cfg.name);
    ak_row_value(ak_row_add(p, v ? AK_ROW_INFO : AK_ROW_NAV, R_URL, "接続先"), "%s", host);
    ak_row_value(ak_row_add(p, v && v->only ? AK_ROW_INFO : AK_ROW_CHOICE, R_API, "通信"), "%s", apis[infer_api(cfg.url)]);
    ak_row_value(ak_row_add(p, AK_ROW_NAV, R_MODEL, "モデル"), "%s", cfg.model[0] ? cfg.model : "未設定");
    ak_row_value(ak_row_add(p, AK_ROW_NAV, R_KEY, "鍵"), "%s", !cfg.key[0] ? "なし" : cfg.plain ? "あり（暗号化なし）" : "あり");
    ak_row_value(ak_row_add(p, AK_ROW_CHOICE, R_EFFORT, "考える量"), "%s", efforts[effort_at()].label);
    ak_row_add(p, AK_ROW_TOGGLE, R_IMAGES, "画像も送る")->on = cfg.images;
    if (keeps()) ak_row_add(p, AK_ROW_TOGGLE, R_KEEP, "会話をサーバーに残す")->on = !cfg.stateless;
    ak_row_value(ak_row_add(p, AK_ROW_ACTION, R_TEST, "接続テスト"), "%s", tested);
    ak_row_add(p, AK_ROW_ACTION, R_CLEAR, "このサーバーを消す");
}

static void adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    const infer_service_t *v = infer_service(cfg.url);
    if (r->id != R_API && r->id != R_EFFORT && r->id != R_IMAGES && r->id != R_KEEP) return;
    if (busy()) return;
    if (r->id == R_IMAGES) cfg.images = dir ? dir > 0 : !cfg.images;
    else if (r->id == R_KEEP) {
        const bool keep = dir ? dir > 0 : cfg.stateless;
        if (keep && cfg.stateless) ask_keep();
        else cfg.stateless = !keep;
    } else if (r->id == R_API) {
        /* OpenAI has the first two; the last one is Google's own. */
        const int n = v && v->api == INFER_RESPONSES ? 2 : 3, at = infer_api(cfg.url);
        if (v && v->only) return;
        const int to = dir ? CZ_CLAMP(at + dir, 0, n - 1) : (at + 1) % n;
        if (to == at) return;
        infer_set_api(&cfg, to);
        ask_keep();
    } else {
        const int n = CZ_ARRAY_SIZE(efforts), step = dir ? dir : 1;
        int i = dir ? CZ_CLAMP(effort_at() + dir, 0, n - 1) : (effort_at() + 1) % n;
        if (i == 1 && v && v->only) i += step;      /* these always think */
        strlcpy(cfg.effort, efforts[i].value, sizeof(cfg.effort));
    }
    save();
}

static void use_open(void)
{
    if (!cfg.model[0]) pick_model();
    if (cfg.model[0] && use(cfg_id)) ak_toast("このサーバーを使います");
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    int rc = AK_STAY;
    if (busy()) return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
    switch (r->id) {
    case R_USE: if (strcmp(cfg_id, active)) use_open(); break;
    case R_NAME: {
        char typed[sizeof(cfg.name)];
        strlcpy(typed, cfg.name, sizeof(typed));
        if (ak_input("名前", "一覧に出る名前", typed, sizeof(typed), false) > 0) {
            strlcpy(cfg.name, typed, sizeof(cfg.name));
            save();
        }
        break;
    }
    case R_URL: if (!infer_service(cfg.url) && type_url(infer_api(cfg.url))) save(); break;
    case R_MODEL: pick_model(); break;
    case R_KEY: edit_key(); break;
    case R_TEST: test(); break;
    case R_CLEAR:
        if (!ak_confirm(TITLE, "このサーバーの設定と鍵を SD カードから消しますか？")) break;
        if (cz_unlink(path_of(cfg_id))) { ak_message(TITLE, "消せませんでした"); break; }
        if (!strcmp(cfg_id, active)) {
            cz_unlink(POINTER);
            active[0] = 0;
        }
        rc = AK_BACK;
        break;
    default: adjust(p, r, 0);
    }
    return cz_ui_should_quit() ? AK_QUIT : rc;
}

static int open_server(void)
{
    static ak_page_t page = { .title = "Inference server", .hint = ST_HINT_LIST, .build = build, .on_adjust = adjust, .on_enter = enter };
    tested[0] = 0;
    page.sel = page.top = 0;
    const int rc = ak_page_run(&page);
    memset(&cfg, 0, sizeof(cfg));
    return rc;
}

/* ---- the list ------------------------------------------------------------------- */
typedef struct { char id[48], name[40], model[48]; bool ok; } entry_t;
static entry_t *list;
static int count, first;            /* a page of rows holds PER of them */
enum { PER = 40, L_ADD = 1000, L_PREV, L_NEXT };

static int by_name(const void *a, const void *b)
{
    const entry_t *x = a, *y = b;
    const int d = strcmp(x->name, y->name);
    return d ? d : strcmp(x->id, y->id);
}

static void read_list(void)
{
    static infer_cfg_t c;
    static cz_dirent_t e;
    cz_dir_t *dir;
    int room = 0;
    cz_free(list);
    list = NULL;
    count = 0;
    if (cz_opendir(SERVERS, &dir)) return;
    while (cz_readdir(dir, &e) > 0) {
        const size_t n = strlen(e.name);
        if (e.is_dir || n < 6 || strcmp(e.name + n - 5, ".json")) continue;
        e.name[n - 5] = 0;
        if (!infer_id_ok(e.name)) continue;
        if (count == room) {
            entry_t *more = cz_realloc(list, (size_t)(room += 16) * sizeof(*list));
            if (!more) break;
            list = more;
        }
        entry_t *t = &list[count++];
        t->ok = load(path_of(e.name), &c) == READY && c.url[0];
        strlcpy(t->id, e.name, sizeof(t->id));
        strlcpy(t->name, c.name[0] ? c.name : e.name, sizeof(t->name));
        strlcpy(t->model, !t->ok ? "読めません" : c.model[0] ? c.model : "モデル未設定", sizeof(t->model));
    }
    cz_closedir(dir);
    memset(&c, 0, sizeof(c));
    if (count) qsort(list, (size_t)count, sizeof(*list), by_name);
}

static void list_build(ak_page_t *p)
{
    read_list();
    if (first >= count) first = 0;
    ak_page_clear(p);
    if (first) ak_row_add(p, AK_ROW_ACTION, L_PREV, "前のサーバー");
    for (int i = first; i < count && i < first + PER; i++) {
        ak_row_t *r = ak_row_add(p, AK_ROW_ACTION, i, list[i].name);
        ak_row_value(r, "%s", list[i].model);
        r->on = !strcmp(list[i].id, active);
    }
    if (first + PER < count) ak_row_add(p, AK_ROW_ACTION, L_NEXT, "次のサーバー");
    ak_row_add(p, AK_ROW_NAV, L_ADD, "サーバーを追加");
}

/* Address, key, model: asked one after the other.  AK_BACK: given up before it was saved. */
static int add(void)
{
    const char *names[INFER_SERVICES + 1];
    for (int i = 0; i < INFER_SERVICES; i++) names[i] = infer_services[i].name;
    names[INFER_SERVICES] = "その他（アドレスを入力）";
    const int i = ak_menu("追加するサーバー", names, INFER_SERVICES + 1, 0);
    if (i < 0) return AK_BACK;
    const infer_service_t *v = i < INFER_SERVICES ? &infer_services[i] : NULL;
    memset(&cfg, 0, sizeof(cfg));
    if (v) {
        infer_url(v->host, v->api, cfg.url, sizeof(cfg.url));
    } else if (!type_url(INFER_CHAT)) return AK_BACK;
    cfg.images = true;
    default_name();
    if (!v && ak_input("名前", "一覧に出る名前", cfg.name, sizeof(cfg.name), false) < 0) return AK_BACK;
    if (!cfg.name[0]) default_name();
    const int n = ak_input("鍵", v ? "API キー" : "API キー（なければ空のまま Enter）", cfg.key, sizeof(cfg.key), true);
    if (n < 0 || (v && !n)) return AK_BACK;
    if (!allow_plain()) return AK_BACK;
    ask_keep();
    if (cz_ui_should_quit() || !create()) return AK_BACK;
    use_open();
    return open_server();
}

static int list_enter(ak_page_t *p, ak_row_t *r)
{
    int rc = AK_STAY;
    if (r->id == L_PREV) first = CZ_MAX(first - PER, 0);
    else if (r->id == L_NEXT) first += PER;
    else if (busy()) rc = AK_STAY;
    else if (r->id == L_ADD) rc = add();
    else {
        strlcpy(cfg_id, list[r->id].id, sizeof(cfg_id));
        if (load(path_of(cfg_id), &cfg) == READY && cfg.url[0]) {
            if (!cfg.name[0]) default_name();
            rc = open_server();
        } else if (ak_confirm(TITLE, "この設定ファイルは読めません。SD カードから消しますか？") && cz_unlink(path_of(cfg_id)))
            ak_message(TITLE, "消せませんでした");
    }
    memset(&cfg, 0, sizeof(cfg));
    if (r->id == L_PREV || r->id == L_NEXT) p->sel = p->top = 0;
    return rc == AK_QUIT || cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

int st_infer_run(void)
{
    static ak_page_t page = { .title = "Inference servers", .hint = ST_HINT_LIST, .build = list_build, .on_enter = list_enter };
    first = 0;
    page.sel = page.top = 0;
    find_active();
    const int rc = ak_page_run(&page);
    cz_free(list);
    list = NULL;
    count = 0;
    return rc;
}

void st_infer_summary(char *out, size_t n)
{
    static infer_cfg_t c;
    static char host[200];
    int s = load(POINTER, &c);
    if (s == READY && c.server[0]) {
        char id[48];
        strlcpy(id, c.server, sizeof(id));
        s = infer_id_ok(id) && load(path_of(id), &c) == READY ? READY : BROKEN;
    }
    infer_host(c.url, host, sizeof(host));
    snprintf(out, n, "%s", s == NONE ? "未設定" : s == BROKEN || !c.url[0] ? "読めません" : !c.model[0] ? "モデル未設定" : c.name[0] ? c.name : host);
    memset(&c, 0, sizeof(c));
}
#endif
