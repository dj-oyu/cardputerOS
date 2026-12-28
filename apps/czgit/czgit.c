#ifdef CZ_CZGIT
#include <cz/crypto.h>
#include <cz/czgit_net.h>
#include <cz/czgit_ui.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/ui.h>
#include <cz/utf8.h>
#include <stdio.h>
#include <string.h>

#define BG CZ_RGB(11,20,26)
#define BAR CZ_RGB(25,39,49)
#define INK CZ_RGB(245,247,245)
#define SUB CZ_RGB(175,196,208)
#define SEL CZ_RGB(36,60,72)
#define GOLD CZ_RGB(255,206,121)
#define GREEN CZ_RGB(143,243,191)
#define RED CZ_RGB(255,166,150)
static const u16 colors[] = {GREEN, CZ_RGB(193,190,255), SUB, GOLD};

enum screen { REPOS, HOME, SUMMARY, HISTORY, MESSAGE, READER, PICK, DIFF, CHECKS, INDEX_MENU, INDEX_PAGE,
              REPLAY_PICK, SHELF, SHELF_ACTION, CONFLICT, CHOOSE, PLAN, PLAN_EDIT, REMOTE_LOG };
typedef struct {
    enum screen screen;
    int branch, option, cursor, anchor, action, slot, shelf_option;
    int choice, plan_row;
    int item, work_row, source;
    bool from_commit;
    char onto[65];
    bool reversed;
    czgit_history_t h, window;
    char anchor_oid[65];
    czgit_request_t request;
    czgit_reply_t reply;
    int line, lines, pages;
    int *offsets;
    unsigned short starts[CZGIT_PAGE + 1];
    char repo[CZGIT_REPO], repos[CZGIT_REPOS][CZGIT_REPO];
    int nrepos, repo_row;
    char net_branch[128];
    bool net_cr, net_done, net_key, quit, lost;
} browser_t;

static int ask(browser_t *b, czgit_request_t *q, czgit_reply_t *out)
{
    strcpy(q->repo,b->repo);
    return czgit_read(q,out);
}

static const char *repo_title(const char *repo) { return *repo ? repo : CZGIT_LOCAL; }

static void cells(int x, int y, int width, const char *s, const char *end, u16 color)
{
    int limit=x+width;
    while (s<end && *s && *s!='\n' && *s!='\r') {
        u32 cp=cz_utf8_next(&s);
        /* The exported 8x16 font includes the Japanese fallback chain. */
        const cz_font_t *font=cp>255 ? &cz_font_8x16 : &cz_font_6x8;
        if (cp=='\t') cp=' ';
        int advance=cz_font_advance(font,cp);
        if (x+advance>limit) break;
        cz_gfx_glyph(x,y+(8-font->height)/2,cp,font,color,color);
        x+=advance;
    }
}

static void text(int x, int y, int width, const char *s, u16 color)
{
    cells(x,y,width,s,s+strlen(s),color);
}

static void arrow(int x, int y, int direction)
{
    cz_gfx_line(x,y-5,x+direction*5,y,GREEN);
    cz_gfx_line(x,y+5,x+direction*5,y,GREEN);
}

static void header(const char *title, const char *right)
{
    cz_gfx_fill_rect(0,0,320,26,BAR);
    arrow(13,13,-1);
    int x = cz_gfx_text_right(310,8,right,&cz_font_6x8,SUB,SUB);
    text(24,8,x-28,title,GREEN);
}

static void label(int x,int y,int width,const char *s,u16 color)
{
    cz_gfx_text_fit(x,y,s,width,&cz_font_8x16,color,color);
}

static void focus(int y,int h,u16 color)
{
    cz_gfx_fill_rect(4,y,312,h,SEL);
    cz_gfx_fill_rect(4,y,3,h,color);
    arrow(302,y+h/2,1);
}

static void branch_status(int x, int y, const czgit_tip_t *tip)
{
    char path[64];
    if (*tip->tree) {
        snprintf(path,sizeof path,CZGIT_ROOT "%s",tip->tree);
        text(x,y,280,path,SUB);
    } else text(x,y,280,*tip->summary ? tip->summary : "検証記録なし",SUB);
}

/* The repositories, then what makes a new one. */
static void repositories(browser_t *b)
{
    header("czgit","");
    int first=b->repo_row>5 ? b->repo_row-5 : 0;
    for (int i=first;i<b->nrepos+2 && i<first+6;i++) {
        int y=28+23*(i-first);
        if (i==b->repo_row) focus(y,22,i<b->nrepos ? GREEN : GOLD);
        if (i<b->nrepos) label(14,y+3,270,repo_title(b->repos[i]),INK);
        else label(14,y+3,270,i==b->nrepos ? "リポジトリをクローン" : "リポジトリを新規作成",GOLD);
    }
}

static void dashboard(browser_t *b)
{
    int first=b->branch>2 ? b->branch-2 : 0;
    for (int i=first; i<b->h.branches && i<first+3; i++) {
        const czgit_tip_t *tip = &b->h.tips[i];
        const czgit_revision_t *r = &b->h.items[tip->rev];
        int y = 2+(i-first)*56;
        if (i == b->branch) {
            cz_gfx_fill_rect(5,y,310,53,SEL);
            arrow(302,y+26,1);
        }
        cz_gfx_fill_rect(5,y,3,53,colors[r->lane]);
        cz_gfx_text_fit(15,y+2,tip->name,190,&cz_font_8x16,colors[r->lane],colors[r->lane]);
        text(223,y+6,90,r->stamp+5,SUB);
        label(15,y+17,280,r->title,INK);
        branch_status(15,y+38,tip);
    }
}

static void summary(browser_t *b)
{
    const czgit_tip_t *tip = &b->h.tips[b->branch];
    const czgit_revision_t *r = &b->h.items[tip->rev];
    header(tip->name,r->stamp);
    label(11,b->h.writable?27:37,300,r->title,INK);
    branch_status(11,b->h.writable?48:63,tip);
    if (b->h.writable) {
        static const char *items[]={"変更履歴","実行ログ","ファイルをコミット","ブランチを作成","チェックアウト",
                                    "ブランチ名を変更","ブランチを削除",
                                    "リモートから取り込む","リモートへ送る","リポジトリを削除"};
        int first=b->option<=4 ? 0 : b->option-4;
        for (int i=first;i<first+5;i++) {
            int y=62+21*(i-first);
            bool remove=i==6 || (i==4 && *tip->tree);
            if (i==b->option) focus(y,21,remove ? RED : GREEN);
            const char *name=i==4 && *tip->tree ? "作業フォルダを削除" :
                             i==1 && *tip->tree ? "作業中の変更" : items[i];
            label(14,y+2,205,name,remove ? RED : INK);
            if (i==0) text(223,y+6,72,"czgit log",SUB);
            if (i>=7) text(223,y+6,72,i==7 ? "git pull" : i==8 ? "git push" : "git repo remove",SUB);
            if (i==1 && *tip->tree) text(205,y+6,90,"czgit status",SUB);
        }
        return;
    }
    cz_gfx_fill_rect(5,100+32*b->option,310,30,SEL);
    text(14,110,250,"変更履歴",INK);
    text(14,142,250,"実行ログ",INK);
    arrow(300,115+32*b->option,1);
}

static int lane(const czgit_revision_t *r) { return 10+13*r->lane; }

static const czgit_revision_t *selected(browser_t *b)
{
    return &b->window.items[b->cursor-b->window.start];
}

/* Keep two rows of context on each side as the viewport crosses a page. */
static bool seek_row(browser_t *b, int pos)
{
    if (pos<0 || pos>=b->h.total) return false;
    czgit_history_t *w=&b->window;
    if (!w->count || (w->start && pos<w->start+2) ||
        (w->start+w->count<b->h.total && pos>=w->start+w->count-2)) {
        int start=pos-CZGIT_WINDOW/2;
        if (start>b->h.total-CZGIT_WINDOW) start=b->h.total-CZGIT_WINDOW;
        czgit_request_t q={.op=CZGIT_WALK,.offset=start>0?start:0};
        strcpy(q.oid,b->h.newest);
        if (ask(b,&q,&b->reply) || b->reply.history.total!=b->h.total) {
            cz_ui_toast("History changed. Reopen czgit",2200);
            b->screen=HOME;
            return false;
        }
        *w=b->reply.history;
    }
    b->cursor=pos;
    return true;
}

