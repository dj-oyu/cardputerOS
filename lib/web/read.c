/* A page read without a window (cz/web.h), for the agent of ZClaw and `web read`.  It is the one engine of the Web app, so only one
 * of the two runs: the app has precedence. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/proc.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/web.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "cookies.h"
#include "load.h"
#include "plain.h"

#define SCRIPTS_MS  20000                /* then the page is taken as it is */
#define QUIET_MS    1000                 /* the scripts have nothing to do and changed nothing for so long */
#define LOADS_MS    5000                 /* ... while something is still being loaded */
#define MOVES       5                    /* location = ... */

cz_mutex_t web_alone = CZ_MUTEX_INIT(web_alone);

static struct {
    bool on, leave;
    cz_sem_t news;
    char host[256];                      /* of the address asked for */
    web_view_t *v;
} R;

bool web_reading(void) { return R.on; }

void web_tell(void)
{
    if (R.on)
        cz_sem_post(&R.news);
    else
        cz_ui_request_tick();
}

void web_read_leave(void)
{
    R.leave = true;
    if (R.on)
        cz_sem_post(&R.news);
}

static bool stopping(void) { return R.leave || cz_proc_stopping(); }

/* The host of an address, without port and brackets. */
static bool host_of(const char *url, char *host, size_t len)
{
    char part[300];
    size_t n = strcspn(url, ":");
    if (strncmp(url + n, "://", 3))
        return false;
    url += n + 3;
    n = strcspn(url, "/?#");
    /* what others may read differently is refused */
    if (n >= sizeof part || memchr(url, '@', n) || memchr(url, '\\', n))
        return false;
    snprintf(part, sizeof part, "%.*s", (int)n, url);
    u16 port;
    return !cz_split_hostport(part, host, len, &port) && *host;
}

bool web_read_may(const char *url)
{
    char host[256];
    cz_ipaddr_t ip[8];
    if (!R.on)
        return true;
    if (strncasecmp(url, "http:", 5) && strncasecmp(url, "https:", 6))
        return !strncasecmp(url, "data:", 5);
    if (!host_of(url, host, sizeof host))
        return false;
    if (!strcasecmp(host, R.host))
        return true;
    int n = cz_dns_resolve_all(host, 0, ip, CZ_ARRAY_SIZE(ip), 8000);
    for (int i = 0; i < n; i++)
        if (web_is_private(&ip[i]) || cz_net_is_own(&ip[i]))
            return false;
    return n > 0;
}

/* Waits for the engine; false: it failed, see v->err. */
static bool done(void)
{
    while (!web_engine_wait(0)) {
        if (stopping())
            web_engine_cancel();
        cz_sem_wait(&R.news, 500);
    }
    return !R.v->rc;
}

static bool open_url(const char *url, const char *from, bool plain)
{
    web_js_stop();
    web_nav.from = from;
    web_engine_run(WEB_OP_FETCH, 0, url);
    bool ok = done();
    memset(&web_nav, 0, sizeof web_nav);
    if (ok) {
        web_engine_run(WEB_OP_OPEN, 0, NULL);
        ok = done();
    }
    if (ok) {
        web_visit_add(R.v->url, from, NULL, false, false);
        if (!plain)
            web_js_start();
    }
    return ok;
}

/* Until the scripts have built the page.  False: a page that they wanted instead did not come. */
static bool settle(void)
{
    static web_js_news_t n;
    u64 start = cz_time_ms(), quiet = start;
    bool loading = false;
    for (int moves = 0; web_js_running() && !stopping();) {
        web_js_look(&n, 0);
        u64 now = cz_time_ms();
        if (n.why == WEB_JS_BLANK) {
            char *u = strdup(R.v->url);
            bool ok = u && open_url(u, NULL, true);
            cz_free(u);
            return ok;
        }
        if (n.go[0] && moves++ < MOVES && web_allowed(R.v->url, n.go) && !strncmp(n.go, "http", 4)) {
            char *from = strdup(R.v->url), *to = strdup(n.go);
            bool ok = from && to && open_url(to, from, false);
            cz_free(from);
            cz_free(to);
            if (!ok)
                return false;
            quiet = cz_time_ms();
            continue;
        }
        bool was = loading;
        loading = web_load_busy();
        if ((n.changed & WEB_NEWS_PAGE) || !web_js_resting() || (was && !loading))     /* what came is yet to be shown */
            quiet = now;
        if (now - quiet >= (loading ? LOADS_MS : QUIET_MS) || now - start >= SCRIPTS_MS)
            break;
        cz_sem_wait(&R.news, 250);
    }
    return true;
}

