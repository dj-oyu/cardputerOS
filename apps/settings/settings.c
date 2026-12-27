/* Settings app: main menu, shared helpers and boot-time application of the
 * persisted settings (owner: apps).                                         */
#include "settings.h"
#include <cz/net.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>

/* ------------------------------------------------------------ helpers ---- */
int st_opt_index(const st_opt_t *o, int n, int value)
{
    for (int i = 0; i < n; i++)
        if (o[i].value >= value)
            return i;
    return n - 1;
}

int st_opt_step(const st_opt_t *o, int n, int value, int dir)
{
    int i = st_opt_index(o, n, value);
    if (o[i].value != value && dir > 0)
        return o[i].value;           /* value between options: snap upward */
    i = CZ_CLAMP(i + dir, 0, n - 1);
    return o[i].value;
}

int st_opt_menu(const char *title, const st_opt_t *o, int n, int value)
{
    const char *items[64];
    if (n > 64)
        n = 64;
    for (int i = 0; i < n; i++)
        items[i] = o[i].label;
    int r = ak_menu(title, items, n, st_opt_index(o, n, value));
    return r < 0 ? INT_MIN : o[r].value;
}

void st_set_int(const char *key, int v)
{
    if (cz_setting_set_int(key, v) < 0)
        CZ_LOGW("settings", "cannot store %s", key);
}

void st_set_str(const char *key, const char *v)
{
    if (cz_setting_set(key, v) < 0)
        CZ_LOGW("settings", "cannot store %s", key);
}