/* IDs are shared with the existing plan, stash and resolution handlers. */
enum action {
    STATUS, UNSTAGED, STAGED, ADD, UNSTAGE, COMMIT, STASH, STASH_ALL, STASH_LIST,
    REVERT, CHERRY, MERGE, RESOLVE, REBASE, INTERACTIVE, ONTO, RESUME, MERGES,
    EDIT_MERGES, ONTO_MERGES, COMPARE, BRANCH, TAG, REFLOG
};

static void graph(browser_t *b)
{
    char buf[64];
    czgit_history_t *w=&b->window;
    bool pick = b->screen == PICK;
    snprintf(buf,sizeof buf,"%d / %d",b->cursor+1,b->h.total);
    char title[160];
    const char *branch=b->h.tips[b->branch].name;
    bool boundary=b->screen==REPLAY_PICK;
    if (boundary) snprintf(title,sizeof title,"upstream   --onto %.10s",b->onto);
    else if (pick) snprintf(title,sizeof title,"%s diff   %.10s",b->h.writable?"czgit":"git",b->anchor_oid);
    else if (b->h.writable) snprintf(title,sizeof title,"czgit log  全ブランチ   /  %.24s",branch);
    else strcpy(title,"git log   収録ブランチ");
    header(title,buf);
    int pitch=pick || boundary ? 30 : 36;
    int row=b->cursor-w->start;
    int top = row-2;
    if (top+4 > w->count) top=w->count-4;
    if (top<0) top=0;
    cz_gfx_fill_rect(0,26+pitch*(row-top),320,pitch,SEL);
    cz_rect_t clip = cz_rect_xywh(0,26,320,pitch*4);
    cz_gfx_set_clip(&clip);
    for (int i=0; i<w->count; i++) {
        const czgit_revision_t *r=&w->items[i];
        for (int j=i+1; j<w->count; j++) {
            if (!(r->parents & (1u<<j))) continue;
            int start=26+pitch/2+pitch*(i-top), end=26+pitch/2+pitch*(j-top);
            const czgit_revision_t *p=&w->items[j];
            /* A second parent leaves the merge node immediately. Drawing
             * down the first lane would connect it to unrelated commits. */
            if (p->pos!=r->parent) {
                cz_gfx_line(lane(r),start,lane(p),start+18,colors[p->lane]);
                cz_gfx_line(lane(p),start+18,lane(p),end,colors[p->lane]);
            } else {
                cz_gfx_line(lane(r),start,lane(r),end-18,colors[r->lane]);
                cz_gfx_line(lane(r),end-18,lane(p),end,colors[r->lane]);
            }
        }
    }
    for (int i=top; i<top+4 && i<w->count; i++) {
        const czgit_revision_t *r=&w->items[i];
        int y=26+pitch*(i-top);
        if (pick && r->pos==b->anchor) cz_gfx_fill_rect(lane(r)-5,y+10,11,11,GOLD);
        else cz_gfx_circle(lane(r),y+pitch/2,4,colors[r->lane],true);
        if (i==row) {
            cz_gfx_circle(lane(r),y+pitch/2,2,BG,true);
            arrow(302,y+pitch/2,1);
        }
        snprintf(buf,sizeof buf,"%.10s",r->oid);
        text(60,y+2,65,buf,GOLD);
        int x=126;
        for (int k=0;k<b->h.branches && x<212;k++) {
            if (b->h.items[b->h.tips[k].rev].pos==r->pos) {
                text(x,y+2,214-x,b->h.tips[k].name,colors[r->lane]);
                x+=cz_gfx_text_width(b->h.tips[k].name,&cz_font_6x8)+6;
            }
        }
        text(224,y+2,75,r->stamp+5,SUB);
        label(60,y+pitch-18,237,r->title,INK);
    }
    cz_gfx_set_clip(NULL);
    if (boundary) snprintf(buf,sizeof buf,"czgit rebase -i %s--onto %.10s %.10s",
                           b->action==ONTO_MERGES ? "-r " : "",b->onto,selected(b)->oid);
    else if (!pick) return;
    else if (b->anchor==b->cursor) strcpy(buf,"同じコミット");
    else snprintf(buf,sizeof buf,"%s diff %.10s %.10s",b->h.writable?"czgit":"git",selected(b)->oid,b->anchor_oid);
    text(10,154,300,buf,GOLD);
}

static void wrap(browser_t *b)
{
    b->lines=b->line=0;
    const char *start=b->reply.text, *p=start;
    while (*p) {
        b->starts[b->lines++]=p-start;
        int w=0;
        while (*p && *p!='\n') {
            const char *next=p;
            u32 cp=cz_utf8_next(&next);
            w+=cp>255 ? 12 : 6;
            if (w>300) break;
            p=next;
        }
        if (*p=='\n') p++;
    }
    b->starts[b->lines]=p-start;
}

static void read_page(browser_t *b, int offset)
{
    b->request.offset=offset;
    b->lines=b->line=0;
    if (!ask(b,&b->request,&b->reply)) wrap(b);
}

static void open_text(browser_t *b, enum screen screen)
{
    b->screen=screen;
    b->pages=0;
    b->request=(czgit_request_t){0};
    b->request.op=screen==DIFF ? CZGIT_DIFF : screen==MESSAGE ? CZGIT_MESSAGE : CZGIT_CHECKS;
    const char *oid=selected(b)->oid;
    strcpy(b->request.oid,screen==DIFF && b->reversed ? b->anchor_oid : oid);
    if (screen==DIFF) strcpy(b->request.other,b->reversed ? oid : b->anchor_oid);
    read_page(b,0);
}

static void scroll(browser_t *b, int step)
{
    if (b->reply.error[0]) return;
    if (step<0 && b->line>0) b->line--;
    else if (step<0 && b->pages) {
        read_page(b,b->offsets[--b->pages]);
        b->line=b->lines>7 ? b->lines-7 : 0;
    } else if (step>0 && b->line+7<b->lines) b->line++;
    else if (step>0 && b->reply.more) {
        int *next=cz_realloc(b->offsets,(b->pages+1)*sizeof(int));
        if (!next) {
            strcpy(b->reply.error,"Out of memory");
            return;
        }
        b->offsets=next;
        b->offsets[b->pages++]=b->request.offset;
        read_page(b,b->request.offset+b->starts[b->lines]);
    }
}

static const char *const actions[]={
    "czgit status", "czgit diff", "czgit diff --cached",
    "czgit add", "czgit restore --staged", "czgit commit -m",
    "czgit stash push", "czgit stash push -u", "czgit stash list",
    "czgit revert", "czgit cherry-pick", "czgit merge", "czgit resolve", "czgit rebase",
    "czgit rebase -i", "czgit rebase -i --onto", "czgit rebase --edit-todo",
    "czgit rebase --rebase-merges", "czgit rebase -i --rebase-merges",
    "czgit rebase -i -r --onto","czgit diff","czgit branch","czgit tag","czgit reflog"
};

static int commit_items(browser_t *b,int ids[16])
{
    int n=0;
    if (b->h.total>1) ids[n++]=COMPARE;
    ids[n++]=BRANCH;
    ids[n++]=TAG;
    const czgit_tip_t *tip=&b->h.tips[b->branch];
    const czgit_revision_t *rev=selected(b);
    bool current=b->h.items[tip->rev].pos==b->cursor;
    if (*tip->tree) {
        if (rev->parent>=0) ids[n++]=REVERT;
        if (!current) {
            if (rev->parent>=0) ids[n++]=CHERRY;
            ids[n++]=MERGE;
            ids[n++]=REBASE;
            ids[n++]=INTERACTIVE;
            ids[n++]=MERGES;
            ids[n++]=EDIT_MERGES;
            ids[n++]=ONTO;
            ids[n++]=ONTO_MERGES;
        }
    }
    return n;
}

