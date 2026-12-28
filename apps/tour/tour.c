/* できること: what the device can do, as a list of things to try.  Every item
 * really runs: sketches here, all others through shell commands and the apps,
 * so the tour needs no private interface.  Items whose app is missing in the
 * running kernel (zcode, ZClaw) are not shown.                              */
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/tgl.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>
#include "tour.h"

#define TREE "tour"                     /* the worktree ZClaw draws in, without asking */
#define ROW 18
#define ROWS 6
#define COLS 52                         /* an output page in cz_font_6x8 */
#define LINES 12

static const char *const draw_prompts[] = {
    "鼓動するハートをシェーダーで描いて",
    "夜の街の窓明かりをシェーダーで描いて",
    "色の違う立方体が3つ並んで回る3Dを描いて",
};
static const char *const talk_prompts[] = {
    "あなたは何ができるの？",
    "気分転換になることを1つ教えて",
    "シェーダーって何？ 短く教えて",
};

static bool claw_keys(void), fire(void), cube(void), edit(void), draw_ask(void), talk(void), python(void), sound(void), state(void), keys(void);
typedef struct { const char *title, *what, *more; bool (*go)(void); const char *needs; } item_t;
static const item_t all[] = {
    { "炎を見る", "計算だけで描く炎。1画素ずつ GPU が色を決めます。", "Esc で戻る  Tab で速さの表示を切り替え", fire, NULL },
    { "立方体を回す", "OpenGL の C プログラムを本体で翻訳して動かします。", "Esc で戻る  Space で一時停止", cube, NULL },
    { "炎のプログラムを変えてみる", "エディタが開きます。数字を1つ変えて F5 (Fn+5)。", "元に戻すには /sd/tour/fire.c を消してください", edit, "zcode" },
    { "AIに絵を頼む", "例を選んで送信。完成後は空欄で Enter 再生。", "通信を使います  /wt/tour に確認なしで保存", draw_ask, "zclaw" },
    { "AIと話す", "質問の例を選ぶと、そのまま送ります。", "通信を使います", talk, "zclaw" },
    { "Python を動かす", "マンデルブロ集合を文字で描きます。", "Python アプリでは自分で1行ずつ試せます", python, NULL },
    { "音を鳴らす", "短い音階を鳴らします。音量は Fn+S と Fn+D。", "曲は Music アプリで  WAV MP3 FLAC", sound, NULL },
    { "本体の状態を見る", "電池とメモリを調べる命令を実行します。", "Terminal アプリで同じ命令が使えます", state, NULL },
    { "ZClawの操作", "会話・作業先・ホームのキーを確認します。", "説明だけです。通信しません。", claw_keys, "zclaw" },
    { "よく使うキー", "ホームへの戻り方や、矢印、音量、明るさ。", "", keys, NULL },
};
static const item_t *items[CZ_ARRAY_SIZE(all)];
static int count, at, top;              /* the place is kept for the next visit */

/* ---- pages ----------------------------------------------------------------------- */
static void header(const char *title, const char *right)
{
    const cz_theme_t *t = cz_theme();
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H, t->bg);
    cz_gfx_text(8, CZ_UI_APP_Y + 2, title, &cz_font_8x16, t->accent, t->bg);
    cz_gfx_text_right(312, CZ_UI_APP_Y + 2, right, &cz_font_8x16, t->dim, t->bg);
}

/* False: HOME. */
static bool wait_key(void (*paint)(void))
{
    cz_ui_event_t ev;
    for (int type; (type = cz_ui_get_event(&ev, -1)) != CZ_UI_EV_QUIT;) {
        if (type == CZ_UI_EV_REDRAW) paint();
        if (type == CZ_UI_EV_KEY && ev.key.action == CZ_KEY_PRESSED && !cz_key_is_modifier(ev.key.code)) return true;
    }
    return false;
}

static struct { char title[48], line[LINES][COLS + 1]; int row, col; bool escape; } page;

