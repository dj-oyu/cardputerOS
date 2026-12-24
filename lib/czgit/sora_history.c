#ifdef CZ_ZCLAW
#include <cz/zclaw.h>
#include <cz/czgit_ui.h>
#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/mem.h>
#include <cz/ui.h>
#include <cz/utf8.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* Same serialization as czgitfs (SQLite is built with THREADSAFE=0).
 * Never wait for keyboard input with a DB handle or VFS lock held. */
extern void cz__vfs_lock(void);
extern void cz__vfs_unlock(void);
#define HISTORY "/sd/zclaw/history.db"
#define INK CZ_RGB(12,22,33)
#define BAR CZ_RGB(24,49,67)
#define MINT CZ_RGB(120,235,202)
#define MUTED CZ_RGB(153,185,205)
#define PAGE 5
static const char schema[] =
    "CREATE TABLE IF NOT EXISTS tasks(id INTEGER PRIMARY KEY,title TEXT,status INTEGER,"
    "started INTEGER,model TEXT DEFAULT '',tokens INTEGER DEFAULT 0);"
    "CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY,task INTEGER,kind INTEGER,"
    "label TEXT,body TEXT,path TEXT DEFAULT '',hash TEXT DEFAULT '',patch TEXT DEFAULT '',stamp INTEGER);"
    "CREATE INDEX IF NOT EXISTS timeline ON events(task,id);";

static const char *safe(const char *s)
{
    const char *words[]={"api_key","api-key","apikey","authorization","password","secret",
                         "bearer ","access_token","sk-","private key","パスワード"};
    for (const char *p=s; *p; p++)
        for (unsigned i=0;i<sizeof words/sizeof words[0];i++)
            if (!strncasecmp(p,words[i],strlen(words[i]))) return "機密情報を含むため非表示";
    return s;
}

void cz_sora_record(const char *prompt, bool failed)
{
    if (!cz_setting_get_int("sora.history",1)) return;
    const cz_sora_state_t *s=cz_sora_state();
    sqlite3 *db=NULL;
    sqlite3_stmt *q=NULL;
    bool saved=false;
    i64 now=cz_wallclock();
    cz__vfs_lock();
    if (sqlite3_open_v2(HISTORY,&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,NULL) ||
        sqlite3_exec(db,schema,NULL,NULL,NULL) || sqlite3_exec(db,"BEGIN",NULL,NULL,NULL)) goto done;
    if (sqlite3_prepare_v2(db,"INSERT INTO tasks(title,status,started,model) VALUES(?,?,?,?)",-1,&q,NULL)) goto done;
    sqlite3_bind_text(q,1,safe(prompt),-1,SQLITE_STATIC);
    sqlite3_bind_int(q,2,failed?2:1);
    sqlite3_bind_int64(q,3,now);
    sqlite3_bind_text(q,4,s->model,-1,SQLITE_STATIC);
    if (sqlite3_step(q)!=SQLITE_DONE) goto done;
    sqlite3_int64 id=sqlite3_last_insert_rowid(db);
    sqlite3_finalize(q);
    q=NULL;
    if (sqlite3_prepare_v2(db,"INSERT INTO events(task,kind,label,body,path,stamp) VALUES(?,?,?,?,?,?)",-1,&q,NULL)) goto done;
    for (int i=0;i<2;i++) {
        sqlite3_bind_int64(q,1,id);
        sqlite3_bind_int(q,2,i?(failed?4:1):0);
        sqlite3_bind_text(q,3,i?"ソラ":"依頼",-1,SQLITE_STATIC);
        sqlite3_bind_text(q,4,safe(i?s->reply:prompt),-1,SQLITE_STATIC);
        sqlite3_bind_text(q,5,!strncmp(s->path,"/wt/",4)?s->path:"",-1,SQLITE_STATIC);
        sqlite3_bind_int64(q,6,now);
        if (sqlite3_step(q)!=SQLITE_DONE || sqlite3_reset(q)) goto done;
    }
    saved=!sqlite3_exec(db,"COMMIT",NULL,NULL,NULL);
done:
    sqlite3_finalize(q);
    sqlite3_close(db);
    cz__vfs_unlock();
    if (!saved) cz_printk("sora: cannot save history\n");
}

/* The agent commits each public tool result before the next inference.
 * Never keep SQLite open during network waits or a TypeScript query. */