/* The message and its actions share a screen. Only long messages
 * need a separate full-height reader. */
static bool long_message(browser_t *b)
{
    return b->lines>2 || b->reply.more || cz_gfx_text_width(selected(b)->title,&cz_font_8x16)>282 ||
           (b->lines==2 && b->starts[2]-b->starts[1]>48);
}

static void commit_view(browser_t *b)
{
    const czgit_revision_t *r=selected(b);
    char title[96];
    snprintf(title,sizeof title,"%.10s   /  %.20s",r->oid,b->h.tips[b->branch].name);
    header(title,r->stamp+5);
    bool more=long_message(b);
    if (b->item<0) focus(27,39,GREEN);
    label(12,28,282,r->title,INK);
    if (*b->reply.error) text(12,51,290,b->reply.error,RED);
    else {
        int line=1;
        while (line<b->lines && b->starts[line+1]-b->starts[line]<=1) line++;
        if (line<b->lines)
            cells(12,51,more?222:290,b->reply.text+b->starts[line],b->reply.text+b->starts[line+1],SUB);
        else {
            for (int i=0;i<b->h.branches;i++) {
                const czgit_tip_t *ref=&b->h.tips[i];
                if (b->h.items[ref->rev].pos==r->pos) {
                    snprintf(title,sizeof title,"refs/heads/%.30s",ref->name);
                    text(12,51,222,title,colors[r->lane]);
                    break;
                }
            }
        }
        if (more) text(244,51,48,"全文",SUB);
    }
    int ids[16],count=commit_items(b,ids);
    int start=b->item>3 ? b->item-3 : 0;
    for (int i=start;i<count && i<start+4;i++) {
        int id=ids[i],y=68+(i-start)*25;
        bool risky=id==REVERT || id==REBASE || id==MERGES;
        u16 color=risky ? GOLD : GREEN;
        if (b->item==i) focus(y,24,color);
        const char *name=id==COMPARE ? "他のコミットと比較" :
                         id==BRANCH ? "ここから分岐" : id==TAG ? "タグを付ける" :
                         id==REVERT ? "この変更を取り消す" :
                         id==CHERRY ? "この変更を取り込む" :
                         id==MERGE ? "履歴を統合" : NULL;
        if (name) {
            label(13,y+4,165,name,INK);
            cz_gfx_text_right(288,y+8,actions[id],&cz_font_6x8,color,color);
        } else label(13,y+4,278,actions[id],color);
    }
    if (count>4) {
        cz_gfx_fill_rect(317,68,2,100,BAR);
        cz_gfx_fill_rect(317,68+100*start/count,2,400/count,SUB);
    }
}

static const int work_ops[]={COMMIT,UNSTAGED,STAGED,STASH,STASH_ALL,STASH_LIST,REFLOG};

static int work_skip(const browser_t *b)
{
    return b->reply.total ? 0 : (int)(sizeof work_ops/sizeof *work_ops)-2;
}

static int work_count(const browser_t *b)
{
    return b->reply.total+b->reply.pending-work_skip(b)+(int)(sizeof work_ops/sizeof *work_ops);
}

static int work_op(const browser_t *b,int i)
{
    if (b->reply.pending && !i) return b->reply.planning ? RESUME : RESOLVE;
    i-=b->reply.pending;
    if (i<b->reply.total) return b->reply.files[i-b->reply.first].staged ? UNSTAGE : ADD;
    return work_ops[i-b->reply.total+work_skip(b)];
}

static void index_menu(browser_t *b)
{
    const czgit_tip_t *tip=&b->h.tips[b->branch];
    char title[100],num[40];
    snprintf(title,sizeof title,"%.18s   /  %.18s",tip->name,tip->tree);
    if (b->reply.total) snprintf(num,sizeof num,"staged %d",b->reply.staged_count);
    else strcpy(num,b->reply.pending ? "" : "clean");
    header(title,num);
    int count=work_count(b),start=b->work_row/CZ_FILE_ROWS*CZ_FILE_ROWS;
    for (int i=start;i<count && i<start+CZ_FILE_ROWS;i++) {
        int y=27+(i-start)*23,id=work_op(b,i);
        bool active=i==b->work_row;
        if (active) focus(y,23,id==ADD ? GOLD : GREEN);
        if (id==UNSTAGE || id==ADD) {
            const czgit_file_row_t *file=&b->reply.files[i-b->reply.pending-b->reply.first];
            u16 color=file->staged ? GREEN : GOLD;
            char flag[2]={file->state,0};
            label(13,y+3,12,flag,color);
            label(32,y+3,208,file->path,INK);
            text(244,y+7,54,file->staged ? "外す" : "追加",color);
        } else {
            const char *name=id==COMMIT ? "コミット" : id==RESOLVE ? "競合の解消" :
                             id==RESUME ? "編集を再開" : id==UNSTAGED ? "未追加の差分" :
                             id==STAGED ? "追加済みの差分" : id==STASH_LIST ? "退避一覧" : NULL;
            if (name) {
                label(13,y+3,150,name,id==COMMIT && !b->reply.staged_count ? SUB : INK);
                cz_gfx_text_right(285,y+7,actions[id],&cz_font_6x8,active ? GREEN : SUB,active ? GREEN : SUB);
            } else label(13,y+3,266,actions[id],active ? GREEN : INK);
        }
    }
    if (count>CZ_FILE_ROWS) {
        cz_gfx_fill_rect(317,28,2,138,BAR);
        cz_gfx_fill_rect(317,28+138*start/count,2,1+137*(count-start<CZ_FILE_ROWS?count-start:CZ_FILE_ROWS)/count,SUB);
    }
}

static void document(browser_t *b)
{
    char title[64];
    if (b->screen==REMOTE_LOG) strcpy(title,!b->net_done ? "git   Esc: 中止" : b->net_key ? "登録したら Enter: 再試行" : "git");
    else if (b->screen==INDEX_PAGE)
        snprintf(title,sizeof title,"%s   %.24s",actions[b->action],b->request.branch);
    else if (b->screen==DIFF)
        snprintf(title,sizeof title,"%s diff %.10s %.10s",b->h.writable?"czgit":"git",b->request.oid,b->request.other);
    else snprintf(title,sizeof title,"%s %.10s",(b->screen==MESSAGE || b->screen==READER)?(b->h.writable?"czgit show":"git log -1"):"実行ログ",b->request.oid);
    header(title,b->line+7<b->lines || b->reply.more ? "..." : "");
    if (b->reply.error[0]) {
        text(10,57,300,b->reply.error,RED);
        return;
    }
    if (!b->lines) text(10,45,300,(b->screen==DIFF || b->screen==INDEX_PAGE)?"変更なし":"記録なし",SUB);
    for (int n=b->line; n<b->lines && n<b->line+7; n++) {
        const char *s=b->reply.text+b->starts[n];
        int len=b->starts[n+1]-b->starts[n];
        if (len && s[len-1]=='\n') len--;
        u16 fg=INK;
        if (b->screen==DIFF || (b->screen==INDEX_PAGE && b->action!=REFLOG)) {
            if (*s=='+') fg=GREEN;
            if (*s=='-') fg=RED;
            if (*s=='@') fg=GOLD;
        }
        cells(9,32+16*(n-b->line),300,s,s+len,fg);
    }
    if ((b->screen==MESSAGE || b->screen==DIFF) && b->h.total>1) {
        cz_gfx_fill_rect(5,145,310,23,SEL);
        text(11,152,280,b->screen==MESSAGE ? "他のコミットと比較" : "順序を反転",GREEN);
        arrow(301,156,1);
    }
}