static void paint_page(void)
{
    const cz_theme_t *t = cz_theme();
    header(page.title, "Esc 戻る");
    for (int i = 0; i < LINES; i++) cz_gfx_text(4, 34 + i * 11, page.line[i], &cz_font_6x8, page.line[i][0] == '$' ? t->ok : t->fg, t->bg);
    cz_gfx_present();
}

/* The end of the output stays; colours are dropped. */
static int page_write(cz_tty_t *tty, const void *buf, size_t n)
{
    const char *s = buf;
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        if (page.escape) { page.escape = c == '[' || c == ';' || (c >= '0' && c <= '9'); continue; }
        if (c == 27) { page.escape = true; continue; }
        if (c == '\r') { page.col = 0; continue; }
        if (c == '\n' || page.col == COLS) {
            page.col = 0;
            if (page.row < LINES - 1) page.row++;
            else memmove(page.line[0], page.line[1], sizeof(page.line[0]) * (LINES - 1));
            page.line[page.row][0] = 0;
            if (c == '\n') continue;
        }
        page.line[page.row][page.col++] = c;
        page.line[page.row][page.col] = 0;
    }
    return (int)n;
}
/* No input: a wait times out, one without an end is over at once (Python stops when its terminal closes). */
static int page_read(cz_tty_t *tty, void *buf, size_t n, int ms)
{
    if (ms < 0) return -CZ_ECLOSED;
    if (ms) cz_sleep_ms((u32)ms);
    return 0;
}
static void page_size(cz_tty_t *tty, int *cols, int *rows) { *cols = COLS; *rows = LINES; }

static int run(const char *line, bool show)
{
    cz_tty_t tty = { .read = page_read, .write = page_write, .get_size = page_size };
    if (show) { page_write(&tty, "$ ", 2); page_write(&tty, line, strlen(line)); page_write(&tty, "\n", 1); paint_page(); }
    const int rc = cz_shell_exec(&tty, line);
    cz_tty_release(&tty);
    if (show) paint_page();
    return rc;
}
static void open_page(const char *title)
{
    memset(&page, 0, sizeof(page));
    strlcpy(page.title, title, sizeof(page.title));
}

/* ---- the items: false leaves the tour (HOME, or another app opens) ------------------ */
static bool sketch(const char *name, const char *text)
{
    tgl_error_t err;
    cz_ui_set_fullscreen(true);
    const int rc = tgl_preview(name, text, strlen(text), &err);
    cz_ui_set_fullscreen(false);
    if (rc == 1) cz_ui_message("できること", err.msg);
    return rc >= 0;
}
static bool fire(void) { return sketch("fire.c", tour_fire); }
static bool cube(void) { return sketch("cube.c", tour_cube); }

static bool edit(void)
{
    static char path[] = "/sd/tour/fire.c";     /* zcode reads it after this app has gone */
    cz_stat_t st;
    if (cz_stat(path, &st) && (cz_mkdir_p("/sd/tour") || cz_write_file(path, tour_fire, strlen(tour_fire)))) {
        cz_ui_message("できること", "SD カードに書けません");
        return true;
    }
    return cz_app_launch("zcode", path) != 0;
}