int cz_sora_event(int task,int kind,const char *label,const char *body,const char *path,
                  const char *patch,const char *model,int tokens,bool finish)
{
    if (!cz_setting_get_int("sora.history",1)) return 0;
    sqlite3 *db=NULL;
    sqlite3_stmt *q=NULL;
    int result=-1;
    char hex[65]="";
    i64 now=cz_wallclock();
    if (*path) {
        char *src=NULL;
        size_t n=0;
        if (!cz_read_file(path,&src,&n)) {
            u8 digest[32];
            cz_sha256(src,n,digest);
            cz_free(src);
            for (int i=0;i<32;i++) snprintf(hex+2*i,3,"%02x",digest[i]);
        }
    }
    cz__vfs_lock();
    if (sqlite3_open_v2(HISTORY,&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,NULL) ||
        (!task && sqlite3_exec(db,schema,NULL,NULL,NULL)) ||
        sqlite3_exec(db,"BEGIN",NULL,NULL,NULL)) goto done;
    if (!task) {
        if (sqlite3_prepare_v2(db,"INSERT INTO tasks(title,status,started) VALUES(?,0,?)",-1,&q,NULL)) goto done;
        sqlite3_bind_text(q,1,safe(body),-1,SQLITE_STATIC);
        sqlite3_bind_int64(q,2,now);
        if (sqlite3_step(q)!=SQLITE_DONE) goto done;
        task=(int)sqlite3_last_insert_rowid(db);
        sqlite3_finalize(q);
        q=NULL;
    }
    if (sqlite3_prepare_v2(db,"INSERT INTO events(task,kind,label,body,path,hash,patch,stamp)"
                           " VALUES(?,?,?,?,?,?,?,?)",-1,&q,NULL)) goto done;
    sqlite3_bind_int(q,1,task);
    sqlite3_bind_int(q,2,kind);
    sqlite3_bind_text(q,3,safe(label),-1,SQLITE_STATIC);
    sqlite3_bind_text(q,4,safe(body),-1,SQLITE_STATIC);
    sqlite3_bind_text(q,5,path,-1,SQLITE_STATIC);
    sqlite3_bind_text(q,6,hex,-1,SQLITE_STATIC);
    sqlite3_bind_text(q,7,safe(patch),-1,SQLITE_STATIC);
    sqlite3_bind_int64(q,8,now);
    if (sqlite3_step(q)!=SQLITE_DONE) goto done;
    sqlite3_finalize(q);
    q=NULL;
    if (sqlite3_prepare_v2(db,"UPDATE tasks SET model=?,tokens=?,status=? WHERE id=?",-1,&q,NULL)) goto done;
    sqlite3_bind_text(q,1,safe(model),-1,SQLITE_STATIC);
    sqlite3_bind_int(q,2,tokens);
    sqlite3_bind_int(q,3,finish?(kind==4?2:1):0);
    sqlite3_bind_int(q,4,task);
    if (sqlite3_step(q)==SQLITE_DONE && !sqlite3_exec(db,"COMMIT",NULL,NULL,NULL)) result=task;
done:
    sqlite3_finalize(q);
    sqlite3_close(db);
    cz__vfs_unlock();
    return result;
}

typedef struct {
    int id,kind,tokens;
    time_t stamp;
    char model[64];
    char label[160],path[CZ_PATH_MAX],hash[65];
    bool patch;
} row_t;
typedef struct {
    row_t rows[PAGE];
    int task,taskpos,pos,filter,count,first;
    char model[64];
    int tokens;
} list_t;

static const char *col(sqlite3_stmt *q,int i)
{
    const unsigned char *v=sqlite3_column_text(q,i);
    return v?(const char *)v:"";
}
static bool load(list_t *l)
{
    static const char *filters[]={""," AND kind IN (0,1)"," AND kind=3"," AND kind IN (4,5)"};
    sqlite3 *db=NULL;
    sqlite3_stmt *q=NULL;
    bool ok=false;
    char sql[420];
    l->count=0;
    l->first=l->pos/PAGE*PAGE;
    memset(l->rows,0,sizeof l->rows);
    cz__vfs_lock();
    if (sqlite3_open_v2(HISTORY,&db,SQLITE_OPEN_READONLY,NULL)) goto done;
    if (l->task) {
        snprintf(sql,sizeof sql,"SELECT id,kind,CASE WHEN kind IN (0,1) THEN substr(body,1,60) ELSE label END,"
                 "path,hash,length(patch),count(*) OVER(),stamp "
                 "FROM events WHERE task=?%s ORDER BY id LIMIT 5 OFFSET ?",filters[l->filter]);
    } else {
        strlcpy(sql,"SELECT id,status,title,model,tokens,started,count(*) OVER() "
                "FROM tasks ORDER BY id DESC LIMIT 5 OFFSET ?",sizeof sql);
    }
    if (sqlite3_prepare_v2(db,sql,-1,&q,NULL)) goto done;
    if (l->task) sqlite3_bind_int(q,1,l->task);
    sqlite3_bind_int(q,l->task?2:1,l->first);
    for (int i=0;i<PAGE && sqlite3_step(q)==SQLITE_ROW;i++) {
        row_t *r=&l->rows[i];
        r->id=sqlite3_column_int(q,0);
        r->kind=sqlite3_column_int(q,1);
        strlcpy(r->label,col(q,2),sizeof r->label);
        l->count=sqlite3_column_int(q,6);
        r->stamp=sqlite3_column_int64(q,l->task?7:5);
        if (l->task) {
            strlcpy(r->path,col(q,3),sizeof r->path);
            strlcpy(r->hash,col(q,4),sizeof r->hash);
            r->patch=sqlite3_column_int(q,5)>0;
        } else {
            strlcpy(r->model,col(q,3),sizeof r->model);
            r->tokens=sqlite3_column_int(q,4);
        }
    }
    ok=true;
done:
    sqlite3_finalize(q);
    sqlite3_close(db);
    cz__vfs_unlock();
    return ok;
}

