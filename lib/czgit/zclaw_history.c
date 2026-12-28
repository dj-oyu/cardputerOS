#ifdef CZ_ZCLAW
#include <cz/zclaw.h>
#include <cz/czgit_ui.h>
#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/proc.h>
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
    "CREATE TABLE IF NOT EXISTS task_usage(task INTEGER PRIMARY KEY,input_tokens INTEGER,output_tokens INTEGER);"
    "CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY,task INTEGER,kind INTEGER,"
    "label TEXT,body TEXT,path TEXT DEFAULT '',hash TEXT DEFAULT '',patch TEXT DEFAULT '',stamp INTEGER);"
    "CREATE INDEX IF NOT EXISTS usage_time ON tasks(started);"
    "CREATE INDEX IF NOT EXISTS timeline ON events(task,id);";

/* Persist the split with the existing transaction. Old and total-only rows have no split. */
static bool save_usage(sqlite3 *db,sqlite3_int64 task,int total,int input,int output)
{
    if (total<=0 || input<0 || output<0 || input+output!=total) return true;
    sqlite3_stmt *q=NULL;
    if (sqlite3_prepare_v2(db,"INSERT INTO task_usage VALUES(?,?,?)",-1,&q,NULL)) return false;
    sqlite3_bind_int64(q,1,task);
    sqlite3_bind_int(q,2,input);
    sqlite3_bind_int(q,3,output);
    bool ok=sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok;
}

typedef struct { i64 input,output; unsigned known,missing; } usage_window_t;
static void count_usage(usage_window_t *w,i64 age,int input,int output)
{
    if (age<0 || age>=7*86400) return;
    for (int i=age<86400?0:1;i<2;i++) {
        if (input<0 || output<0 || (!input&&!output)) w[i].missing++;
        else { w[i].input+=input; w[i].output+=output; w[i].known++; }
    }
}

/* Read only on idle transitions and clock ticks. Include buffered turns
 * without forcing an SD flush. Never infer a split from legacy totals. */
const char *cz_zclaw_usage_windows(const chat_turn_t *dirty)
{
    static char buf[160];
    usage_window_t w[2]={0};
    const i64 now=cz_wallclock();
    if (now<=0 || !cz_setting_get_int("zclaw.history",1)) return NULL;
    cz_stat_t st;
    if (cz_stat(HISTORY,&st)!=-CZ_ENOENT) {
        sqlite3 *db=NULL;
        sqlite3_stmt *q=NULL;
        int rc=SQLITE_ERROR;
        cz__vfs_lock();
        if (sqlite3_open_v2(HISTORY,&db,SQLITE_OPEN_READONLY,NULL)==SQLITE_OK) {
            const char *sql="SELECT started,input_tokens,output_tokens FROM tasks "
                "LEFT JOIN task_usage ON task=tasks.id WHERE started>? AND started<=?";
            if (sqlite3_prepare_v2(db,sql,-1,&q,NULL)!=SQLITE_OK)
                sqlite3_prepare_v2(db,"SELECT started,NULL,NULL FROM tasks WHERE started>? AND started<=?",-1,&q,NULL);
            if (q) {
                sqlite3_bind_int64(q,1,now-7*86400);
                sqlite3_bind_int64(q,2,now);
                while ((rc=sqlite3_step(q))==SQLITE_ROW)
                    count_usage(w,now-sqlite3_column_int64(q,0),sqlite3_column_int(q,1),sqlite3_column_int(q,2));
            }
        }
        sqlite3_finalize(q);
        sqlite3_close(db);
        cz__vfs_unlock();
        if (rc!=SQLITE_DONE) return NULL;
    }
    for (const chat_turn_t *t=dirty;t;t=t->next)
        if (t->save) count_usage(w,now-t->stamp,t->input_tokens,t->output_tokens);
    snprintf(buf,sizeof buf,"[%lld,%lld,%u,%u,%lld,%lld,%u,%u]",
        (long long)w[0].input,(long long)w[0].output,w[0].known,w[0].missing,
        (long long)w[1].input,(long long)w[1].output,w[1].known,w[1].missing);
    return buf;
}

static const char *safe(const char *s)
{
    const char *words[]={"api_key","api-key","apikey","authorization","password","secret",
                         "bearer ","access_token","sk-","private key","パスワード"};
    for (const char *p=s; *p; p++)
        for (unsigned i=0;i<sizeof words/sizeof words[0];i++)
            if (!strncasecmp(p,words[i],strlen(words[i]))) return "機密情報を含むため非表示";
    return s;
}

