#ifdef CZ_CZGIT
#include <cz/czgit_ui.h>
#include <cz/ui.h>
#include <cz/mem.h>
#include <cz/utf8.h>
#include <stdio.h>
#include <string.h>

int czgit_ui_commit(czgit_request_t *q, czgit_reply_t *out, int staged, const char *token)
{
    if (!staged) { cz_ui_toast("コミットするファイルを追加",1600); return CZ_GIT_CANCEL; }
    if (strlen(token)!=64) {
        cz_ui_toast("Reload the index or update czgitfs",2200);
        return CZ_GIT_CANCEL;
    }
    char prompt[160];
    snprintf(prompt,sizeof prompt,"%s  /  %d staged",q->branch,staged);
    q->op=CZGIT_RECORD;
    q->slot=CZ_GUARDED_COMMIT;
    q->offset=0;
    strcpy(q->path,token);
    q->message[0]=0;
    if (cz_ui_input("czgit commit -m",prompt,q->message,sizeof q->message,false)<=0 ||
        !cz_ui_confirm(prompt,q->message)) return CZ_GIT_CANCEL;
    if (czgit_read(q,out)) {
        cz_ui_toast(out->error,2200);
        return CZ_GIT_ERROR;
    }
    return CZ_GIT_COMMITTED;
}

int czgit_ui_stage(czgit_request_t *q, czgit_reply_t *out, bool remove)
{
    q->op=remove ? CZGIT_UNSTAGE : CZGIT_STAGE;
    if (czgit_read(q,out)) {
        cz_ui_toast(out->error,2200);
        return CZ_GIT_ERROR;
    }
    return remove ? CZ_GIT_REMOVED : CZ_GIT_ADDED;
}

#ifdef CZ_CZGITFS
int czgit_ui_choose_tree(char name[256])
{
    typedef struct { char tree[CZGIT_REPO], branch[80]; } row_t;
    enum { MAX_ROWS = 128 };
    czgit_reply_t *out = cz_malloc(sizeof(*out));
    row_t *rows = cz_malloc(MAX_ROWS * sizeof(*rows));
    const char **items = cz_malloc(2 * (MAX_ROWS + 1) * sizeof(*items));
    int selected = -1, n = 1;
    if (!out || !rows || !items) goto done;
    const char **branches = items + MAX_ROWS + 1;
    items[0] = "../";
    branches[0] = NULL;
    char repos[CZGIT_REPOS][CZGIT_REPO];
    int count = czgit_repo_list(repos, CZGIT_REPOS);
    for (int r = 0; r < count; r++) {
        czgit_request_t q = {.op = CZGIT_HISTORY};
        strcpy(q.repo, repos[r]);
        if (czgit_read(&q, out)) continue;
        for (int i = 0; i < out->history.branches && n <= MAX_ROWS; i++) {
            const czgit_tip_t *t = &out->history.tips[i];
            if (!*t->tree) continue;
            row_t *row = &rows[n-1];
            strcpy(row->tree, t->tree);
            snprintf(row->branch, sizeof row->branch, "%.76s", t->name);
            items[n] = row->tree;
            branches[n++] = row->branch;
        }
    }
    if (n == 1) cz_ui_message("czgit", "No worktrees");
    else selected = cz_ui_menu_ex("/wt", items, branches, n, 0);
    if (selected == 0) strcpy(name, "../");
    if (selected > 0) snprintf(name, 256, "%s/", items[selected]);
done:
    cz_free(items);
    cz_free(rows);
    cz_free(out);
    return selected >= 0;
}

/* Wrap at glyph boundaries. Keep only one service page and the offsets
 * needed to go back, even for a full 256 KiB replacement. */
typedef struct { u16 at, bytes; char kind; } patch_row_t;
typedef struct { int start; char continuation; } patch_page_t;