static char *detail(int id,bool patch)
{
    sqlite3 *db=NULL;
    sqlite3_stmt *q=NULL;
    char *text=NULL;
    cz__vfs_lock();
    if (!sqlite3_open_v2(HISTORY,&db,SQLITE_OPEN_READONLY,NULL) &&
        !sqlite3_prepare_v2(db,"SELECT body,patch FROM events WHERE id=?",-1,&q,NULL)) {
        sqlite3_bind_int(q,1,id);
        if (sqlite3_step(q)==SQLITE_ROW) {
            const char *s=col(q,patch?1:0);
            size_t n=strlen(s);
            if (n<=262144 && (text=cz_malloc(n+1))) memcpy(text,s,n+1);
        }
    }
    sqlite3_finalize(q);
    sqlite3_close(db);
    cz__vfs_unlock();
    return text;
}

static void label(int x,int y,int w,const char *s,u16 fg,u16 bg)
{
    cz_gfx_text_fit(x,y,s,w,&cz_font_8x16,fg,bg);
}

static bool paint(list_t *l,const char *body,int top,bool patch)
{
    bool more=false;
    static const char *filter[]={"全件","会話","変更","検証"};
    static const char *kind[]={"依頼","ソラ","操作","変更","失敗","成功"};
    static const char *state[]={"実行","完了","失敗"};
    char buf[128];
    row_t *sel=&l->rows[l->pos%PAGE];
    cz_gfx_clear(INK);
    cz_gfx_fill_rect(0,0,320,22,BAR);
    if (body) {
        label(6,3,308,patch?"記録時の差分":sel->kind==0?"依頼":sel->kind==1?"ソラ":sel->label,MINT,BAR);
        const char *p=body;
        int line=0;
        while (*p && line<top+8) {
            const char *start=p;
            int width=0;
            while (*p && *p!='\n') {
                const char *next=p;
                cz_utf8_next(&next);
                width+=cz_gfx_text_width_n(p,next-p,&cz_font_8x16);
                if (width>306) break;
                p=next;
            }
            if (line>=top) cz_gfx_text_n(6,23+16*(line-top),start,p-start,&cz_font_8x16,
                 patch && *start=='+'?MINT:patch && *start=='-'?CZ_RGB(255,156,137):CZ_WHITE,INK);
            if (*p=='\n') p++;
            line++;
        }
        more=*p!=0;
        if (more) cz_gfx_fill_rect(316,143,3,6,MINT);
    } else {
        label(6,3,225,l->task?"ソラ  /  作業履歴":"ソラ  /  タスク一覧",CZ_WHITE,BAR);
        snprintf(buf,sizeof buf,"%d / %d",l->count?l->pos+1:0,l->count);
        label(234,3,84,buf,MINT,BAR);
        if (l->task) {
            snprintf(buf,sizeof buf,"#%d  %s",l->task,l->model);
            label(6,24,159,buf,MUTED,INK);
            if (l->tokens) {
                snprintf(buf,sizeof buf,"%d tok",l->tokens);
                label(169,24,78,buf,MUTED,INK);
            }
            label(248,24,70,filter[l->filter],MINT,INK);
        } else label(6,24,309,"新しい順   Enter で開く",MUTED,INK);
        if (!l->count) label(18,72,288,"履歴はありません",MUTED,INK);
        for (int i=0;i<PAGE && i+l->first<l->count;i++) {
            row_t *r=&l->rows[i];
            int k=r->kind,y=42+21*i;
            bool active=r==sel;
            u16 bg=active?MINT:INK, fg=active?INK:CZ_WHITE;
            bool bad=l->task?k==4:k==2;
            u16 accent=bad?CZ_RGB(255,148,129):l->task&&k==3?CZ_RGB(255,205,123):MINT;
            if (active) cz_gfx_fill_rect(0,y,320,21,bg);
            label(6,y+2,39,l->task?kind[CZ_CLAMP(k,0,5)]:state[CZ_CLAMP(k,0,2)],active?INK:accent,bg);
            const char *title=r->label;
            if (l->task && k==3 && *r->path) {
                const char *leaf=strrchr(r->path,'/');
                title=leaf?leaf+1:r->path;
            } else if (!l->task && !strncmp(title,"/dev ",5)) {
                const char *request=strchr(title,'\n');
                title=request && request[1]?request+1:title+5;
            }
            label(49,y+2,l->task?216:168,title,fg,bg);
            struct tm tm;
            if (r->stamp>0 && localtime_r(&r->stamp,&tm)) {
                strftime(buf,sizeof buf,l->task?"%H:%M":"%m/%d %H:%M",&tm);
                label(l->task?273:225,y+2,l->task?44:92,buf,active?INK:MUTED,bg);
            }
        }
    }
    cz_gfx_fill_rect(0,150,320,20,BAR);
    label(5,152,310,patch?"記録  上下 移動  Esc 戻る":
          sel->patch?"K 記録  Ctrl+K 現在  Ctrl+O 編集":
          body?"上下 移動  Esc 戻る":l->task?"左右 絞込  Enter 詳細  Esc 戻る":"Enter 履歴  Esc 戻る",MUTED,BAR);
    cz_gfx_present();
    return more;
}

