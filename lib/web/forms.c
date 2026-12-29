/* Forms in the Web app: which control has the keyboard, what the keys and presses do to it, the input method, the
 * lists to choose from, and sending.  What is in the controls belongs to the renderer (blood/forms.blood).  While
 * the scripts of the page run, keys and presses go to forms.js, which does the same with the same operations; what
 * needs a window of the app (a list, a date) comes back here. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/ime_skk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "appkit.h"
#include "web.h"

#define MAX_CHOICES 500

/* What is what, as in blood/forms.blood. */
enum { K_NONE = 0, K_TEXT, K_AREA, K_BOX, K_RADIO, K_SELECT, K_SUBMIT, K_RESET, K_BUTTON, K_HIDDEN, K_FILE, K_RANGE, K_DATE, K_FORM, K_LINK, K_FRAME };
enum { I_CHECKED = 0x100, I_READONLY = 0x400, I_MULTIPLE = 0x800, I_PASSWORD = 0x2000 };
enum { E_INSERT = 0, E_BACK, E_DELETE, E_LEFT, E_RIGHT, E_HOME, E_END, E_UP, E_DOWN, E_ALL, E_STEP_UP, E_STEP_DOWN, E_KEEP = 256 };
enum { R_FORM = 0, R_CONTROL, R_DEFAULT, R_NEXT, R_BEFORE };
enum { D_REQUEST = 1, D_CHECKED = 4 };
enum { TOO_LONG = -4, INVALID = -5 };

static struct {
    int id;                      /* the control that has the keyboard, -1 */
    u32 info;
    int x, y, h;                 /* its caret on the page, or itself */
    bool typing;                 /* keys are letters for it */
    bool fresh;                  /* the page's styles may depend on what was done */
#ifdef CZ_IME_SKK
    cz_ime_t *ime;
#endif
} F = { .id = -1 };

static int ask(u32 op, int a, int b, int c, const char *s, const char **text, size_t *n)
{
    int rc = web_engine_dom(op, (u32)a, (u32)b, (u32)c, s, s ? strlen(s) : 0, NULL, 0, text, n);
    F.fresh |= op == WEB_FORM_CHECK || op == WEB_FORM_PICK || (op == WEB_FORM_PUT && b == 2) || (op == WEB_FORM_FOCUS && rc > 1);
    return rc;
}

static bool taken(void)
{
    bool fresh = F.fresh;
    F.fresh = false;
    return fresh;
}

static int tell(u32 op, int a, int b, int c, const char *s)
{
    const char *text;
    size_t n;
    return ask(op, a, b, c, s, &text, &n);
}

/* A copy of what an operation answers; free it. */
static char *text_of(u32 op, int a, int b, int c, size_t *n, int *rc)
{
    const char *text;
    *rc = ask(op, a, b, c, NULL, &text, n);
    char *out = malloc(*n + 1);
    if (out) {
        memcpy(out, text, *n);
        out[*n] = 0;
    }
    return out;
}

static u32 kind(void) { return F.id < 0 ? K_NONE : F.info & 255; }
int  web_form_focus(void) { return F.id; }
bool web_form_typing(void) { return F.typing; }
bool web_form_is_control(u32 info) { return (info & 255) != K_NONE && (info & 255) != K_LINK && (info & 255) != K_FRAME; }

static void close_ime(void)
{
#ifdef CZ_IME_SKK
    cz_ime_close(&F.ime);
#endif
}