static int patch(czgit_request_t *q, czgit_reply_t *out, const char *title)
{
    enum { VISIBLE = 9, MAX_PAGES = 512 };
    patch_row_t *rows = cz_malloc(CZGIT_PAGE * sizeof(*rows));
    patch_page_t *pages = cz_calloc(MAX_PAGES, sizeof(*pages));
    int result = -1, page = 0, top = 0;
    if (!rows || !pages) goto done;
    for (;;) {
        q->offset = pages[page].start;
        if (czgit_read(q, out)) break;
        const char *p = out->text;
        char kind = pages[page].continuation;
        int count = 0;
        while (*p) {
            if (!kind) kind = *p;
            const char *start = p;
            int width = 0;
            while (*p && *p != '\n') {
                const char *next = p;
                cz_utf8_next(&next);
                width += cz_gfx_text_width_n(p, next-p, &cz_font_8x16);
                if (width > 302 && start != p) break;
                p = next;
            }
            rows[count++] = (patch_row_t){start-out->text, p-start, kind};
            if (*p == '\n') { p++; kind = 0; }
        }
        if (!count) { result = 0; break; }
        int last = count > VISIBLE ? count - VISIBLE : 0;
        if (top > last) top = last;
        for (;;) {
            cz_gfx_clear(CZ_RGB(19,24,28));
            cz_gfx_fill_rect(0,0,320,20,CZ_RGB(33,55,70));
            cz_gfx_text(5,2,title,&cz_font_8x16,CZ_RGB(115,213,255),CZ_RGB(33,55,70));
            cz_gfx_text_fit(126,2,strrchr(q->path,'/')+1,188,&cz_font_8x16,0xffff,CZ_RGB(33,55,70));
            for (int i=top; i<count && i<top+VISIBLE; i++) {
                patch_row_t r = rows[i];
                u16 bg = r.kind=='+' ? CZ_RGB(13,56,43) : r.kind=='-' ? CZ_RGB(70,32,38) : CZ_RGB(19,24,28);
                u16 fg = r.kind=='+' ? CZ_RGB(140,255,188) : r.kind=='-' ? CZ_RGB(255,164,155) :
                         r.kind=='@' ? CZ_RGB(106,192,246) : 0xffff;
                int y = 22 + (i-top)*16;
                cz_gfx_fill_rect(0,y,320,16,bg);
                cz_gfx_text_n(5,y,out->text+r.at,r.bytes,&cz_font_8x16,fg,bg);
            }
            if (top || page) cz_gfx_fill_rect(314,22,4,8,0xffff);
            if (top < last || out->more) cz_gfx_fill_rect(314,158,4,8,0xffff);
            cz_gfx_present();
            cz_ui_event_t ev;
            if (cz_ui_get_event(&ev,-1)==CZ_UI_EV_QUIT) { result = CZ_GIT_QUIT; goto done; }
            if (!cz_ui_key_down(&ev)) continue;
            int key = ev.key.code;
            if (key == CZ_KEY_ESC || key == CZ_KEY_LEFT || key == CZ_KEY_ENTER) {
                result = CZ_GIT_CANCEL;
                goto done;
            }
            if (key == CZ_KEY_UP) {
                if (top) top--;
                else if (page) { page--; top = CZGIT_PAGE; break; }
            } else if (key == CZ_KEY_DOWN || key == CZ_KEY_RIGHT) {
                if (top < last) top++;
                else if (out->more) {
                    if (++page == MAX_PAGES) goto done;
                    pages[page] = (patch_page_t){q->offset + (int)(p-out->text),kind};
                    top = 0;
                    break;
                }
            }
        }
    }
done:
    cz_free(pages);
    cz_free(rows);
    return result;
}

/* Never reconstruct a path from a clipped menu label. The saved buffer is
 * checked after the service snapshot and that snapshot is checked on write. */
int czgit_file_status(const char *path, czgit_request_t *request, czgit_reply_t *out)
{
    if (strncmp(path, CZGIT_ROOT, strlen(CZGIT_ROOT))) return -1;
    const char *tree = path + strlen(CZGIT_ROOT);
    size_t n = strcspn(tree, "/");
    if (!n || !tree[n]) return -1;
    czgit_request_t q = {.op = CZGIT_HISTORY};
    czgit_repo_of(path, q.repo);
    if (czgit_read(&q, out)) return -1;
    czgit_history_t *h = &out->history;
    for (int i = 0; i < h->branches; i++) {
        czgit_tip_t *t = &h->tips[i];
        if (strlen(t->tree) != n || strncmp(tree, t->tree, n)) continue;
        strcpy(q.branch, t->name);
        strcpy(q.other, t->tree);
        strcpy(q.oid, h->items[t->rev].oid);
        break;
    }
    if (!*q.branch || strlcpy(q.path, path, sizeof q.path) >= sizeof q.path) return -1;
    q.op = CZGIT_STATUS;
    q.slot = CZ_FILE_PATCH;
    if (czgit_read(&q, out) || strlen(out->text) < 2) return -1;
    *request = q;
    return 0;
}

int czgit_ui_file(const char *path, czgit_match_fn matches, const void *context)
{
    czgit_request_t q;
    czgit_reply_t *out = cz_malloc(sizeof(*out));
    int rc = -1;
    if (!out) return rc;
    if (czgit_file_status(path, &q, out)) goto done;
    if (matches && !matches(context, path)) { rc = CZ_GIT_STALE; goto done; }
    strlcpy(q.message, out->text, sizeof q.message);
    char title[400];
    snprintf(title, sizeof title, "%s  /  %s", q.branch, strrchr(path, '/') + 1);
    char token[65], commit[48];
    strcpy(token, out->token);
    int staged = out->total;
    const char *labels[5];
    enum czgit_op ops[5];
    int count = 0;
    if (q.message[1] == 'M') {
        labels[count] = "diff";
        ops[count++] = CZGIT_PENDING;
    }
    if (q.message[1] != '-') {
        labels[count] = q.message[1] == '?' ? "add    (untracked)" : "add";
        ops[count++] = CZGIT_STAGE;
    }
    if (q.message[0] == 'S') {
        labels[count] = "diff --cached";
        ops[count++] = CZGIT_CACHED;
        labels[count] = "restore --staged";
        ops[count++] = CZGIT_UNSTAGE;
        snprintf(commit,sizeof commit,"commit  (%d staged)",staged);
        labels[count] = commit;
        ops[count++] = CZGIT_RECORD;
    }
    rc = 0;
    if (!count) cz_ui_message(title, "No changes");
    while (count) {
        int i = cz_ui_menu(title, labels, count, 0);
        if (i < 0) break;
        q.op = ops[i];
        q.offset = 0;
        if (q.op == CZGIT_STAGE || q.op == CZGIT_UNSTAGE) {
            rc = czgit_ui_stage(&q,out,q.op==CZGIT_UNSTAGE);
            break;
        }
        if (q.op == CZGIT_RECORD) {
            rc = czgit_ui_commit(&q,out,staged,token);
            break;
        }
        rc = patch(&q, out, labels[i]);
        if (rc) break;
    }
done:
    cz_free(out);
    return rc;
}
#endif

#endif