static bool current(row_t *r)
{
    const char *p=r->path;
    if (strncmp(p,"/wt/",4) || strstr(p,"..") || !strchr(p+4,'/')) return false;
    if (!*r->hash) return true;
    char *s=NULL;
    size_t n=0;
    cz_stat_t st;
    if (cz_stat(p,&st) || st.size>16384 || cz_read_file(p,&s,&n)) return false;
    u8 digest[32];
    cz_sha256(s,n,digest);
    cz_free(s);
    char hex[65];
    for (int i=0;i<32;i++) snprintf(hex+2*i,3,"%02x",digest[i]);
    return !strcmp(hex,r->hash);
}

bool cz_sora_history(void)
{
    list_t *l=cz_malloc(sizeof *l);
    if (!l) return false;
    memset(l,0,sizeof *l);
    bool quit=false,patch=false,refresh=true;
    char *body=NULL;
    int top=0;
    while (!quit) {
        if (refresh) { load(l); refresh=false; }
        bool more=paint(l,body,top,patch);
        cz_ui_event_t e;
        if (cz_ui_get_event(&e,-1)==CZ_UI_EV_QUIT) { quit=true; break; }
        if (!cz_ui_key_down(&e)) continue;
        int key=e.key.code;
        row_t *r=&l->rows[l->pos%PAGE];
        if (key==CZ_KEY_ESC) {
            if (body) { cz_free(body); body=NULL; patch=false; }
            else if (l->task) { l->task=0; l->pos=l->taskpos; refresh=true; }
            else break;
        } else if (l->task && !body && (key==CZ_KEY_LEFT || key==CZ_KEY_RIGHT)) {
            l->filter=(l->filter+(key==CZ_KEY_RIGHT?1:3))%4;
            l->pos=0; refresh=true;
        } else if (key==CZ_KEY_UP || key==CZ_KEY_DOWN) {
            int d=key==CZ_KEY_UP?-1:1;
            if (body) {
                if ((d>0 && more) || (d<0 && top)) top+=d;
            }
            else if (l->count) {
                l->pos=CZ_CLAMP(l->pos+d,0,l->count-1);
                refresh=l->pos/PAGE!=l->first/PAGE;
            }
        } else if (!l->count) continue;
        else if (key==CZ_KEY_ENTER && !body) {
            if (!l->task) {
                l->taskpos=l->pos; l->task=r->id; l->filter=l->pos=0;
                strlcpy(l->model,r->model,sizeof l->model);
                l->tokens=r->tokens;
                refresh=true;
            } else { body=detail(r->id,false); top=0; }
        } else if (l->task && (key==CZ_KEY_K || key==CZ_KEY_O) && *r->path) {
            if (key==CZ_KEY_K && !(e.key.mods&CZ_MOD_CTRL) && r->patch) {
                cz_free(body); patch=true; body=detail(r->id,true); top=0;
            } else if (e.key.mods&CZ_MOD_CTRL) {
                if (!current(r)) { cz_ui_toast("現在の版が異なります",1200); continue; }
                if (key==CZ_KEY_K) quit=czgit_ui_file(r->path,NULL,NULL)==CZ_GIT_QUIT;
                else {
                    static char opening[CZ_PATH_MAX];
                    strlcpy(opening,r->path,sizeof opening);
                    if (cz_app_launch("zcode",opening)) cz_ui_toast("ZCodeを開けません",1200);
                    else quit=true;
                }
            }
        }
    }
    cz_free(body);
    cz_free(l);
    return quit;
}
#endif