/* A USB reader can keep FatFs from granting write access. Retry only
 * opening the database, never a transaction. Caller holds the VFS lock
 * on entry and on return. Drop both handle and lock before sleeping. */
static int open_history_writer(sqlite3 **db)
{
    unsigned delay=20;
    const u64 deadline=cz_time_ms()+3000;
    for (;;) {
        int rc=sqlite3_open_v2(HISTORY,db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,NULL);
        if (rc!=SQLITE_CANTOPEN && rc!=SQLITE_BUSY && rc!=SQLITE_LOCKED) return rc;
        if (cz_proc_stopping() || cz_time_ms()>=deadline) return rc;
        sqlite3_close(*db);
        *db=NULL;
        cz__vfs_unlock();
        cz_proc_sleep_ms(delay);
        cz__vfs_lock();
        if (cz_proc_stopping()) return SQLITE_INTERRUPT;
        if (delay<160) delay*=2;
    }
}

/* A successful chat already owns both UTF-8 strings. Bind them in place.
 * Failed requests, demo and legacy commands still use a single row pair. */
static bool save_chat(const chat_turn_t *t,const char *model,const char *prompt,bool failed)
{
    const cz_zclaw_state_t *s=cz_zclaw_state();
    sqlite3 *db=NULL;
    sqlite3_stmt *task=NULL,*event=NULL;
    bool saved=false;
    cz__vfs_lock();
    if (open_history_writer(&db) ||
        sqlite3_exec(db,schema,NULL,NULL,NULL) || sqlite3_exec(db,"BEGIN",NULL,NULL,NULL)) goto done;
    if (sqlite3_prepare_v2(db,"INSERT INTO tasks(title,status,started,model,tokens)"
        " VALUES(substr(?,1,96),?,?,?,?)",-1,&task,NULL) ||
        sqlite3_prepare_v2(db,"INSERT INTO events(task,kind,label,body,path,stamp)"
        " VALUES(?,?,?,?,?,?)",-1,&event,NULL)) goto done;
    do {
        if (t && !t->save) { t=t->next; continue; }
        /* The text of a page that was asked about stays off the card. */
        char only[sizeof s->draft];
        if (t && t->shown) snprintf(only,sizeof only,"%.*s",(int)t->shown,t->question);
        const char *question=safe(t?t->shown?only:t->question:prompt);
        const char *reply=safe(t?t->reply:s->reply);
        i64 stamp=t?t->stamp:cz_wallclock();
        sqlite3_bind_text(task,1,question,-1,SQLITE_STATIC);
        sqlite3_bind_int(task,2,failed?2:1);
        sqlite3_bind_int64(task,3,stamp);
        sqlite3_bind_text(task,4,model,-1,SQLITE_STATIC);
        sqlite3_bind_int(task,5,t?t->tokens:s->request_tokens);
        if (sqlite3_step(task)!=SQLITE_DONE || sqlite3_reset(task)) goto done;
        sqlite3_int64 id=sqlite3_last_insert_rowid(db);
        if (!save_usage(db,id,t?t->tokens:s->request_tokens,t?t->input_tokens:s->input_tokens,
                        t?t->output_tokens:s->output_tokens)) goto done;
        for (int i=0;i<2;i++) {
            sqlite3_bind_int64(event,1,id);
            sqlite3_bind_int(event,2,i?(failed?4:1):0);
            sqlite3_bind_text(event,3,i?cz_zclaw_name(t?t->speaker:s->speaker):"依頼",-1,SQLITE_STATIC);
            sqlite3_bind_text(event,4,i?reply:question,-1,SQLITE_STATIC);
            sqlite3_bind_text(event,5,!t&&!strncmp(s->path,"/wt/",4)?s->path:"",-1,SQLITE_STATIC);
            sqlite3_bind_int64(event,6,stamp);
            if (sqlite3_step(event)!=SQLITE_DONE || sqlite3_reset(event)) goto done;
        }
        if (t) t=t->next;
    } while (t);
    saved=!sqlite3_exec(db,"COMMIT",NULL,NULL,NULL);
done:
    sqlite3_finalize(task);
    sqlite3_finalize(event);
    sqlite3_close(db);
    cz__vfs_unlock();
    if (!saved) cz_printk("zclaw: cannot save history\n");
    return saved;
}