static const char *const stash_ops[]={"stash apply","stash pop","stash drop"};

static void draw_stash(browser_t *b)
{
    char label[64];
    snprintf(label,sizeof label,"stash@{%d} %s",b->slot,b->reply.next_slot?"...":"");
    header(*b->reply.stash_id?label:"czgit stash",b->h.tips[b->branch].name);
    if (!*b->reply.stash_id) {
        text(10,45,300,"退避なし",SUB);
        return;
    }
    bool active=b->screen==SHELF_ACTION;
    const char *s=strchr(b->reply.text,' ');
    s=s ? s+1 : b->reply.text;
    const char *end=strchr(s,'\n');
    if (!end) end=s+strlen(s);
    if (!active) cz_gfx_fill_rect(5,31,310,27,SEL);
    cells(12,37,270,s,end,GREEN);
    if (!active) {
        arrow(300,44,1);
        for (int i=0;*end && i<5;i++) {
            s=end+1;
            end=strchr(s,'\n');
            if (!end) end=s+strlen(s);
            if (end-s>=3) {
                cells(12,62+i*21,6,s,s+1,GREEN);
                cells(22,62+i*21,6,s+1,s+2,GOLD);
                cells(42,62+i*21,248,s+3,end,INK);
            }
        }
        if (b->slot) text(300,66,18,"↑",SUB);
        if (b->reply.next_slot) text(300,136,18,"↓",SUB);
        if (b->reply.more) text(270,147,25,"...",SUB);
        return;
    }
    cz_gfx_fill_rect(5,79+29*b->shelf_option,310,26,SEL);
    for (int i=0;i<3;i++) text(14,86+29*i,280,stash_ops[i],i==2?RED:INK);
    arrow(300,92+29*b->shelf_option,1);
}

static const char *const labels[]={"", "ours", "theirs", "手入力", "ひとつ戻す", "続行", "中止", "このコミットを除外"};

static int choices(browser_t *b, int items[6])
{
    int n=0;
    if (b->reply.ready) items[n++]=CZ_CONTINUE;
    else {
        items[n++]=CZ_OURS;
        items[n++]=CZ_THEIRS;
        if (b->reply.editable) items[n++]=CZ_EDIT;
        if (b->reply.rebasing) items[n++]=CZ_SKIP;
    }
    if (b->reply.resolved) items[n++]=CZ_UNDO;
    items[n++]=CZ_ABORT;
    return n;
}

static void conflict_view(browser_t *b)
{
    char title[100],num[24];
    snprintf(title,sizeof title,"%s > %.18s",b->reply.operation,b->h.tips[b->branch].name);
    snprintf(num,sizeof num,b->reply.ready ? "%d OK" : "#%d",b->reply.resolved+!b->reply.ready);
    header(title,num);
    if (b->screen==CHOOSE) {
        int items[6],count=choices(b,items);
        const char *first=b->reply.text;
        cells(10,36,295,first,first+strcspn(first,"\r\n"),GOLD);
        int pitch=count==6 ? 19 : 23;
        cz_gfx_fill_rect(5,51+pitch*b->choice,310,pitch-1,SEL);
        for (int i=0;i<count;i++) {
            int op=items[i];
            u16 color=op==CZ_ABORT || op==CZ_SKIP ? RED : op==CZ_OURS || op==CZ_CONTINUE ? GREEN :
                      op==CZ_THEIRS ? GOLD : INK;
            text(14,57+i*pitch,284,labels[op],color);
            if (op==CZ_OURS || op==CZ_THEIRS) {
                const char *p=strstr(b->reply.text,op==CZ_OURS ? "\n< ours\n" : "\n> theirs\n");
                if (p) {
                    p+=op==CZ_OURS ? 8 : 10;
                    cells(69,57+i*pitch,220,p,p+strcspn(p,"\r\n"),INK);
                }
            }
        }
        arrow(300,61+pitch*b->choice,1);
        return;
    }
    for (int i=b->line;i<b->lines && i<b->line+7;i++) {
        const char *s=b->reply.text+b->starts[i], *end=b->reply.text+b->starts[i+1];
        if (end>s && end[-1]=='\n') end--;
        u16 color=!i ? SUB : *s=='<' ? GREEN : *s=='>' ? GOLD : *s=='|' ? SUB : INK;
        cells(10,32+16*(i-b->line),296,s,end,color);
    }
    if (b->line+7<b->lines) text(302,128,16,"↓",SUB);
    cz_gfx_fill_rect(5,145,310,23,SEL);
    text(12,152,280,b->reply.ready ? "続行・やり直し" : "解消方法を選ぶ",GREEN);
    arrow(301,156,1);
}

static const char *const edits[]={"↑ 上へ","↓ 下へ","squash","fixup","reword","drop","pick"};

static int edit_items(const browser_t *b, int items[7])
{
    int row=b->plan_row+1,n=0;
    const czgit_step_t *item=&b->reply.rows[row-1-b->reply.first];
    for (int i=0;i<7;i++) {
        if (b->reply.graph) {
            if (item->merge && i!=4 && i!=6) continue;
            if ((!i || i==2 || i==3) && row==item->first) continue;
            if (i==1 && row==item->last) continue;
        }
        items[n++]=i;
    }
    return n;
}

static void draw_plan(browser_t *b)
{
    const czgit_reply_t *p=&b->reply;
    int row=b->plan_row, n=p->total, start=p->first;
    char title[160],number[32];
    snprintf(title,sizeof title,"%.16s %s",b->h.tips[b->branch].name,p->operation);
    snprintf(number,sizeof number,"%d / %d",row<n ? row+1 : n,n);
    if (b->screen==PLAN_EDIT) {
        const czgit_step_t *item=&p->rows[row-start];
        header(item->title,item->oid);
        int items[7],count=edit_items(b,items);
        for (int i=0;i<count;i++) {
            int y=28+i*20,cmd=items[i];
            if (b->choice==i) cz_gfx_fill_rect(5,y,310,20,SEL);
            text(14,y+6,85,edits[cmd],cmd==5 ? RED : cmd==2 || cmd==3 ? GOLD : GREEN);
            if (b->choice==i) arrow(300,y+10,1);
        }
        return;
    }
    header(title,number);
    for (int i=0;i<CZ_TODO_ROWS && start+i<n;i++) {
        const czgit_step_t *item=&p->rows[i];
        int y=28+i*20;
        if (row==start+i) {
            cz_gfx_fill_rect(5,y,310,20,SEL);
            arrow(301,y+10,1);
        }
        bool fold=!strcmp(item->action,"squash") || !strcmp(item->action,"fixup");
        bool drop=!strcmp(item->action,"drop");
        if (p->graph) {
            char buf[48];
            u16 color=colors[item->lane];
            int index=start+i+1;
            if (index>item->first) cz_gfx_line(8,y,8,y+10,color);
            if (index<item->last) cz_gfx_line(8,y+10,8,y+19,color);
            if (fold) {
                cz_gfx_line(8,y,8,y+10,GOLD);
                cz_gfx_line(8,y+10,14,y+10,GOLD);
            } else cz_gfx_circle(8,y+10,3,drop ? RED : color,true);
            snprintf(buf,sizeof buf,"%d",index);
            text(18,y+6,23,buf,color);
            if (item->merge) {
                char left[16]="base",right[16]="base";
                if (item->left) snprintf(left,sizeof left,"%d",item->left);
                if (item->right) snprintf(right,sizeof right,"%d",item->right);
                snprintf(buf,sizeof buf,"merge %s+%s",left,right);
                text(44,y+6,89,buf,GOLD);
            } else {
                text(44,y+6,43,item->action,drop ? RED : fold ? GOLD : color);
                cells(89,y+6,44,item->oid,item->oid+7,SUB);
            }
            text(136,y+6,160,item->title,drop ? SUB : INK);
            continue;
        }
        if (fold) {
            cz_gfx_line(11,y-6,11,y+10,GOLD);
            cz_gfx_line(11,y+10,16,y+10,GOLD);
        } else cz_gfx_circle(11,y+10,3,drop ? RED : GREEN,true);
        text(21,y+6,41,item->action,drop ? RED : fold ? GOLD : GREEN);
        cells(68,y+6,46,item->oid,item->oid+7,SUB);
        text(118,y+6,173,item->title,drop ? SUB : INK);
    }
    for (int i=0;i<2;i++) {
        int y=129+i*20;
        if (row==n+i) {
            cz_gfx_fill_rect(5,y,310,20,SEL);
            arrow(301,y+10,1);
        }
        text(15,y+6,270,i ? "中止" : "この順序で実行",i ? RED : GREEN);
    }
}

