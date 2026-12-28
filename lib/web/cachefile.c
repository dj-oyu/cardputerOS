/* The HTTP cache (cache.c has its rules) between the requests and the card.  In memory while the app runs.  What is
 * worth it goes to /sd/system/web/cache in one file when the app closes; a file is never changed, the oldest go. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/fs_sd.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cookies.h"
#include "load.h"

#define DIR_     "/sd/system/web/cache"
#define MEMORY   (8u << 20)
#define FILE_MAX (4u << 20)              /* written when the app closes */
#define CARD     (24u << 20)             /* of all files, */
#define FILES    24                      /* of which there are at most */

static web_cache_t *cache;               /* NULL: the app is closed, or web.cache = 0 */
static int mode_;
static bool read_;                       /* the files are known */
static cz_mutex_t lock = CZ_MUTEX_INIT(lock);        /* of the files, and of the time from open to close */
web_cached_count_t web_cached_count;

typedef struct { u32 no; u64 size; } file_t;
static void path_of(u32 no, char *path, size_t n) { snprintf(path, n, DIR_ "/%08x.czc", (unsigned)no); }

/* Newest first; what is left of a write that did not end is deleted. */
static int list(file_t *f)
{
    int n = 0;
    char stray[CZ_PATH_MAX];
    do {
        cz_dir_t *d;
        cz_dirent_t *e = cz_malloc(sizeof *e);
        n = 0;
        stray[0] = 0;
        if (!e || cz_opendir(DIR_, &d)) {
            cz_free(e);
            return 0;
        }
        while (!stray[0] && cz_readdir(d, e) > 0) {
            char *end;
            u32 no = (u32)strtoul(e->name, &end, 16);
            if (e->is_dir)
                continue;
            if (end != e->name + 8 || strcmp(end, ".czc") || !no || n == FILES * 2) {
                snprintf(stray, sizeof stray, DIR_ "/%.200s", e->name);
                continue;
            }
            int i = n++;
            for (; i && f[i - 1].no < no; i--)
                f[i] = f[i - 1];
            f[i] = (file_t){ no, e->size };
        }
        cz_closedir(d);
        cz_free(e);
    } while (stray[0] && !cz_unlink(stray));
    return n;
}

static u8 *read_part(u32 no, u64 at, size_t n)
{
    char path[80];
    cz_file_t *f;
    u8 *p = cz_malloc(n);
    path_of(no, path, sizeof path);
    if (p && cz_open(path, CZ_O_RDONLY, &f)) {
        cz_free(p);
        return NULL;
    }
    if (p) {
        bool ok = cz_seek(f, (i64)at, CZ_SEEK_SET) == (i64)at;
        for (size_t o = 0; ok && o < n;) {
            ssize_t got = cz_read(f, p + o, CZ_MIN(n - o, (size_t)256 << 10));
            ok = got > 0;
            o += ok ? (size_t)got : 0;
        }
        cz_close(f);
        if (!ok) {
            cz_free(p);
            p = NULL;
        }
    }
    return p;
}

/* The beginning of a file, up to its answers; NULL: damaged */
static u8 *index_of(const file_t *f, size_t *n)
{
    u8 *head = f->size > WEB_CACHE_HEAD ? read_part(f->no, 0, WEB_CACHE_HEAD) : NULL;
    *n = head ? web_cache_index(head, WEB_CACHE_HEAD, f->size) : 0;
    cz_free(head);
    return *n ? read_part(f->no, 0, *n) : NULL;
}

static void delete_file(u32 no)
{
    char path[80];
    path_of(no, path, sizeof path);
    cz_unlink(path);
}

/* What the card has, before the first question. */
static void load(void)
{
    if (read_ || mode_ != 2)
        return;
    cz_mutex_lock(&lock);
    if (!read_ && cache && cz_sd_is_home()) {
        file_t *f = cz_calloc(FILES * 2, sizeof *f);
        int n = f ? list(f) : 0, known = 0;
        for (int i = 0; i < n && cache; i++) {
            size_t size;
            u8 *data = index_of(&f[i], &size);
            int got = data && cache ? web_cache_unpack(cache, f[i].no, data, size, f[i].size, cz_wallclock()) : -1;
            cz_free(data);
            if (got < 0) {
                CZ_LOGW("web", "a damaged file of the cache is deleted");
                if (cache)
                    web_cache_file_gone(cache, f[i].no);
                delete_file(f[i].no);
            }
            known += CZ_MAX(got, 0);
        }
        if (known)
            CZ_LOGI("web", "cache: %d answers on the card, in %d files", known, n);
        cz_free(f);
    }
    read_ = true;
    cz_mutex_unlock(&lock);
}

void web_cached_open(void)
{
    cz_mutex_lock(&lock);
    mode_ = CZ_MAX(0, CZ_MIN(cz_setting_get_int("web.cache", 2), web_reading() ? 1 : 2));
    cache = mode_ ? web_cache_new(MEMORY) : NULL;
    read_ = false;
    cz_mutex_unlock(&lock);
}