bool cz_zclaw_save_turns(const chat_turn_t *first,const char *model)
{
    return first && save_chat(first,model,NULL,false);
}

void cz_zclaw_record(const char *prompt,bool failed)
{
    if (cz_setting_get_int("zclaw.history",1))
        save_chat(NULL,cz_zclaw_state()->model,prompt,failed);
}

/* The agent commits each public tool result before the next inference.
 * Never keep SQLite open during network waits or a TypeScript query. */
int cz_zclaw_event(int task,int kind,const char *label,const char *body,const char *path,
                  const char *patch,const char *model,int tokens,bool finish)
{
    if (!cz_setting_get_int("zclaw.history",1)) return 0;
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
    if (open_history_writer(&db) ||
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
    if (sqlite3_step(q)!=SQLITE_DONE) goto done;
    const cz_zclaw_state_t *s=cz_zclaw_state();
    if (finish && !save_usage(db,task,tokens,s->input_tokens,s->output_tokens)) goto done;
    if (!sqlite3_exec(db,"COMMIT",NULL,NULL,NULL)) result=task;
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
    char speaker[32],label[160],path[CZ_PATH_MAX],hash[65];
    bool patch;
} row_t;
typedef struct {
    row_t rows[PAGE];
    int task,taskpos,pos,filter,count,first;
    char model[64];
    int tokens,input,output;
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
        l->input=-1;
        if (sqlite3_prepare_v2(db,"SELECT input_tokens,output_tokens FROM task_usage WHERE task=?",-1,&q,NULL)==SQLITE_OK) {
            sqlite3_bind_int(q,1,l->task);
            if (sqlite3_step(q)==SQLITE_ROW) {
                l->input=sqlite3_column_int(q,0);
                l->output=sqlite3_column_int(q,1);
            }
        }
        sqlite3_finalize(q);
        q=NULL;
        snprintf(sql,sizeof sql,"SELECT id,kind,CASE WHEN kind IN (0,1) THEN substr(body,1,60) ELSE label END,"
                 "path,hash,length(patch),count(*) OVER(),stamp,label "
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
            if (r->kind==1) strlcpy(r->speaker,col(q,8),sizeof r->speaker);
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
    static const char *kind[]={"依頼","返信","操作","変更","失敗","検証"};
    static const char *state[]={"実行","完了","失敗"};
    char buf[128];
    row_t *sel=&l->rows[l->pos%PAGE];
    cz_gfx_clear(INK);
    cz_gfx_fill_rect(0,0,320,22,BAR);
    if (body) {
        label(6,3,308,patch?"記録時の差分":sel->kind==0?"依頼":*sel->speaker?sel->speaker:sel->label,MINT,BAR);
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
        label(6,3,225,l->task?"ZClaw  /  作業履歴":"ZClaw  /  タスク一覧",CZ_WHITE,BAR);
        snprintf(buf,sizeof buf,"%d / %d",l->count?l->pos+1:0,l->count);
        label(234,3,84,buf,MINT,BAR);
        if (l->task) {
            snprintf(buf,sizeof buf,"#%d  %s",l->task,l->model);
            label(6,24,l->input>=0?74:159,buf,MUTED,INK);
            if (l->input>=0) {
                snprintf(buf,sizeof buf,"in %d out %d",l->input,l->output);
                label(82,24,164,buf,MUTED,INK);
            } else if (l->tokens) {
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
            int width=*r->speaker?CZ_CLAMP(cz_gfx_text_width(r->speaker,&cz_font_8x16),39,96):39;
            const char *tag=*r->speaker?r->speaker:l->task?kind[CZ_CLAMP(k,0,5)]:state[CZ_CLAMP(k,0,2)];
            label(6,y+2,width,tag,active?INK:accent,bg);
            const char *title=r->label;
            if (l->task && k==3 && *r->path) {
                const char *leaf=strrchr(r->path,'/');
                title=leaf?leaf+1:r->path;
            } else if (!l->task && !strncmp(title,"/dev ",5)) {
                const char *request=strchr(title,'\n');
                title=request && request[1]?request+1:title+5;
            }
            label(10+width,y+2,l->task?255-width:168,title,fg,bg);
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

bool cz_zclaw_history(void)
{
    if (!cz_zclaw_state()->busy && !cz_zclaw_flush())
        cz_ui_toast("履歴の保存に失敗しました",1200);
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
                    if (cz_zcode_from_zclaw(r->path)) cz_ui_toast("ZCodeを開けません",1200);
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