static void draw(browser_t *b)
{
    cz_gfx_fill_rect(0,0,320,170,BG);
    switch (b->screen) {
    case CONFLICT: case CHOOSE: conflict_view(b); break;
    case PLAN: case PLAN_EDIT: draw_plan(b); break;
    case REPOS: repositories(b); break;
    case HOME: dashboard(b); break;
    case SUMMARY: summary(b); break;
    case MESSAGE: if (b->h.writable) commit_view(b); else document(b); break;
    case INDEX_MENU: index_menu(b); break;
    case REPLAY_PICK: case PICK: case HISTORY: graph(b); break;
    case SHELF: case SHELF_ACTION: draw_stash(b); break;
    default: document(b); break;
    }
    cz_gfx_present();
}

static int move(int current, int step, int count)
{
    int next=current+step;
    return next<0 || next>=count ? current : next;
}

static bool refresh(browser_t *b, const char *branch)
{
    b->request=(czgit_request_t){.op=CZGIT_HISTORY};
    if (ask(b,&b->request,&b->reply)) return false;
    b->h=b->reply.history;
    b->window.count=0;
    b->screen=HOME;
    b->from_commit=false;
    b->branch=0;
    for (int i=0;branch && i<b->h.branches;i++)
        if (!strcmp(branch,b->h.tips[i].name)) b->branch=i;
    return true;
}

static void list_repos(browser_t *b)
{
    b->nrepos=czgit_repo_list(b->repos,CZGIT_REPOS);
    b->repo_row=0;
    for (int i=0;i<b->nrepos;i++) if (!strcmp(b->repos[i],b->repo)) b->repo_row=i;
    b->screen=REPOS;
}

static void open_repo(browser_t *b,const char *repo)
{
    strcpy(b->repo,repo);
    if (refresh(b,NULL)) return;
    cz_ui_toast(b->reply.error,2200);
    list_repos(b);
}

static void new_repo(browser_t *b)
{
    czgit_request_t q={.op=CZGIT_INIT};
    char name[CZGIT_REPO]="";
    if (cz_ui_input("リポジトリを新規作成","名前（a-z 0-9 _ -）",name,sizeof name,false)<=0) return;
    char before[CZGIT_REPO];
    strcpy(before,b->repo);
    strcpy(b->repo,name);
    if (ask(b,&q,&b->reply)) {
        strcpy(b->repo,before);
        cz_ui_toast(b->reply.error,2200);
        return;
    }
    if (refresh(b,"main")) {
        q.op=CZGIT_CHECKOUT;
        strcpy(q.branch,"main");
        strcpy(q.path,name);
        strcpy(q.oid,b->h.newest);
        if (!ask(b,&q,&b->reply)) refresh(b,"main");
        else cz_ui_toast(b->reply.error,2200);
    }
}

/* Asks again when something would be lost. */
static void delete_repo(browser_t *b)
{
    czgit_request_t q={.op=CZGIT_DESTROY};
    if (!cz_ui_confirm("リポジトリを端末から削除しますか？",repo_title(b->repo))) return;
    if (ask(b,&q,&b->reply)) {
        char why[sizeof b->reply.error];
        strcpy(why,b->reply.error);
        if (!cz_ui_confirm("失われます。それでも削除しますか？",why)) return;
        q.slot=1;
        if (ask(b,&q,&b->reply)) { cz_ui_toast(b->reply.error,2200); return; }
    }
    *b->repo=0;
    list_repos(b);
}

/* A tty for czgit_net: its output goes to the page, Esc is its Ctrl+C. */
static int net_write(cz_tty_t *t,const void *data,size_t n)
{
    browser_t *b=t->priv;
    char *page=b->reply.text;
    for (size_t i=0;i<n;i++) {
        char c=((const char *)data)[i];
        size_t len=strlen(page);
        if (c=='\r') { b->net_cr=true; continue; }
        if (b->net_cr && c!='\n') {      /* a progress line starts again */
            while (len && page[len-1]!='\n') len--;
            page[len]=0;
        }
        b->net_cr=false;
        if (len+1>=CZGIT_PAGE) {
            char *cut=strchr(page+CZGIT_PAGE/4,'\n');
            cut=cut ? cut+1 : page+len;
            memmove(page,cut,strlen(cut)+1);
            len=strlen(page);
        }
        page[len]=c;
        page[len+1]=0;
    }
    wrap(b);
    if (b->lines>7) b->line=b->lines-7;
    draw(b);
    return (int)n;
}

static int net_read(cz_tty_t *t,void *buf,size_t n,int timeout)
{
    (void)timeout;
    browser_t *b=t->priv;
    cz_ui_event_t ev;
    int type;
    while (n && (type=cz_ui_get_event(&ev,0))>0) {
        if (type==CZ_UI_EV_QUIT) b->quit=true;
        else if (!cz_ui_key_down(&ev) || ev.key.code!=CZ_KEY_ESC) continue;
        *(char *)buf=3;
        return 1;
    }
    return 0;
}

static void net_size(cz_tty_t *t,int *cols,int *rows)
{
    (void)t;
    *cols=50;
    *rows=7;
}

static int net_page(browser_t *b,const char *cwd,int argc,char **argv)
{
    cz_tty_t tty={.read=net_read,.write=net_write,.get_size=net_size,.priv=b};
    memset(&b->reply,0,sizeof b->reply);
    b->net_cr=b->net_done=false;
    b->screen=REMOTE_LOG;
    b->lines=b->line=0;
    draw(b);
    int rc=czgit_net(&tty,cwd,argc,argv);
    cz_tty_release(&tty);
    b->net_done=true;
    return rc;
}

/* Shows the public key; true = it is registered now, try again. */
static bool net_key(browser_t *b)
{
    char *argv[]={"git","auth","--ssh"};
    if (net_page(b,"",3,argv)) return false;
    b->net_key=true;
    b->line=0;
    bool again=false;
    cz_ui_event_t ev;
    while (!b->quit && !again) {
        draw(b);
        if (cz_ui_get_event(&ev,-1)==CZ_UI_EV_QUIT) { b->quit=true; break; }
        if (!cz_ui_key_down(&ev)) continue;
        if (ev.key.code==CZ_KEY_ESC || ev.key.code==CZ_KEY_LEFT) break;
        if (ev.key.code==CZ_KEY_UP) scroll(b,-1);
        if (ev.key.code==CZ_KEY_DOWN) scroll(b,1);
        again=ev.key.code==CZ_KEY_ENTER && ev.key.action!=CZ_KEY_REPEAT;
    }
    b->net_key=false;
    return again;
}

static int net_run(browser_t *b,const char *cwd,int argc,char **argv)
{
again:;
    int rc=net_page(b,cwd,argc,argv);
    const char *server=czgit_net_refused();
    if (b->quit || !rc || !*server) return rc;
    draw(b);
    bool ssh=!strncmp(server,"ssh://",6);
    if (ssh || !strcmp(server,"https://github.com")) {
        if (cz_ui_confirm("SSH 公開鍵を表示しますか？",ssh ? "この端末の鍵は未登録です" : "いいえ: トークンで認証")) {
            if (net_key(b)) goto again;
            return rc;
        }
        if (ssh) return rc;
    }
    char token[200]="";
    bool saved=false;
    if (cz_ui_confirm("アクセストークンを設定しますか？",czgit_net_refused()) &&
        cz_ui_input("アクセストークン",czgit_net_refused(),token,sizeof token,true)>0) {
        saved=!czgit_auth_set(czgit_net_refused(),"",token);
        if (!saved) cz_ui_toast("保存できませんでした",2500);
    }
    cz_secure_zero(token,sizeof token);
    if (saved) goto again;
    return rc;
}