void web_form_look(void)
{
    const char *text;
    size_t n;
    char t[64];
    unsigned info = 0;
    int x = 0, y = 0, h = 0, id = ask(WEB_FORM_STATE, -1, 0, 0, NULL, &text, &n);
    if (id < 0)
        id = -1;
    snprintf(t, sizeof t, "%.*s", (int)CZ_MIN(n, sizeof t - 1), text);
    if (id >= 0)
        sscanf(t, "%u %d %d %d", &info, &x, &y, &h);
    bool other = id != F.id, moved = other || x != F.x || y != F.y;
    bool typing = id >= 0 && ((info & 255) == K_TEXT || (info & 255) == K_AREA) && !(info & I_READONLY);
    F.id = id;
    F.info = info;
    F.x = x, F.y = y, F.h = h;
    if (other || typing != F.typing)
        close_ime();
    if (typing != F.typing)
        cz_ui_set_text_input(F.typing = typing);
    if (moved)
        web_app_focus(id, x, y, h, other);
}

void web_form_end(void)
{
    close_ime();
    if (F.typing)
        cz_ui_set_text_input(false);
    F.id = -1;
    F.info = 0;
    F.typing = false;
}

const char *web_form_hint(u32 info, bool chosen)
{
    static const char *const by_kind[] = {
        [K_TEXT] = "Enter send  Tab next  Esc done", [K_AREA] = "Enter new line  Tab next  Esc done", [K_BOX] = "Space tick  Enter send  Tab next",
        [K_RADIO] = "Up/Down choose  Enter send  Tab next", [K_SELECT] = "Enter list  Up/Down choose  Tab next", [K_SUBMIT] = "Enter press  Tab next",
        [K_RESET] = "Enter clear the form  Tab next", [K_BUTTON] = "Enter press  Tab next", [K_FILE] = "Files cannot be sent",
        [K_RANGE] = "Left/Right change  Tab next", [K_DATE] = "Enter change  Tab next" };
    static const char *const by_choice[] = {
        [K_TEXT] = "Enter type  <> next", [K_AREA] = "Enter type  <> next", [K_BOX] = "Enter tick  <> next", [K_RADIO] = "Enter choose  <> next",
        [K_SELECT] = "Enter list  <> next", [K_SUBMIT] = "Enter press  <> next", [K_RESET] = "Enter clear the form  <> next", [K_BUTTON] = "Enter press  <> next",
        [K_FILE] = "Files cannot be sent", [K_RANGE] = "Enter, then Left/Right change", [K_DATE] = "Enter change  <> next" };
    u32 k = info & 255;
    if (k >= CZ_ARRAY_SIZE(by_kind) || !by_kind[k])
        return "Enter press";
    if (!chosen && (info & I_READONLY) && (k == K_TEXT || k == K_AREA))
        return "Read only  Tab next";
    return chosen ? by_choice[k] : by_kind[k];
}

/* ---- windows of the app ---- */
/* The options of a <select> as a list. */
static bool choose_option(int id, bool many)
{
    bool changed = false;
    int at = -1;
    for (;;) {
        size_t n;
        int rc, count = 0;
        char *all = text_of(WEB_FORM_OPTIONS, id, 0, 0, &n, &rc);
        const char **items = malloc(MAX_CHOICES * sizeof *items);
        bool *off = calloc(MAX_CHOICES, sizeof *off);
        char *show = malloc(n + MAX_CHOICES * 8), *to = show;
        if (all && items && off && show) {
            for (char *l = all, *end; count < MAX_CHOICES && (end = strchr(l, '\n')); l = end + 1) {
                *end = 0;
                char *on = strchr(l, ' ');                /* "NODE CHOSEN DISABLED LABEL" */
                if (!on || strlen(on) < 5)
                    continue;
                if (on[1] == '1' && at < 0)
                    at = count;
                off[count] = on[3] == '1';
                items[count++] = to;
                to += sprintf(to, "%s%s%s", on[3] == '1' ? "-- " : "", many ? on[1] == '1' ? "[x] " : "[ ] " : "", on + 5) + 1;
            }
        }
        int i = count ? cz_ui_menu(many ? "Choose, Esc when done" : "Choose", items, count, CZ_MAX(at, 0)) : -1;
        bool was = i >= 0 && many && !off[i] && items[i][1] == 'x';
        if (i >= 0 && !off[i])
            changed |= tell(WEB_FORM_PICK, id, i, many ? was ? 2 : 1 : 0, NULL) == 1;
        else if (i >= 0)
            cz_ui_toast("This one cannot be chosen", 1500);
        free(all);
        free(items);
        free(off);
        free(show);
        at = i;
        if (i < 0 || !many)
            return changed;
    }
}