static bool ask(const char *title, const char *const *list, int n, bool draws)
{
    const char *names[4];
    for (int i = 0; i < n; i++) names[i] = list[i];
    names[n] = "自分で書く";
    const int i = cz_ui_menu(title, names, n + 1, 0);
    if (i < 0) return !cz_ui_should_quit();
    if (i == n) return cz_app_launch("zclaw", draws ? NULL : "talk") != 0;
    char line[256];
    open_page(title);
    if (draws) {
        cz_stat_t st;
        /* A branch of its own: main may be in use by another worktree. */
        if (cz_stat("/wt/" TREE, &st)) {
            if (run("czgit branch " TREE " main", false) && run("czgit checkout " TREE " " TREE, false)) {
                if (!run("czgit init", false)) run("czgit branch " TREE " main", false);
            }
            if (cz_stat("/wt/" TREE, &st)) run("czgit checkout " TREE " " TREE, false);
            if (cz_stat("/wt/" TREE, &st)) {
                cz_ui_message("ZClaw", "/wt/tour を作れません。czgitの作業先と空き枠を確認してください。");
                return true;
            }
        }
        snprintf(line, sizeof(line), "zclaw --ask " TREE " '%s'", list[i]);
    } else snprintf(line, sizeof(line), "zclaw --say '%s'", list[i]);
    if (!run(line, false)) return false;
    cz_ui_message("ZClaw", "送れませんでした。作業中か、設定で ZClaw がオフです。");
    return true;
}
static bool draw_ask(void) { return ask("AIに絵を頼む", draw_prompts, CZ_ARRAY_SIZE(draw_prompts), true); }
static bool talk(void) { return ask("AIと話す", talk_prompts, CZ_ARRAY_SIZE(talk_prompts), false); }

static bool python(void)
{
    open_page("Python を動かす");
    cz_write_file("/tmp/mandel.py", tour_mandel, strlen(tour_mandel));
    run("python /tmp/mandel.py", true);
    return wait_key(paint_page);
}

static bool sound(void)
{
    static const u16 hz[] = { 523, 587, 659, 784, 880, 1047 };
    char line[32];
    open_page("音を鳴らす");
    for (u32 i = 0; i < CZ_ARRAY_SIZE(hz) && !cz_ui_should_quit(); i++) {
        snprintf(line, sizeof(line), "audio tone %d %d", hz[i], i + 1 < CZ_ARRAY_SIZE(hz) ? 160 : 400);
        run(line, true);
    }
    return wait_key(paint_page);
}

static bool state(void)
{
    open_page("本体の状態を見る");
    run("battery", true);
    run("free", true);
    return wait_key(paint_page);
}

static void key_rows(const char *const k[][2], u32 count)
{
    const cz_theme_t *t = cz_theme();
    for (u32 i = 0; i < count; i++) {
        cz_gfx_text(8, 36 + (int)i * 18, k[i][0], &cz_font_8x16, t->ok, t->bg);
        cz_gfx_text(108, 36 + (int)i * 18, k[i][1], &cz_font_8x16, t->fg, t->bg);
    }
    cz_gfx_present();
}
static bool claw_keys(void)
{
    static const char *const titles[] = {"会話 1/3", "作業 2/3", "ホームと画像 3/3"};
    static const char *const rows[][7][2] = {
        {
            {"上 / 下", "返信を手動でスクロール"}, {"Fn+F / X", "上 / 下の入力"},
            {"Ctrl+J", "SKKで日本語入力"}, {"q / l", "かな切替 / 英数に戻る"},
            {"Space", "読みを変換・次の候補"}, {"Enter", "確定後、もう一度で送信"},
            {"Esc", "変換取消・停止・戻る"}
        }, {
            {"Ctrl+W", "作業先を選択・空欄で解除"}, {"Shift+Tab", "権限を切り替え"},
            {"y / n", "許可 / 拒否（左右で詳細）"}, {"Ctrl+H", "会話と作業の履歴"},
            {"Ctrl+K", "czgitで差分を確認"}, {"Ctrl+O", "ZCodeで開く"},
            {"F5 (Fn+5)", "スケッチ再生・空欄Enterも"}
        }, {
            {"Tab", "分割ホームと会話を往復"}, {"Fn+L / M", "ホームで返信を上下に読む"},
            {"上 / 下", "ホームでアプリを選ぶ"}, {"Esc", "画像を閉じる（自動30秒）"},
            {"Esc", "読み上げ・処理を止める"}, {"設定 > 音量", "ZClawの読み上げを選ぶ"},
            {"? + Enter", "会話で操作を確認"}
        }
    };
    int at_page = 0;
    cz_ui_event_t ev;
    for (;;) {
        header(titles[at_page], "左右 切替  Esc 戻る");
        key_rows(rows[at_page], CZ_ARRAY_SIZE(rows[0]));
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT) return false;
        if (type != CZ_UI_EV_KEY || ev.key.action != CZ_KEY_PRESSED) continue;
        if (ev.key.code == CZ_KEY_ESC) return true;
        int dir = ev.key.code == CZ_KEY_LEFT ? -1 : ev.key.code == CZ_KEY_RIGHT ? 1 : 0;
        int n = CZ_ARRAY_SIZE(rows);
        at_page = (at_page + n + dir) % n;
    }
}
static void paint_keys(void)
{
    static const char *const k[][2] = {
        { "Fn + Esc", "どこからでもホームへ" }, { "Esc", "1つ前に戻る" },
        { "F  Z  X  C", "上 左 下 右（文字を打たない画面）" }, { "Fn + F Z X C", "上 左 下 右（いつでも）" },
        { "Fn + S / D", "音量を下げる / 上げる" }, { "Fn + U / I", "暗くする / 明るくする" },
        { "Fn + 数字", "F1 から F10" },
    };
    header("よく使うキー", "Esc 戻る");
    key_rows(k, CZ_ARRAY_SIZE(k));
}
static bool keys(void) { paint_keys(); return wait_key(paint_keys); }