static void net_clone(browser_t *b)
{
    char url[200]="";
    if (cz_ui_input("リポジトリをクローン","OWNER/REPO か https:// か git@",url,sizeof url,false)<=0) return;
    *b->net_branch=0;
    char *argv[]={"git","clone",url};
    if (!net_run(b,"",3,argv)) strcpy(b->repo,czgit_net_cloned());
    else b->lost=true;
}

static void net_sync(browser_t *b,bool push)
{
    const czgit_tip_t *tip=&b->h.tips[b->branch];
    char cwd[64];
    if (!*tip->tree) { cz_ui_toast("先にチェックアウトしてください",2000); return; }
    snprintf(cwd,sizeof cwd,CZGIT_ROOT "%s",tip->tree);
    if (push) {
        static const char *const keys[]={"git.name","git.email"};
        for (int i=0;i<2;i++) {
            char value[91]="";
            if (*cz_setting_get(keys[i],"")) continue;
            if (cz_ui_input("コミットの作者",i ? "メールアドレス（公開されます）" : "名前（公開されます）",value,sizeof value,false)<=0 ||
                strpbrk(value,"<>") || cz_setting_set(keys[i],value)) return;
        }
        if (!cz_ui_confirm("リモートへ送りますか？",tip->name)) return;
    }
    strcpy(b->net_branch,tip->name);
    char *argv[]={"git",push ? "push" : "pull"};
    net_run(b,cwd,2,argv);
}

static void edit(browser_t *b)
{
    if (b->option==9) { delete_repo(b); return; }
    if (b->option>=7) { net_sync(b,b->option==8); return; }
    const czgit_tip_t *tip=&b->h.tips[b->branch];
    czgit_request_t q={0};
    strcpy(q.oid,b->h.items[tip->rev].oid);
    char root[64]="/sd";
    if (*tip->tree) snprintf(root,sizeof root,CZGIT_ROOT "%s",tip->tree);
    if (b->option>=5) {
        q.op=b->option==5 ? CZGIT_RENAME : CZGIT_DELETE;
        strcpy(q.branch,tip->name);
        if (q.op==CZGIT_RENAME &&
            cz_ui_input(tip->name,"New branch name",q.path,sizeof q.branch,false)<=0) return;
    } else if (b->option==2) {
        q.op=CZGIT_COMMIT;
        strcpy(q.branch,tip->name);
        if (cz_ui_input(tip->name,root,q.path,sizeof q.path,false)<=0 ||
            cz_ui_input("Commit",q.path,q.message,sizeof q.message,false)<=0) return;
    } else if (b->option==4 && *tip->tree) {
        q.op=CZGIT_DROP_TREE;
        strcpy(q.path,tip->tree);
        strcpy(q.branch,tip->name);
    } else if (b->option==4) {
        q.op=CZGIT_CHECKOUT;
        strcpy(q.branch,tip->name);
        if (cz_ui_input(tip->name,"Worktree name under " CZGIT_ROOT,q.path,48,false)<=0) return;
    } else {
        q.op=CZGIT_BRANCH;
        if (cz_ui_input(tip->name,"New branch",q.branch,sizeof q.branch,false)<=0) return;
    }
    if (q.op==CZGIT_RENAME) {
        if (!cz_ui_confirm("Rename branch?",q.path)) return;
    } else if (q.op==CZGIT_DELETE) {
        if (!cz_ui_confirm("Delete merged branch?",q.branch)) return;
    } else if (q.op==CZGIT_DROP_TREE) {
        if (!cz_ui_confirm("Remove worktree?",root)) return;
    } else if (q.op==CZGIT_CHECKOUT) {
        if (!cz_ui_confirm(q.branch,q.path)) return;
    } else if (!cz_ui_confirm(q.op==CZGIT_COMMIT ? "Commit" : "Create branch",q.branch)) return;
    if (ask(b,&q,&b->reply) || !refresh(b,q.op==CZGIT_RENAME?q.path:q.branch))
        cz_ui_toast(b->reply.error,2200);
}

static void work_open(browser_t *b,int row)
{
    const czgit_tip_t *tip=&b->h.tips[b->branch];
    czgit_request_t q={.op=CZGIT_STATUS,.slot=1};
    strcpy(q.branch,tip->name);
    strcpy(q.other,tip->tree);
    b->from_commit=false;
    int start=row/CZ_FILE_ROWS*CZ_FILE_ROWS;
    q.offset=start;
    for (int attempt=0;attempt<2;attempt++) {
        if (ask(b,&q,&b->reply)) break;
        if (row>=work_count(b)) row=work_count(b)-1;
        start=row/CZ_FILE_ROWS*CZ_FILE_ROWS;
        int first=start ? start-b->reply.pending : 0;
        if (first==q.offset) {
            b->work_row=row;
            b->screen=INDEX_MENU;
            return;
        }
        q.offset=first;
    }
    cz_ui_toast(*b->reply.error ? b->reply.error : "Worktree changed",2000);
    b->screen=SUMMARY;
}

static void return_to_target(browser_t *b)
{
    if (!b->from_commit) { work_open(b,b->work_row); return; }
    if (seek_row(b,b->source)) open_text(b,MESSAGE);
}

static void load_stash(browser_t *b, int slot)
{
    czgit_request_t q={.op=CZGIT_STASH_SHOW,.slot=slot};
    if (ask(b,&q,&b->reply) && (slot || strcmp(b->reply.error,"Stash not found"))) {
        cz_ui_toast(b->reply.error,2200);
        return_to_target(b);
        return;
    }
    b->slot=slot;
    b->screen=SHELF;
}

static void resolve_action(browser_t *b, int choice)
{
    const czgit_tip_t *tip=&b->h.tips[b->branch];
    czgit_request_t q={.op=CZGIT_RESOLVE,.slot=choice};
    strcpy(q.branch,tip->name);
    strcpy(q.path,tip->tree);
    strcpy(q.oid,b->h.items[tip->rev].oid);
    if (choice!=CZ_VIEW) strcpy(q.other,b->reply.token);
    if (choice==CZ_EDIT && cz_ui_input("置換する行",q.branch,q.message,sizeof q.message,false)<=0) return;
    if (choice==CZ_CONTINUE || choice==CZ_ABORT || choice==CZ_SKIP) {
        char impact[180];
        snprintf(impact,sizeof impact,"%.24s  %.8s  %s",q.branch,q.oid,b->reply.operation);
        if (!cz_ui_confirm(labels[choice],impact)) return;
    }
    if (ask(b,&q,&b->reply)) {
        if (b->reply.conflict) {
            wrap(b);
            b->screen=CONFLICT;
            return;
        }
        if (choice==CZ_VIEW && *b->reply.token && cz_ui_confirm("解消を中止しますか？",b->reply.error)) {
            q.slot=CZ_ABORT;
            strcpy(q.other,b->reply.token);
            if (!ask(b,&q,&b->reply)) { return_to_target(b); return; }
        }
        cz_ui_toast(b->reply.error,2200);
        return_to_target(b);
    } else if (b->reply.conflict) {
        if (b->reply.ready) {
            char *end=strstr(b->reply.text,"\nczgit resolve --continue");
            if (end) *end=0;
        }
        wrap(b);
        b->screen=CONFLICT;
    } else if (!refresh(b,q.branch)) cz_ui_toast(b->reply.error,2200);
}