static bool ask_value(int id)
{
    static const struct { const char *type, *title, *form; } forms[] = {
        { "date", "Date", "YYYY-MM-DD" }, { "time", "Time", "HH:MM" }, { "month", "Month", "YYYY-MM" }, { "week", "Week", "YYYY-Wnn" },
        { "datetime-local", "Date and time", "YYYY-MM-DDTHH:MM" }, { "color", "Colour", "#rrggbb" } };
    size_t n;
    int rc;
    char *type = text_of(WEB_FORM_INFO, id, 0, 0, &n, &rc), value[40];
    char *old = text_of(WEB_FORM_VALUE, id, 0, 0, &n, &rc);
    bool changed = false;
    snprintf(value, sizeof value, "%s", old ? old : "");
    for (unsigned i = 0; type && i < CZ_ARRAY_SIZE(forms); i++) {
        if (strcmp(type, forms[i].type) || cz_ui_input(forms[i].title, forms[i].form, value, sizeof value, false) < 0)
            continue;
        changed = tell(WEB_FORM_PUT, id, 1, 0, value) == 1;
        if (value[0] && ask(WEB_FORM_VALUE, id, 0, 0, NULL, &(const char *){ NULL }, &n) >= 0 && !n)
            cz_ui_toast("Not in this form: that is left empty", 2500);
    }
    free(type);
    free(old);
    return changed;
}

static bool change_in_window(int id, u32 info)
{
    if ((info & 255) == K_SELECT)
        return choose_option(id, info & I_MULTIPLE);
    return (info & 255) == K_DATE && !(info & I_READONLY) && ask_value(id);
}

/* ---- what keys and presses do while no script runs (forms.js, `acts` and `activation`) ---- */
static void focus(int id, bool pointer)
{
    if (tell(WEB_FORM_FOCUS, id, pointer, 0, NULL) < 0)
        return;
    web_form_look();
}

static void submit(int form, int by)
{
    size_t n;
    int rc;
    char *r = text_of(WEB_FORM_DATA, form, by, D_REQUEST | D_CHECKED, &n, &rc);
    if (r && rc == INVALID) {
        char *why = strchr(r, ' ');
        focus(atoi(r), false);
        web_app_draw(taken());
        cz_ui_toast(why ? why + 1 : r, 3000);
    } else if (r && rc == TOO_LONG) {
        ak_message("Web", "The form is too large to send.");
    } else if (r && rc > 0) {
        web_app_send(r, n, rc == 2);
    }
    free(r);
}

/* Enter in a field: as if its button was pressed. */
static void submit_from(int id)
{
    int form = tell(WEB_FORM_RELATED, id, R_FORM, 0, NULL);
    int by = form < 0 ? -2 : tell(WEB_FORM_RELATED, form, R_DEFAULT, 0, NULL);
    if (by >= -1)
        submit(form, by);
}

void web_form_press(int id, int x, int y)
{
    u32 info = (u32)tell(WEB_FORM_INFO, id, 0, 0, NULL), k = info & 255;
    int form = tell(WEB_FORM_RELATED, id, R_FORM, 0, NULL);
    bool pointer = y >= 0;
    focus(id, pointer);
    if (k == K_TEXT || k == K_AREA || k == K_RANGE) {
        if (pointer)
            tell(WEB_FORM_POINT, id, x, y, NULL);
        else if (k != K_RANGE)
            tell(WEB_FORM_EDIT, id, E_END, 0, NULL);
    } else if (k == K_BOX) {
        tell(WEB_FORM_CHECK, id, !(info & I_CHECKED), 0, NULL);
    } else if (k == K_RADIO) {
        tell(WEB_FORM_CHECK, id, 1, 0, NULL);
    } else if (k == K_FILE) {
        cz_ui_toast("This browser cannot send files", 2500);
    } else if (k == K_RESET && form >= 0) {
        tell(WEB_FORM_PUT, form, 2, 0, NULL);
    } else if (k == K_SUBMIT && form >= 0) {
        submit(form, id);
        return;                                        /* there may be another page now */
    } else {
        change_in_window(id, info);
    }
    web_form_look();
}