/* ---------------------------------------------------------- main menu ---- */
#ifdef CZ_ZCLAW
#include <cz/vfs.h>
#include <cz/speak.h>
#include <cz/zclaw.h>
static const st_opt_t launchers[]={{0,"公式 (upstream)"},{1,"ZClaw"}};
static const char *const keys[]={"zclaw.enabled","zclaw.preview","zclaw.motion"};
static const char *const labels[]={"ZClawを使う","ホームに返信を表示","アバターの動き"};
static const st_opt_t waits[]={{10,"10 s"},{30,"30 s"},{60,"60 s"},{120,"120 s"}};
static const st_opt_t rates[]={{15,"15 fps"},{30,"30 fps"}};
static const st_opt_t skins[]={
#define SKIN_OPTION(id,slug,name) [SKIN_##id]={SKIN_##id,name},
    CZ_ZCLAW_SKINS(SKIN_OPTION)
#undef SKIN_OPTION
};
static const st_opt_t voices[]={{0,"オフ"},{1,"mio"},{2,"yamato"}};
static int voice(void)
{
    const char *v=cz_setting_get("zclaw.voice","");
    return !strcmp(v,"mio")?1:!strcmp(v,"yamato")?2:0;
}
static void set_voice(int i)
{
    if (i==voice()) return;
    st_set_str("zclaw.voice",i?voices[i].label:"");
    if (i) cz_speak("この声で返事を読むね。",voices[i].label);
    else cz_speak_stop();
}
void st_voice_row(ak_page_t *p,int id)
{
    ak_row_t *say=ak_row_add(p,AK_ROW_CHOICE,id,"ZClawの読み上げ");
    say->disabled=!cz_speak_available();
    ak_row_value(say,"%s",say->disabled?"声のモデルなし":voices[voice()].label);
}
void st_voice_adjust(int dir)
{
    if (dir) set_voice(st_opt_step(voices,CZ_ARRAY_SIZE(voices),voice(),dir));
}
int st_voice_menu(void)
{
    int v=st_opt_menu("ZClawの読み上げ",voices,CZ_ARRAY_SIZE(voices),voice());
    if (v!=INT_MIN) set_voice(v);
    return cz_ui_should_quit()?AK_QUIT:AK_STAY;
}
static void info(ak_page_t *p,int id,const char *label,const char *value)
{
    ak_row_t *r=ak_row_add(p,AK_ROW_INFO,id,label);
    r->disabled=true;
    ak_row_value(r,"%s",*value?value:"--");
}
static void ai_build(ak_page_t *p)
{
    const cz_zclaw_state_t *s=cz_zclaw_state();
    ak_page_clear(p);
    ak_row_add(p,AK_ROW_TOGGLE,1,"外部通信")->on=cz_setting_get_int("zclaw.online",1)!=0;
    ak_row_value(ak_row_add(p,AK_ROW_CHOICE,2,"会話の待ち時間"),"%d 秒",cz_zclaw_timeout());
    cz_stat_t st;
    info(p,3,"接続方式",!cz_stat("/sd/zclaw/inference.json",&st)?"推論サーバー":
         cz_stat("/sd/zclaw/config.json",&st)?"未設定":"Webhook");
    info(p,4,"前回の接続先",s->provider);
    info(p,5,"モデル",s->model);
    info(p,6,"処理結果",s->busy?"実行中":s->result);
    char ms[32]="";
    if (!s->busy && *s->result) snprintf(ms,sizeof ms,"%lu ms",(unsigned long)s->elapsed_ms);
    info(p,7,"所要時間",ms);
    ak_row_add(p,AK_ROW_ACTION,8,"会話とファイルの連携を解除")->disabled=s->busy;
    ak_row_add(p,AK_ROW_TOGGLE,9,"会話履歴をSDに保存")->on=cz_setting_get_int("zclaw.history",1)!=0;
}
static void ai_adjust(ak_page_t *p,ak_row_t *r,int dir)
{
    if (r->id==1) st_set_int("zclaw.online",dir?dir>0:!r->on);
    if (r->id==9) st_set_int("zclaw.history",dir?dir>0:!r->on);
    if (r->id==2) st_set_int("zclaw.timeout",st_opt_step(waits,CZ_ARRAY_SIZE(waits),cz_zclaw_timeout(),dir));
}
static int ai_enter(ak_page_t *p,ak_row_t *r)
{
    if (r->id==1 || r->id==9) ai_adjust(p,r,0);
    if (r->id==2) {
        int v=st_opt_menu("Timeout",waits,CZ_ARRAY_SIZE(waits),cz_zclaw_timeout());
        if (v!=INT_MIN) st_set_int("zclaw.timeout",v);
    }
    if (r->id==8 && cz_ui_confirm("ZClaw","下書きと返信も消去しますか？")) cz_zclaw_clear();
    return cz_ui_should_quit()?AK_QUIT:AK_STAY;
}
static void home_build(ak_page_t *p)
{
    ak_page_clear(p);
    int split=cz_zclaw_home();
    ak_row_value(ak_row_add(p,AK_ROW_CHOICE,1,"ランチャー"),"%s",launchers[split].label);
    for (int i=0;i<3;i++) {
        ak_row_t *r=ak_row_add(p, AK_ROW_TOGGLE,i+2,labels[i]);
        if (r->id==3) r->disabled=!split;
        r->on=cz_setting_get_int(keys[i],1)!=0;
    }
    ak_row_value(ak_row_add(p,AK_ROW_CHOICE,8,"スキン"),"%s",skins[cz_zclaw_skin()].label);
    ak_row_value(ak_row_add(p,AK_ROW_CHOICE,9,"全スキンの描画上限"),"%d fps",cz_zclaw_fps());
    st_voice_row(p,10);
    cz_stat_t st;
#ifdef CZ_IME_SKK
    ak_row_t *ime=ak_row_add(p,AK_ROW_INFO,6,"日本語入力");
    ak_row_value(ime,"%s","Ctrl+J");
    ime->disabled=true;
    ak_row_t *dict=ak_row_add(p,AK_ROW_INFO,7,"SKK辞書");
    dict->disabled=true;
    ak_row_value(dict,"%s",cz_stat("/sd/zcode.skk",&st)?"未配置":"SD");
#endif
    ak_row_t *row=ak_row_add(p,AK_ROW_NAV,5,"AI通信");
    ak_row_value(row,"%s",cz_stat(cz_zclaw_entry(),&st)?"SDに未導入":
                 !cz_setting_get_int("zclaw.online",1)?"オフ":"オン");
    row=ak_row_add(p,AK_ROW_NAV,11,"推論サーバー");
    st_infer_summary(row->value,sizeof row->value);
}
static void home_adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    if (r->id==10) st_voice_adjust(dir);
    if (r->id==1 && dir) st_set_int("home.split",dir>0);
    if (r->id>=2 && r->id<=4) st_set_int(keys[r->id-2],dir?dir>0:!r->on);
    if (r->id==8) st_set_int("zclaw.skin",st_opt_step(skins,SKIN_COUNT,cz_zclaw_skin(),dir));
    if (r->id==9) st_set_int("zclaw.fps",st_opt_step(rates,CZ_ARRAY_SIZE(rates),cz_zclaw_fps(),dir));
}
static int home_enter(ak_page_t *p, ak_row_t *r)
{
    if (r->id==1) {
        int v=st_opt_menu("ランチャー",launchers,CZ_ARRAY_SIZE(launchers),cz_zclaw_home());
        if (v!=INT_MIN) st_set_int("home.split",v);
        return AK_STAY;
    }
    if (r->id==9) {
        int v=st_opt_menu("全スキンの描画上限",rates,CZ_ARRAY_SIZE(rates),cz_zclaw_fps());
        if (v!=INT_MIN) st_set_int("zclaw.fps",v);
        return AK_STAY;
    }
    if (r->id==8) {
        int v=st_opt_menu("スキン",skins,SKIN_COUNT,cz_zclaw_skin());
        if (v!=INT_MIN) st_set_int("zclaw.skin",v);
        return AK_STAY;
    }
    if (r->id==5) {
        static ak_page_t ai={.title="ZClaw / API",.hint=ST_HINT_LIST,.tick_ms=2000,
            .build=ai_build,.on_adjust=ai_adjust,.on_enter=ai_enter};
        return ak_page_run(&ai)==AK_QUIT?AK_QUIT:AK_STAY;
    }
    if (r->id==10) return st_voice_menu();
    if (r->id==11) return st_infer_run()==AK_QUIT?AK_QUIT:AK_STAY;
    home_adjust(p,r,0);
    return AK_STAY;
}
static int home_run(void)
{
    static ak_page_t page={.title="Home / ZClaw",.hint=ST_HINT_LIST,.build=home_build,
                           .on_adjust=home_adjust,.on_enter=home_enter};
    return ak_page_run(&page);
}
static void home_summary(char *out,size_t n)
{
    snprintf(out,n,"%s / %s",cz_zclaw_home()?"ZClaw":"公式",cz_zclaw_enabled()?"入":"切");
}
#endif
enum { M_DISPLAY = 1, M_WIFI, M_BT, M_SOUND, M_KEYBOARD, M_TERM, M_SSH, M_POWER, M_TIME, M_STORAGE, M_UPDATE, M_PERMS, M_ABOUT, M_HOME };