static void save(web_cache_t *c)
{
    file_t *f = cz_calloc(FILES * 2, sizeof *f);
    int n = f ? list(f) : 0;
    bool wipe = web_cache_wipe(c);
    size_t size;
    /* those that have to make room go first: what was used of them goes into the new file */
    u64 sum = 0;
    for (int i = 0; i < n; i++) {
        sum += f[i].size;
        if (wipe || i >= FILES - 1 || sum > CARD - FILE_MAX) {
            web_cache_file_gone(c, f[i].no);
            delete_file(f[i].no);
        }
    }
    u8 *data = f ? web_cache_pack(c, FILE_MAX, cz_wallclock(), &size) : NULL;
    u32 no = n ? f[0].no + 1 : 1;
    if (data) {
        char path[80];
        int rc = cz_mkdir_p(DIR_);
        path_of(no, path, sizeof path);
        /* complete or not at all: a .new file that is renamed */
        if (!rc)
            rc = cz_write_file(DIR_ "/new", data, size);
        if (!rc)
            rc = cz_rename(DIR_ "/new", path);
        if (rc)
            CZ_LOGW("web", "the cache is not kept: %s", strerror(-rc));
        else
            CZ_LOGI("web", "cache: %u KB written", (unsigned)((size + 1023) / 1024));
        web_cache_packed(c, rc ? 0 : no);
    }
    cz_free(data);
    cz_free(f);
}

void web_cached_close(void)
{
    cz_mutex_lock(&lock);
    web_cache_t *c = cache;
    cache = NULL;                        /* requests that still end find none */
    if (c && mode_ == 2 && read_ && cz_sd_is_home())
        save(c);
    web_cache_free(c);
    cz_mutex_unlock(&lock);
}

int web_cached_forget(const char *site)
{
    cz_mutex_lock(&lock);
    int gone = cache ? web_cache_forget(cache, site) : 0;
    file_t *f = cz_sd_is_home() ? cz_calloc(FILES * 2, sizeof *f) : NULL;
    int n = f ? list(f) : 0;
    for (int i = 0; i < n; i++) {
        size_t size = 0;
        u8 *data = site ? index_of(&f[i], &size) : NULL;
        /* a file is not changed: what others have in it goes too */
        if (!data || web_cache_names(data, size, site)) {
            if (cache)
                web_cache_file_gone(cache, f[i].no);
            delete_file(f[i].no);
            gone++;
        }
        cz_free(data);
    }
    cz_free(f);
    cz_mutex_unlock(&lock);
    return gone;
}

/* ---- one request ---- */
static char *key_of(const char *url, const char *from, const char *how)
{
    char host[256], site[300];
    const char *page = from ? from : url;
    if (web_host(page, host, sizeof host) && !strncasecmp(page, "http", 4))
        snprintf(site, sizeof site, "%s://%s", strncasecmp(page, "https:", 6) ? "http" : "https", web_owned(host));
    else
        snprintf(site, sizeof site, "file:");
    return web_cache_key(site, how, url);
}

void web_cached_look(web_try_t *t, const char *url, const char *from, const char *how, char **lines, int mode)
{
    memset(t, 0, sizeof *t);
    t->sent = cz_wallclock();
    if (!cache || mode == WEB_CACHE_NO_STORE)
        return;
    load();
    t->key = key_of(url, from, how);
    if (!t->key || !cache)
        return;
    t->kept = web_cache_find(cache, t->key, *lines, mode, cz_wallclock(), &t->found);
    if (t->kept && t->kept->len && !t->kept->body) {
        web_kept_t *k = t->kept;
        cz_mutex_lock(&lock);            /* forget() deletes files */
        u8 *body = k->body ? NULL : k->file ? read_part(k->file, k->at, k->len) : NULL;
        if (body && web_cache_sum(body, k->len) != k->sum) {
            cz_free(body);
            body = NULL;
        }
        if (!k->body) {                  /* nobody else was faster */
            if (cache)
                web_cache_body(cache, k, body);
            else
                k->body = body;
        }
        cz_mutex_unlock(&lock);
        if (!k->body) {
            CZ_LOGW("web", "a damaged answer of the cache is loaded again");
            web_kept_put(k);
            t->kept = NULL;
            t->found = WEB_KEPT_NONE;
        }
    }
    if (t->found == WEB_KEPT_ASK) {
        char *more = cz_malloc(4096), *all;
        size_t n = more ? web_cache_question(t->kept, more, 4096) : 0, l = strlen(*lines);
        if (n && (all = cz_realloc(*lines, l + n + 1)) != NULL) {
            memcpy(all + l, more, n + 1);
            *lines = all;
            web_cached_count.asked++;
        } else {
            web_kept_put(t->kept);
            t->kept = NULL;
            t->found = WEB_KEPT_NONE;
        }
        cz_free(more);
    }
    if (t->found == WEB_KEPT_FRESH)
        web_cached_count.used++;
}

bool web_cached_answer(web_try_t *t, const char *lines, int mode, int status, const char *headers, const void *body, size_t len)
{
    if (t->found == WEB_KEPT_ASK && status == 304) {
        if (cache)
            web_cache_renew(cache, t->kept, headers, t->sent, cz_wallclock());
        web_cached_count.held++;
        return true;
    }
    if (cache && t->key && mode != WEB_CACHE_NO_STORE) {
        /* as the page asked, without our own question */
        char *plain = t->found == WEB_KEPT_ASK ? strdup(lines) : NULL, *q = plain ? strstr(plain, "\r\nIf-") : NULL;
        if (q)
            q[2] = 0;
        if (!plain == (t->found != WEB_KEPT_ASK))
            web_cache_store(cache, t->key, plain ? plain : lines, status, headers, body, len, t->sent, cz_wallclock());
        cz_free(plain);
    }
    return false;
}

void web_cached_done(web_try_t *t)
{
    web_kept_put(t->kept);
    cz_free(t->key);
    memset(t, 0, sizeof *t);
}

void web_cached_changed(const char *url)
{
    if (cache)
        web_cache_changed(cache, url);
}
#endif