static void go_on(bool back)
{
    int from = F.id >= 0 ? F.id : web_app_chosen(), what = back ? R_BEFORE : R_NEXT;
    int to = tell(WEB_FORM_RELATED, from, what, 0, NULL);
    if (to < 0 && from >= 0)
        to = tell(WEB_FORM_RELATED, -1, what, 0, NULL);
    if (to < 0)
        return;
    focus(to, false);
    if (kind() == K_TEXT)
        tell(WEB_FORM_EDIT, to, E_ALL, 0, NULL);
}

static void insert(const char *text)
{
    if (tell(WEB_FORM_EDIT, F.id, E_INSERT, 0, text) == TOO_LONG)
        cz_ui_toast("The text is too long", 1500);
}

static bool act(const cz_key_event_t *k)
{
    static const struct { u16 code; u8 how; } moves[] = {
        { CZ_KEY_BACKSPACE, E_BACK }, { CZ_KEY_DELETE, E_DELETE }, { CZ_KEY_LEFT, E_LEFT }, { CZ_KEY_RIGHT, E_RIGHT },
        { CZ_KEY_HOME, E_HOME }, { CZ_KEY_END, E_END }, { CZ_KEY_UP, E_UP }, { CZ_KEY_DOWN, E_DOWN } };
    bool enter = k->code == CZ_KEY_ENTER || k->code == CZ_KEY_KPENTER, down = k->code == CZ_KEY_DOWN || k->code == CZ_KEY_RIGHT;
    bool arrow = down || k->code == CZ_KEY_UP || k->code == CZ_KEY_LEFT, ctrl = k->mods & (CZ_MOD_CTRL | CZ_MOD_ALT);
    u32 on = kind();
    if (k->code == CZ_KEY_TAB) {
        go_on(k->mods & CZ_MOD_SHIFT);
        return true;
    }
    if (on == K_TEXT || on == K_AREA) {
        if (enter && on == K_TEXT) {
            submit_from(F.id);
        } else if (enter) {
            insert("\n");
        } else if (ctrl) {
            if (k->ch == 'a')
                tell(WEB_FORM_EDIT, F.id, E_ALL, 0, NULL);
        } else if (k->ch >= ' ' && k->ch != 0x7f && k->code != CZ_KEY_BACKSPACE && k->code != CZ_KEY_DELETE) {
            char c[5] = "";
            int n = cz_utf8_encode(k->ch, c);
            c[CZ_MAX(n, 0)] = 0;
            insert(c);
        } else {
            unsigned i = 0;
            while (i < CZ_ARRAY_SIZE(moves) && moves[i].code != k->code)
                i++;
            if (i == CZ_ARRAY_SIZE(moves))
                return false;
            if (on != K_TEXT || i < 6 || tell(WEB_FORM_EDIT, F.id, down ? E_STEP_DOWN : E_STEP_UP, 0, NULL) < 0)
                tell(WEB_FORM_EDIT, F.id, moves[i].how | (k->mods & CZ_MOD_SHIFT ? E_KEEP : 0), 0, NULL);
        }
        return true;
    }
    if (on == K_NONE || on == K_LINK || ctrl)
        return false;
    if (enter && (on == K_BOX || on == K_RADIO || on == K_RANGE)) {
        submit_from(F.id);
    } else if (enter || k->code == CZ_KEY_SPACE) {
        if (k->action != CZ_KEY_REPEAT)
            web_form_press(F.id, 0, -1);
    } else if (arrow && (on == K_SELECT || on == K_RADIO || on == K_RANGE)) {
        if (on == K_RANGE)
            down = k->code == CZ_KEY_DOWN || k->code == CZ_KEY_LEFT;
        tell(WEB_FORM_EDIT, F.id, down ? E_STEP_DOWN : E_STEP_UP, 0, NULL);
    } else {
        return false;
    }
    return true;
}

