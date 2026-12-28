/* Key A: a question to ZClaw about the page shown.  Its main text goes along, to the inference server that the user has chosen. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/ui.h>
#include <cz/zclaw.h>
#include <stdio.h>
#include <string.h>
#include "appkit.h"
#include "load.h"
#include "plain.h"

#ifndef CZ_ZCLAW
bool web_ask_ready(void) { return false; }
bool web_ask(const web_view_t *v) { (void)v; return false; }
void web_ask_go(void) {}
#else
#define KB_DEFAULT  48

static char question[256];
static char *page;                       /* to be sent once the browser is closed */

bool web_ask_ready(void) { return cz_zclaw_enabled(); }

bool web_ask(const web_view_t *v)
{
    char server[128], say[256], *md;
    size_t n;
    if (!cz_zclaw_server(server, sizeof server)) {
        ak_message("Ask ZClaw", "Choose an inference server first: Settings, ZClaw.");
        return false;
    }
    if (!cz_setting_get_int("zclaw.online", 1)) {
        ak_message("Ask ZClaw", "Settings, ZClaw: the network is off for it.");
        return false;
    }
    if (cz_zclaw_state()->busy) {
        ak_message("Ask ZClaw", "ZClaw is still busy.");
        return false;
    }
    if (cz_zclaw_undecided()) {
        ak_message("Ask ZClaw", "ZClaw has an edit that waits for your yes or no.");
        return false;
    }
    ak_busy("Ask ZClaw", "Reading the page", -1, 0);
    web_engine_save(WEB_SAVE_MARKDOWN, 1, 0, &md, &n);
    n = md ? web_plain(md, n, false) : 0;
    size_t all = n;
    n = web_plain_cut(md, n, (size_t)CZ_MAX(4, CZ_MIN(cz_setting_get_int("web.ask_kb", KB_DEFAULT), 192)) << 10);
    if (!n) {
        cz_free(md);
        ak_message("Ask ZClaw", "There is no text on this page.");
        return false;
    }
    question[0] = 0;
    bool ok = cz_ui_input("Ask about this page", "Question (empty: a summary)", question, sizeof question, false) >= 0;
    if (ok) {
        char part[32] = "";
        if (n < all)
            snprintf(part, sizeof part, " (the first %u%%)", (unsigned)((u64)n * 100 / all));
        snprintf(say, sizeof say, "Send the text of this page, %u KB%s, to %s?", (unsigned)((n + 1023) / 1024), part, server);
        ok = cz_ui_confirm("Ask ZClaw", say);
    }
    /* no query: it may hold what is only meant for the site */
    size_t cap = n + sizeof v->title + WEB_URL_MAX + 64;
    cz_free(page);
    page = ok ? cz_malloc(cap) : NULL;
    if (page) {
        int h = snprintf(page, cap, "%s\n%.*s%s\n\n", v->title, (int)strcspn(v->url, "?#"), v->url, n < all ? "\n(only its beginning)" : "");
        memcpy(page + h, md, n);
        page[(size_t)h + n] = 0;
        for (char *p = page; p < page + h + n; p++)
            *p = *p ? *p : ' ';
        ak_busy("Ask ZClaw", "Closing the page", -1, 0);
        cz_gfx_present();
    } else if (ok) {
        ak_message("Ask ZClaw", "Out of memory.");
    }
    cz_free(md);
    return page != NULL;
}

/* Only now: ZClaw may have to be compiled first, which takes the memory that the page and its scripts had. */
void web_ask_go(void)
{
    if (!page)
        return;
    size_t n = strlen(page);
    int rc = cz_zclaw_ask_page(question, page, !cz_ui_should_quit());        /* after HOME it stays there */
    cz_free(page);
    page = NULL;
    CZ_LOGI("web", "asked about a page, %u KB: %d", (unsigned)((n + 1023) / 1024), rc);
    if (rc)
        ak_message("Ask ZClaw", rc == -CZ_EBUSY ? "ZClaw is still busy." : "ZClaw did not start.");
}
#endif
#endif