static const struct {
    int id, icon;
    const char *label;
    int (*run)(void);
    void (*summary)(char *, size_t);
} entries[] = {
    { M_DISPLAY, AK_IC_DISPLAY, "Display", st_display_run, st_display_summary },
    { M_WIFI, AK_IC_WIFI, "WiFi", st_wifi_run, st_wifi_summary },
    { M_BT, AK_IC_BT, "Bluetooth", st_bt_run, st_bt_summary },
    { M_SOUND, AK_IC_SOUND, "Sound", st_sound_run, st_sound_summary },
    { M_KEYBOARD, AK_IC_KEYBOARD, "Keyboard", st_keyboard_run, st_keyboard_summary },
    { M_TERM, AK_IC_SSH, "Terminal", st_term_run, st_term_summary },
    { M_SSH, AK_IC_KEY, "SSH server", st_ssh_run, st_ssh_summary },
    { M_POWER, AK_IC_POWER, "Power & battery", st_power_run, st_power_summary },
    { M_TIME, AK_IC_CLOCK, "Date & time", st_time_run, st_time_summary },
    { M_STORAGE, AK_IC_STORAGE, "Storage", st_storage_run, st_storage_summary },
#ifdef CZ_ZCLAW
    { M_HOME, AK_IC_DISPLAY, "Home", home_run, home_summary },
#endif
    { M_UPDATE, AK_IC_UP, "Software update", st_update_run, st_update_summary },
    { M_PERMS, AK_IC_KEY, "App permissions", st_perms_run, st_perms_summary },
    { M_ABOUT, AK_IC_INFO, "About", st_about_run, st_about_summary },
};

static void main_build(ak_page_t *p)
{
    ak_page_clear(p);
    for (size_t i = 0; i < CZ_ARRAY_SIZE(entries); i++) {
        ak_row_t *r = ak_row_add(p, AK_ROW_NAV, entries[i].id, entries[i].label);
#ifdef CZ_ZCLAW
        static const char *const ja[]={
            [M_DISPLAY]="画面", [M_WIFI]="Wi-Fi", [M_BT]="Bluetooth", [M_SOUND]="音量",
            [M_KEYBOARD]="キーボード", [M_TERM]="ターミナル", [M_SSH]="SSHサーバー",
            [M_POWER]="電源と電池", [M_TIME]="日付と時刻", [M_STORAGE]="ストレージ",
            [M_UPDATE]="ソフトウェア更新", [M_PERMS]="アプリの権限",
            [M_HOME]="ホームとZClaw", [M_ABOUT]="端末情報"
        };
        snprintf(r->label,sizeof r->label,"%c  %s",entries[i].label[0],ja[r->id]);
#endif
        r->icon = (u8)entries[i].icon;
        entries[i].summary(r->value, sizeof r->value);
    }
}

static int main_enter(ak_page_t *p, ak_row_t *r)
{
    for (size_t i = 0; i < CZ_ARRAY_SIZE(entries); i++)
        if (entries[i].id == r->id) {
            int res = entries[i].run();
            return res == AK_QUIT ? AK_QUIT : AK_STAY;
        }
    return AK_STAY;
}

static ak_page_t main_page = {
    .title = "Settings",
    .hint = "Enter: open   Esc: exit   letter: jump",
    .tick_ms = 2000,
    .build = main_build,
    .on_enter = main_enter,
};

static void settings_main(void *arg)
{
    (void)arg;
    ak_page_run(&main_page);
}

CZ_APP(settings, .title = "Settings", .main = settings_main, .glyph = 'S', .color = CZ_RGB(100, 110, 128),
       .order = 80);