/* ---- for web.c ---- */
bool web_form_key(const cz_key_event_t *k)
{
    int wants = web_js_wants();
    i32 how = k->mods | k->action << 8;
    if (k->action == CZ_KEY_RELEASED || cz_key_is_modifier(k->code)) {
        if (wants & (k->action == CZ_KEY_RELEASED ? 2 : 1))
            web_js_event(WEB_JS_KEY, k->code, how, 0);
        return true;
    }
    if (F.typing) {
#ifdef CZ_IME_SKK
        if (!(F.info & I_PASSWORD)) {
            char commit[CZ_IME_CAP + 1];
            web_form_place_ime();
            int n = cz_ime_filter(&F.ime, k, commit);
            web_form_place_ime();
            if (n == CZ_IME_PREEDIT)
                return true;
            if (n > 0) {
                commit[CZ_MIN(n, CZ_IME_CAP)] = 0;
                if (!web_js_text(commit)) {
                    insert(commit);
                    web_app_draw(false);
                }
                return true;
            }
        }
#endif
        if (k->code == CZ_KEY_ESC) {
            web_js_event(WEB_JS_KEY, k->code, how, 0);
            web_form_leave();
            return true;
        }
    } else if (k->code == CZ_KEY_ESC) {
        return false;                                  /* whatever a page wants */
    }
    if ((F.id >= 0 || (wants & 1) || (k->code == CZ_KEY_TAB && web_js_running())) && web_js_event(WEB_JS_KEY, k->code, how, (i32)k->ch))
        return true;                                   /* it comes back if the page has no use for it (web_js_key) */
    if (!act(k))
        return false;
    web_app_draw(taken());
    return true;
}

void web_form_place_ime(void)
{
#ifdef CZ_IME_SKK
    if (F.typing)
        cz_ime_cursor(F.ime, F.x - web_app_left(), F.y - web_app_top() + CZ_UI_APP_Y, F.h);
#endif
}

void web_form_leave(void)
{
    if (F.id < 0 || web_js_event(WEB_JS_LEAVE, 0, 0, 0))
        return;
    focus(-1, false);
    web_form_look();
    web_app_draw(taken());
}

void web_form_open(void)
{
    const char *text;
    size_t n;
    if (!web_js_running() && ask(WEB_DOM_QUERY, 0, 1, 0, "[autofocus]", &text, &n) >= 0 && n)
        focus(atoi(text), false);
    web_form_look();
}

/* A press beside the links: a label or the text around a control, or nothing, which takes the focus away. */
void web_form_press_at(int x, int y)
{
    int at = tell(WEB_DOM_AT, 0, x, y, NULL), to = at < 0 ? -1 : tell(WEB_FORM_RELATED, at, R_CONTROL, 0, NULL);
    if (to >= 0)
        web_form_press(to, 0, -1);
    else
        web_form_leave();
}

void web_form_news(void)
{
    size_t n;
    bool secret;
    int id = web_js_asked();
    if (id >= 0) {
        int info = tell(WEB_FORM_INFO, id, 0, 0, NULL);
        if (info >= 0 && change_in_window(id, (u32)info))
            web_js_event(WEB_JS_CHANGED, id, 0, 0);
        web_app_draw(taken());
    }
    char *r = web_js_request(&n, &secret);
    if (r)
        web_app_send(r, n, secret);
    cz_free(r);
}
#endif