static void apply_action(browser_t *b, enum czgit_op op)
{
    const czgit_tip_t *tip=&b->h.tips[b->branch];
    czgit_request_t q={.op=op};
    strcpy(q.branch,tip->name);
    strcpy(q.path,tip->tree);
    strcpy(q.oid,b->h.items[tip->rev].oid);
    char prompt[170];
    if (op==CZGIT_PICK || op==CZGIT_REVERT || op==CZGIT_MERGE || op==CZGIT_REBASE) {
        strcpy(q.other,selected(b)->oid);
        if (op==CZGIT_REBASE && b->action==MERGES) q.slot=CZ_MERGES;
        if (op==CZGIT_REBASE) snprintf(prompt,sizeof prompt,"%.12s onto %.10s",q.branch,q.other);
        else snprintf(prompt,sizeof prompt,"%.10s @ %.7s <- %.9s",q.branch,q.oid,q.other);
    } else if (op==CZGIT_STASH_PUSH) {
        if (b->action==STASH_ALL) strcpy(q.other,"-u");
        strcpy(prompt,q.branch);
    } else {
        q.slot=b->slot;
        strcpy(q.other,b->reply.stash_id);
        snprintf(prompt,sizeof prompt,"stash@{%d}  %s",q.slot,q.branch);
    }
    const char *action=b->screen==SHELF_ACTION ? stash_ops[b->shelf_option] : actions[b->action];
    if (!cz_ui_confirm(action,prompt)) return;
    if (ask(b,&q,&b->reply)) {
        if (b->reply.conflict) {
            wrap(b);
            b->screen=CONFLICT;
            return;
        }
        cz_ui_toast(b->reply.error,2200);
        return_to_target(b);
    } else if (op==CZGIT_STASH_DROP) load_stash(b,0);
    else if (!refresh(b,q.branch)) cz_ui_toast(b->reply.error,2200);
}

static void plan_action(browser_t *b, int edit, int dest)
{
    const czgit_tip_t *tip=&b->h.tips[b->branch];
    czgit_request_t q={.op=CZGIT_TODO,.slot=edit};
    strcpy(q.branch,tip->name);
    strcpy(q.path,tip->tree);
    strcpy(q.oid,b->h.items[tip->rev].oid);
    if (edit<0) {
        q.op=CZGIT_REBASE;
        q.slot=b->action==EDIT_MERGES || b->action==ONTO_MERGES ? CZ_EDIT_MERGES : CZ_PLANNING;
        strcpy(q.other,*b->onto ? b->onto : selected(b)->oid);
        if (*b->onto) strcpy(q.message,selected(b)->oid);
    } else {
        if (b->screen==PLAN || b->screen==PLAN_EDIT) strcpy(q.other,b->reply.token);
        q.offset=edit==CZ_LIST ? dest/CZ_TODO_ROWS*CZ_TODO_ROWS : b->plan_row+1;
        q.dest=dest+1;
        if (edit==CZ_REWORD && cz_ui_input("reword",b->reply.rows[b->plan_row-b->reply.first].title,
                                          q.message,sizeof q.message,false)<=0) return;
    }
    if (ask(b,&q,&b->reply)) {
        cz_ui_toast(b->reply.error,2000);
        if (edit>0) { b->screen=SUMMARY; plan_action(b,CZ_LIST,b->plan_row); }
        else return_to_target(b);
        return;
    }
    b->plan_row=dest;
    b->screen=PLAN;
}

static void plan_key(browser_t *b, int step)
{
    int n=b->reply.total;
    if (b->screen==PLAN_EDIT) {
        static const int commands[]={CZ_MOVE,CZ_MOVE,CZ_SQUASH,CZ_FIXUP,CZ_REWORD,CZ_DROP,CZ_PICK};
        int items[7],count=edit_items(b,items);
        if (step) { b->choice=move(b->choice,step,count); return; }
        int index=items[b->choice];
        int edit=commands[index],dest=b->plan_row;
        if (edit==CZ_MOVE) {
            dest+=index ? 1 : -1;
            if (dest<0 || dest>=n) return;
        }
        plan_action(b,edit,dest);
    } else if (step) {
        int dest=move(b->plan_row,step,n+2);
        if (dest<n && (dest<b->reply.first || dest>=b->reply.first+CZ_TODO_ROWS))
            plan_action(b,CZ_LIST,dest);
        else b->plan_row=dest;
    } else if (b->plan_row>=n) {
        b->action=RESUME;
        resolve_action(b,b->plan_row==n ? CZ_CONTINUE : CZ_ABORT);
    } else {
        b->choice=0;
        b->screen=PLAN_EDIT;
    }
}

static void compare(browser_t *b)
{
    b->anchor=b->cursor;
    strcpy(b->anchor_oid,selected(b)->oid);
    int parent=selected(b)->parent;
    if (seek_row(b,parent>=0 ? parent : (b->anchor ? 0 : 1))) b->screen=PICK;
}

static void commit_key(browser_t *b,int step)
{
    int ids[16],count=commit_items(b,ids);
    if (step) {
        bool more=long_message(b);
        if (b->item==0 && step<0 && more) b->item=-1;
        else b->item=move(b->item,step,count);
        return;
    }
    if (b->item<0) { b->screen=READER; return; }
    b->action=ids[b->item];
    b->source=b->cursor;
    b->from_commit=true;
    *b->onto=0;
    switch (b->action) {
    case COMPARE: compare(b); return;
    case TAG: case BRANCH: {
        char name[128]={0},prompt[164];
        bool tag=b->action==TAG;
        if (cz_ui_input(actions[b->action],selected(b)->title,name,tag?64:128,false)<=0) return;
        if (strpbrk(name,"\r\n") || *name=='-') { cz_ui_toast("Invalid name",1500); return; }
        snprintf(prompt,sizeof prompt,"%s @ %.10s",name,selected(b)->oid);
        if (!cz_ui_confirm(actions[b->action],prompt)) return;
        czgit_request_t q={0};
        if (tag) {
            q.op=CZGIT_COMMAND;
            strcpy(q.other,"tag");
            snprintf(q.message,sizeof q.message,"%s\n%s",name,selected(b)->oid);
        } else {
            q.op=CZGIT_BRANCH;
            strcpy(q.branch,name);
            strcpy(q.oid,selected(b)->oid);
        }
        if (ask(b,&q,&b->reply)) {
            cz_ui_toast(b->reply.error,2100);
            return_to_target(b);
        } else if (tag) {
            cz_ui_toast(prompt,1600);
            return_to_target(b);
        } else if (!refresh(b,name)) cz_ui_toast(b->reply.error,2000);
        return;
    }
    case REVERT: apply_action(b,CZGIT_REVERT); return;
    case CHERRY: apply_action(b,CZGIT_PICK); return;
    case MERGE: apply_action(b,CZGIT_MERGE); return;
    case MERGES: case REBASE: apply_action(b,CZGIT_REBASE); return;
    case ONTO: case ONTO_MERGES:
        strcpy(b->onto,selected(b)->oid);
        if (seek_row(b,b->h.items[b->h.tips[b->branch].rev].pos)) b->screen=REPLAY_PICK;
        return;
    default: plan_action(b,-1,0); return;
    }
}