static int take(bool links, size_t max, char **text, char *err, size_t errn)
{
    char *md;
    size_t n;
    int rc = web_engine_save(WEB_SAVE_MARKDOWN, 1, 0, &md, &n);
    if (rc == WEB_DOM_LOST) {
        snprintf(err, errn, "This page is too much for the browser.");
        return -CZ_EIO;
    }
    n = md ? web_plain(md, n, links) : 0;
    size_t cut = web_plain_cut(md, n, max);
    char head[sizeof R.v->title + WEB_URL_MAX + 8];
    int h = snprintf(head, sizeof head, "%s\n%s\n\n", R.v->title, R.v->url);
    char *all = cut ? cz_malloc((size_t)h + cut + 1) : NULL;
    if (all) {
        memcpy(all, head, (size_t)h);
        memcpy(all + h, md, cut);
        all[(size_t)h + cut] = 0;
        for (char *p = all; p < all + h + cut; p++)     /* it goes on as a C string */
            *p = *p ? *p : ' ';
    }
    cz_free(md);
    *text = all;
    if (!all)
        snprintf(err, errn, cut ? "Out of memory." : "There is no text on this page.");
    return all ? cut < n : cut ? -CZ_ENOMEM : -CZ_ENOENT;
}

int cz_web_read(const char *url, bool links, size_t max, char **text, char *err, size_t errn)
{
    *text = NULL;
    err[0] = 0;
    char host[sizeof R.host];
    if (strlen(url) >= WEB_URL_MAX || (strncasecmp(url, "http://", 7) && strncasecmp(url, "https://", 8)) || !host_of(url, host, sizeof host)) {
        snprintf(err, errn, "Only http and https addresses can be read.");
        return -CZ_EINVAL;
    }
    if (!cz_mutex_trylock(&web_alone)) {
        snprintf(err, errn, R.on ? "Another page is being read." : "The Web app is open. Leave it first.");
        return -CZ_EBUSY;
    }
    memset(&R, 0, sizeof R);
    cz_sem_init(&R.news, 0);
    snprintf(R.host, sizeof R.host, "%s", host);
    R.on = true;
    u64 t = cz_time_ms();
    int rc = -CZ_ENOMEM;
    R.v = web_engine_start();
    if (R.v) {
        web_state_open();
        web_cached_open();
        bool ok = open_url(url, NULL, false) && settle();
        if (stopping()) {
            rc = -CZ_ECANCELED;
            snprintf(err, errn, R.leave ? "The Web app was opened." : "Stopped");
        } else if (!ok) {
            rc = R.v->rc ? R.v->rc : -CZ_EIO;
            snprintf(err, errn, "%s", R.v->err);
        } else if (R.v->status >= 400) {
            rc = -CZ_ENOENT;
            snprintf(err, errn, "HTTP %d", R.v->status);
        } else {
            rc = take(links, max, text, err, errn);
        }
        web_js_stop();
        web_engine_stop();
        web_state_close();
        web_cached_close();
    } else {
        snprintf(err, errn, "Out of memory.");
    }
    CZ_LOGI("web", "read without a window: %d, %u ms", rc, (unsigned)(cz_time_ms() - t));      /* no addresses in the log */
    R.on = false;
    cz_mutex_unlock(&web_alone);
    return rc;
}

int web_read_shell(cz_tty_t *tty, int argc, char **argv)
{
    bool links = argc == 4 && !strcmp(argv[3], "links");
    if (argc != 3 && !links)
        return 2;
    char url[WEB_URL_MAX], err[160], *text;
    web_url_of_text(argv[2], url, sizeof url);
    int rc = cz_web_read(url, links, 1u << 20, &text, err, sizeof err);
    if (rc < 0)
        cz_tty_printf(tty, "web: %s\n", err);
    else
        cz_tty_write(tty, text, strlen(text));
    cz_free(text);
    return rc < 0;
}
#endif