/* ---- the list --------------------------------------------------------------------- */
static void paint(void)
{
    const cz_theme_t *t = cz_theme();
    char n[16];
    snprintf(n, sizeof(n), "%d/%d", at + 1, count);
    header("できること", n);
    top = CZ_CLAMP(top, at - ROWS + 1, at);
    for (int i = 0; i < ROWS && top + i < count; i++) {
        const int y = 32 + i * ROW;
        const bool on = top + i == at;
        const cz_color_t bg = on ? t->sel_bg : t->bg;
        if (on) cz_gfx_round_rect(4, y, 312, ROW, 4, bg, true);
        cz_gfx_text(12, y + 1, items[top + i]->title, &cz_font_8x16, on ? t->sel_fg : t->fg, bg);
        if (on) cz_gfx_text_right(308, y + 1, "Enter で試す", &cz_font_8x16, t->sel_fg, bg);
    }
    cz_gfx_hline(8, 141, 304, t->border);
    cz_gfx_text(8, 142, items[at]->what, &cz_font_8x16, t->fg, t->bg);
    cz_gfx_text(8, 156, items[at]->more, &cz_font_8x16, t->dim, t->bg);
    cz_gfx_present();
}

static void tour_main(void *arg)
{
    cz_ui_event_t ev;
    count = 0;
    for (u32 i = 0; i < CZ_ARRAY_SIZE(all); i++)
        if (!all[i].needs || cz_app_find(all[i].needs)) items[count++] = &all[i];
    at = CZ_MIN(at, count - 1);
    paint();
    while (cz_ui_get_event(&ev, -1) != CZ_UI_EV_QUIT) {
        if (ev.type == CZ_UI_EV_REDRAW) { paint(); continue; }
        if (!cz_ui_key_down(&ev)) continue;
        const int key = ev.key.code;
        if (key == CZ_KEY_ESC) return;
        if (key == CZ_KEY_UP) at = (at + count - 1) % count;
        else if (key == CZ_KEY_DOWN || key == CZ_KEY_TAB) at = (at + 1) % count;
        else if (key == CZ_KEY_ENTER || key == CZ_KEY_SPACE) {
            if (ev.key.action != CZ_KEY_PRESSED) continue;
            if (!items[at]->go()) return;
        } else continue;
        paint();
    }
}
CZ_APP(tour, .title = "Tour", .main = tour_main, .glyph = '?', .color = CZ_RGB(255, 149, 0), .order = 1);
