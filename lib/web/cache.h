/* The HTTP cache of the Web app (RFC 9111, a private one): what may be kept, how long it is good, and what a file of
 * the card says.  Portable: the time comes from outside, and nothing here waits or yields; cachefile.c has the card.
 * Tests: tests/host/web/cache_test.c. */
#pragma once
#include <cz/types.h>

typedef struct web_cache web_cache_t;
/* One answer.  It stays until web_kept_put(), also when the cache lets go of it meanwhile. */
typedef struct web_kept {
    char *head;                  /* its header lines, without Set-Cookie and those of the connection */
    u8  *body;                   /* NULL: on the card, or empty */
    size_t len;
    int  status;
    u32  file, at, sum;          /* on the card: which file (0: none), where, and web_cache_sum() of it */
} web_kept_t;

/* fetch()'s option `cache` */
enum { WEB_CACHE_DEFAULT = 0, WEB_CACHE_NO_STORE, WEB_CACHE_RELOAD, WEB_CACHE_NO_CACHE, WEB_CACHE_FORCE, WEB_CACHE_ONLY };
enum { WEB_KEPT_NONE = 0, WEB_KEPT_FRESH /* use it */, WEB_KEPT_ASK /* ask the server whether it still holds */ };

typedef struct {
    bool store, ask;             /* may be kept at all; not to be used without asking */
    bool checked;                /* it has an ETag or Last-Modified to ask with */
    i64  born, life;             /* when its age was 0, and how old it may become (seconds) */
} web_rules_t;
/* What the headers say of an answer that was asked for at `sent` and came at `now`. */
void web_cache_rules(int status, const char *headers, i64 sent, i64 now, web_rules_t *r);

web_cache_t *web_cache_new(size_t max);          /* bytes of memory; NULL: none */
void web_cache_free(web_cache_t *c);
/* A name for the answer to `url`: site is that of the page shown, how anything else that must be the same.  free it. */
char *web_cache_key(const char *site, const char *how, const char *url);
/* The answer under this name that fits the header lines of the request, or NULL.  *found: WEB_KEPT_*. */
web_kept_t *web_cache_find(web_cache_t *c, const char *key, const char *request, int mode, i64 now, int *found);
void web_kept_put(web_kept_t *k);
/* If-None-Match and If-Modified-Since lines; 0: nothing to ask with */
size_t web_cache_question(const web_kept_t *k, char *out, size_t cap);
/* Keeps a copy, or forgets what there was under this name if it may not be kept. */
bool web_cache_store(web_cache_t *c, const char *key, const char *request, int status, const char *headers, const void *body, size_t len,
                     i64 sent, i64 now);
/* The server says (304) that it still holds.  k->head is new afterwards. */
void web_cache_renew(web_cache_t *c, web_kept_t *k, const char *headers, i64 sent, i64 now);
/* Its body came from the card (taken over); NULL: it is damaged, and k goes. */
void web_cache_body(web_cache_t *c, web_kept_t *k, u8 *body);
void web_cache_changed(web_cache_t *c, const char *url);        /* by a POST and the like */
/* What a site ("example.com": it and all below) sent or caused; NULL: all.  How many. */
int  web_cache_forget(web_cache_t *c, const char *site);
size_t web_cache_bytes(const web_cache_t *c);

/* ---- files: newer ones count before older ones, and are never changed ---- */
#define WEB_CACHE_HEAD 24
/* A file with what is worth writing (big enough, good for long enough) and not on the card yet, at most `max` bytes.
 * NULL: nothing.  Then web_cache_packed(): it is there now as `file`, or 0: it could not be written. */
u8  *web_cache_pack(web_cache_t *c, size_t max, i64 now, size_t *n);
void web_cache_packed(web_cache_t *c, u32 file);
/* How many bytes at the beginning of a file unpack wants, from its first WEB_CACHE_HEAD; 0: not one of ours. */
size_t web_cache_index(const u8 *data, size_t n, u64 size);
/* Reads that much of a file.  The newest file first.  How many answers it knows, -1: damaged. */
int  web_cache_unpack(web_cache_t *c, u32 file, const u8 *data, size_t n, u64 size, i64 now);
void web_cache_file_gone(web_cache_t *c, u32 file);             /* what is in memory of it stays */
bool web_cache_wipe(const web_cache_t *c);                      /* too much of the files is out of date: delete them all */
bool web_cache_names(const u8 *data, size_t n, const char *site);     /* does this index (checked) have something of a site? */
u32  web_cache_sum(const void *data, size_t n);