static void index_action(browser_t *b)
{
    const czgit_tip_t *tip=&b->h.tips[b->branch];
    b->action=work_op(b,b->work_row);
    *b->onto=0;
    if (b->action==RESUME) { plan_action(b,CZ_LIST,0); return; }
    if (b->action==RESOLVE) { resolve_action(b,CZ_VIEW); return; }
    if (b->action==STASH_LIST) { load_stash(b,0); return; }
    if (b->action==STASH || b->action==STASH_ALL) { apply_action(b,CZGIT_STASH_PUSH); return; }
    czgit_request_t q={0};
    strcpy(q.branch,tip->name);
    strcpy(q.oid,b->h.items[tip->rev].oid);
    strcpy(q.other,tip->tree);
    strcpy(q.repo,b->repo);
    if (b->action==UNSTAGED || b->action==STAGED || b->action==REFLOG) {
        q.op=b->action==UNSTAGED ? CZGIT_PENDING : CZGIT_CACHED;
        if (b->action==REFLOG) { q.op=CZGIT_COMMAND; strcpy(q.other,"reflog"); }
        b->request=q;
        b->pages=0;
        b->screen=INDEX_PAGE;
        read_page(b,0);
        return;
    }
    if (b->action==COMMIT) {
        int rc=czgit_ui_commit(&q,&b->reply,b->reply.staged_count,b->reply.token);
        if (rc==CZ_GIT_CANCEL) return;
        if (rc==CZ_GIT_COMMITTED) {
            if (!refresh(b,q.branch)) cz_ui_toast(b->reply.error,2200);
            return;
        }
    } else {
        const czgit_file_row_t *file=&b->reply.files[b->work_row-b->reply.pending-b->reply.first];
        if (snprintf(q.path,sizeof q.path,CZGIT_ROOT "%s/%s",tip->tree,file->path)>=(int)sizeof q.path) {
            cz_ui_toast("Path too long",1500);
            return;
        }
        czgit_ui_stage(&q,&b->reply,file->staged);
    }
    work_open(b,b->work_row);
}

static bool navigate(browser_t *b, int key)
{
    if (key==CZ_KEY_LEFT || key==CZ_KEY_ESC) {
        switch (b->screen) {
        case REPOS: return false;
        case HOME: list_repos(b); break;
        case REMOTE_LOG:
            if (b->lost || !refresh(b,b->net_branch)) list_repos(b);
            b->lost=false;
            break;
        case SUMMARY: b->screen=HOME; break;
        case CHOOSE: b->screen=CONFLICT; break;
        case CONFLICT: return_to_target(b); break;
        case SHELF_ACTION: b->screen=SHELF; break;
        case PLAN_EDIT: b->screen=PLAN; break;
        case PLAN: case REPLAY_PICK: return_to_target(b); break;
        case SHELF: case INDEX_PAGE: work_open(b,b->work_row); break;
        case READER: open_text(b,MESSAGE); break;
        case INDEX_MENU: case HISTORY: case CHECKS: b->screen=SUMMARY; break;
        case MESSAGE: b->screen=HISTORY; break;
        case DIFF: b->screen=PICK; break;
        case PICK:
            if (seek_row(b,b->anchor)) open_text(b,MESSAGE);
            break;
        }
        return true;
    }
    int step=key==CZ_KEY_UP ? -1 : key==CZ_KEY_DOWN ? 1 : 0;
    if (!step && key!=CZ_KEY_RIGHT && key!=CZ_KEY_ENTER) return true;
    switch (b->screen) {
    case REPOS:
        if (step) b->repo_row=move(b->repo_row,step,b->nrepos+2);
        else if (b->repo_row<b->nrepos) open_repo(b,b->repos[b->repo_row]);
        else if (b->repo_row==b->nrepos) net_clone(b);
        else new_repo(b);
        break;
    case HOME:
        if (step) b->branch=move(b->branch,step,b->h.branches);
        else {
            b->option=0;
            b->screen=SUMMARY;
        }
        break;
    case SUMMARY:
        if (step) b->option=move(b->option,step,b->h.writable ? 10 : 2);
        else if (b->option>=2) edit(b);
        else {
            if (!seek_row(b,b->h.items[b->h.tips[b->branch].rev].pos)) break;
            if (b->option && *b->h.tips[b->branch].tree) {
                work_open(b,0);
            } else if (b->option) open_text(b,CHECKS);
            else b->screen=HISTORY;
        }
        break;
    case HISTORY: case PICK:
        if (step) seek_row(b,b->cursor+step);
        else if (b->screen==HISTORY) { b->item=0; open_text(b,MESSAGE); }
        else if (b->cursor!=b->anchor) {
            b->reversed=false;
            open_text(b,DIFF);
        }
        break;
    case CONFLICT:
        if (step) b->line=move(b->line,step,b->lines>7 ? b->lines-6 : 1);
        else { b->choice=0; b->screen=CHOOSE; }
        break;
    case CHOOSE: {
        int items[6],count=choices(b,items);
        if (step) b->choice=move(b->choice,step,count);
        else resolve_action(b,items[b->choice]);
        break;
    }
    case PLAN: case PLAN_EDIT: plan_key(b,step); break;
    case REPLAY_PICK:
        if (step) seek_row(b,b->cursor+step);
        else plan_action(b,-1,0);
        break;
    case SHELF:
        if (step && (step>0 ? b->reply.next_slot : b->slot>0)) load_stash(b,b->slot+step);
        else if (!step && *b->reply.stash_id) {
            b->shelf_option=0;
            b->screen=SHELF_ACTION;
        }
        break;
    case SHELF_ACTION:
        if (step) b->shelf_option=move(b->shelf_option,step,3);
        else apply_action(b,b->shelf_option==0 ? CZGIT_STASH_APPLY :
                            b->shelf_option==1 ? CZGIT_STASH_POP : CZGIT_STASH_DROP);
        break;
    case INDEX_MENU:
        if (step) {
            int dest=move(b->work_row,step,work_count(b));
            if (dest/CZ_FILE_ROWS!=b->work_row/CZ_FILE_ROWS) work_open(b,dest);
            else b->work_row=dest;
        } else index_action(b);
        break;
    case MESSAGE:
        if (b->h.writable) commit_key(b,step);
        else if (step) scroll(b,step);
        else if (b->h.total>1) compare(b);
        break;
    case REMOTE_LOG:
        if (step) scroll(b,step);
        else return navigate(b,CZ_KEY_LEFT);
        break;
    case READER: case INDEX_PAGE: case DIFF: case CHECKS:
        if (step) scroll(b,step);
        else if (b->screen==READER) {
            b->item=0;
            open_text(b,MESSAGE);
        } else if (b->screen==DIFF) {
            b->reversed=!b->reversed;
            open_text(b,DIFF);
        }
        break;
    }
    return true;
}

static void run(void *arg)
{
    (void)arg;
    browser_t *b=cz_calloc(1,sizeof *b);
    if (!b) return;
    list_repos(b);
    if (b->nrepos==1) open_repo(b,b->repos[0]);
    while (!b->quit) {
        draw(b);
        cz_ui_event_t ev;
        int type=cz_ui_get_event(&ev,-1);
        if (type==CZ_UI_EV_QUIT) break;
        if (!cz_ui_key_down(&ev)) continue;
        if (ev.key.action==CZ_KEY_REPEAT && ev.key.code!=CZ_KEY_UP && ev.key.code!=CZ_KEY_DOWN)
            continue;
#ifdef CZ_CZGITFS
        if (b->screen==INDEX_MENU && (ev.key.mods & CZ_MOD_CTRL) && ev.key.code==CZ_KEY_K) {
            int op=work_op(b,b->work_row);
            if (op!=ADD && op!=UNSTAGE) continue;
            const czgit_tip_t *tip=&b->h.tips[b->branch];
            const czgit_file_row_t *file=&b->reply.files[b->work_row-b->reply.pending-b->reply.first];
            char path[512];
            if (snprintf(path,sizeof path,CZGIT_ROOT "%s/%s",tip->tree,file->path)>=(int)sizeof path)
                continue;
            int rc=czgit_ui_file(path,NULL,NULL);
            if (rc==CZ_GIT_QUIT) break;
            if (rc==CZ_GIT_COMMITTED) {
                char branch[sizeof tip->name];
                strcpy(branch,tip->name);
                if (!refresh(b,branch)) list_repos(b);
            }
            else work_open(b,b->work_row);
            continue;
        }
#endif
        if (!navigate(b,ev.key.code)) break;
    }
    cz_free(b->offsets);
    cz_free(b);
}

CZ_APP(czgit, .title="czgit", .glyph='G', .color=GREEN, .main=run,
       .order=36, .flags=CZ_APP_F_FULLSCREEN);
#endif
