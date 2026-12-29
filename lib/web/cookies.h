/* The cookies of the Web app (RFC 6265bis) and the names of web sites.  Portable: the time comes from outside, and
 * nothing here waits or yields.  Tests: tests/host/web/cookies_test.c. */
#pragma once
#include <cz/types.h>

typedef struct web_jar web_jar_t;

/* Who asks, or whose answer it is.  Without WEB_COOKIE_SAME_SITE only a navigation may ask at all. */
enum {
    WEB_COOKIE_SCRIPT    = 1 << 0,   /* document.cookie: HttpOnly ones do not exist */
    WEB_COOKIE_SAME_SITE = 1 << 1,   /* the site itself asks, or a person: SameSite=Strict too */
    WEB_COOKIE_POST      = 1 << 2,   /* a navigation from elsewhere that is no GET: not even Lax */
};
#define WEB_COOKIE_MAX   4096        /* name and value */
#define WEB_COOKIES_SITE 50
#define WEB_COOKIES_ALL  500
#define WEB_COOKIES_KB   512         /* memory of all */

web_jar_t *web_jar_new(void);        /* NULL: no memory */
void web_jar_free(web_jar_t *j);
/* The rights of a request to url (and of its answer) that `from` caused: the page with the link or the form, NULL for a
 * person.  method: of this hop. */
int  web_cookie_rights(const char *url, const char *from, const char *method);
/* One Set-Cookie value, or what a script assigns to document.cookie.  false: refused. */
bool web_jar_set(web_jar_t *j, const char *url, const char *line, size_t len, int flags, i64 now);
/* "a=1; b=2" for a request to url, cut to whole cookies; its length. */
size_t web_jar_get(web_jar_t *j, const char *url, int flags, i64 now, char *out, size_t cap);
/* Those of a site ("example.com": it and everything below it), NULL: all.  How many went. */
int  web_jar_forget(web_jar_t *j, const char *site);
/* The nth site with cookies and how many it has; false after the last. */
bool web_jar_site(const web_jar_t *j, int nth, char *site, size_t n, int *count);
bool web_jar_changed(const web_jar_t *j);
/* Those with an expiry, as text for a file (free it), and back.  save clears `changed`. */
char *web_jar_save(web_jar_t *j, i64 now, size_t *len);
void web_jar_load(web_jar_t *j, const char *text, size_t len, i64 now);

/* ---- addresses ---- */
/* scheme://host:port; 0: none */
size_t web_origin(const char *url);
bool web_same_origin(const char *a, const char *b);
/* The host of an address in small letters, without its port; false: none, or too long. */
bool web_host(const char *url, char *host, size_t n);
/* The part of a host name that somebody owns, by a cautious rule of our own ("b.co.jp" of "a.b.co.jp"); all of it
 * when in doubt, for addresses by number and for names without a dot. */
const char *web_owned(const char *host);
/* Same scheme, and the same owner? */
bool web_same_owner(const char *a, const char *b);
/* scheme and host in small letters, no default port, no "." and ".." in the path, no fragment.  In place. */
void web_url_tidy(char *url);
/* What Referer says to `to` about `from` (strict-origin-when-cross-origin; policy: 'n' no-referrer, 'o' origin,
 * 's' same-origin).  "" for nothing. */
void web_referrer(const char *from, const char *to, char policy, char *out, size_t n);
i64  web_cookie_date(const char *s, size_t len);     /* -1: not a date */
