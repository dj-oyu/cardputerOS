#ifdef CZ_CZGIT
/* See remote.h.
 *
 * A local revision has czgit's own ID and no author, mode or subdirectory
 * objects.  For whatever came from a server (or went there), git_commits and
 * git_trees keep the original objects.  A new commit for the server is built
 * from its parent's Git tree plus the files that differ between the two
 * local revisions.  So modes, submodules and files that were not stored here
 * pass through unchanged. */
#include "store.h"
#include "remote.h"
#include "gitpack.h"
#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/utf8.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define PACK_MAX   (64u << 20)
#define PATH_BUF   1024
#define DEPTH_MAX  64
#define EMPTY_TREE "4b825dc642cb6eb9a060e54bf8d69288fbee4904"
/* The packed store has no plain index on the content ID. */
#define BY_HASH    "substr(hash,1,8)=substr(?1,1,8) AND hash=?1"

typedef struct node {
    struct node *next, *kids;
    u32 mode;
    u8 id[20];
    bool loaded, dirty;
    char name[];
} node_t;

typedef struct {
    sqlite3 *db;
    czgit_job_t *job;
    czgit_reply_t *out;
    gitpack_t pack;
    gitpack_out_t send;
    char path[PATH_BUF];
    int lane;
    bool merge;                 /* object from the second parent may be missing here */
    node_t *root;
    sqlite3_str *names;         /* hidden files for the note */
} ctx_t;

static int run(sqlite3 *db, const char *sql) { return sqlite3_exec(db, sql, NULL, NULL, NULL) ? -1 : 0; }

static int fail(czgit_reply_t *out, const char *fmt, ...)
{
    if (!*out->error) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(out->error, sizeof out->error, fmt, ap);
        va_end(ap);
    }
    return -1;
}

static sqlite3_stmt *query(sqlite3 *db, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *sql = sqlite3_vmprintf(fmt, ap);
    va_end(ap);
    sqlite3_stmt *s = NULL;
    if (sql)
        sqlite3_prepare_v2(db, sql, -1, &s, NULL);
    sqlite3_free(sql);
    return s;
}

static const char *col(sqlite3_stmt *s, int i)
{
    const char *p = (const char *)sqlite3_column_text(s, i);
    return p ? p : "";
}

/* First row, first column: 1 = found, 0 = no row, -1 = error */
static int text(sqlite3_stmt *s, char *dst, size_t size)
{
    int rc = s ? sqlite3_step(s) : SQLITE_ERROR;
    if (rc == SQLITE_ROW)
        strlcpy(dst, col(s, 0), size);
    sqlite3_finalize(s);
    return rc == SQLITE_ROW ? 1 : rc == SQLITE_DONE ? 0 : -1;
}

static int number(sqlite3_stmt *s, int *value)
{
    int rc = s ? sqlite3_step(s) : SQLITE_ERROR;
    if (rc == SQLITE_ROW)
        *value = sqlite3_column_int(s, 0);
    sqlite3_finalize(s);
    return rc == SQLITE_ROW ? 1 : rc == SQLITE_DONE ? 0 : -1;
}

static char *lines(sqlite3_stmt *s)
{
    if (!s)
        return NULL;
    size_t len = 0, cap = 256;
    char *buf = malloc(cap);
    int rc = SQLITE_ERROR;
    if (buf) {
        *buf = 0;
        while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
            const char *p = col(s, 0);
            size_t n = strlen(p);
            if (len + n + 2 > cap) {
                char *more = realloc(buf, cap = 2 * cap + n);
                if (!more)
                    break;
                buf = more;
            }
            memcpy(buf + len, p, n);
            memcpy(buf + len + n, "\n", 2);
            len += n + 1;
        }
    }
    sqlite3_finalize(s);
    if (rc != SQLITE_DONE) {
        free(buf);
        return NULL;
    }
    return buf;
}

static bool has_table(sqlite3 *db, const char *name)
{
    return sqlite3_table_column_metadata(db, "main", name, NULL, NULL, NULL, NULL, NULL, NULL) == SQLITE_OK;
}

static int schema(sqlite3 *db)
{
    return run(db,
        "CREATE TABLE IF NOT EXISTS git_remotes(name TEXT PRIMARY KEY,url TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS git_refs(remote TEXT,name TEXT,rev INTEGER NOT NULL,PRIMARY KEY(remote,name));"
        "CREATE TABLE IF NOT EXISTS git_upstream(branch TEXT PRIMARY KEY,remote TEXT NOT NULL,ref TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS git_commits(rev INTEGER PRIMARY KEY,oid TEXT NOT NULL,tree TEXT NOT NULL,"
        "shallow INTEGER NOT NULL,raw BLOB NOT NULL);"
        "CREATE INDEX IF NOT EXISTS git_commit_oid ON git_commits(oid);"
        "CREATE TABLE IF NOT EXISTS git_trees(oid TEXT PRIMARY KEY,data BLOB NOT NULL);"
        "CREATE TABLE IF NOT EXISTS git_blobs(oid TEXT PRIMARY KEY,hash TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS staged(branch TEXT,path TEXT,hash TEXT,PRIMARY KEY(branch,path));"
        "CREATE TABLE IF NOT EXISTS tags(name TEXT PRIMARY KEY,rev INTEGER NOT NULL);"
        "CREATE TEMP TABLE IF NOT EXISTS git_delta(path TEXT PRIMARY KEY,hash TEXT)");
}

/* A second parent needs store version 3, as in replay.c. */
static int merges(sqlite3 *db)
{
    if (has_table(db, "merges"))
        return 0;
    return run(db, "DROP VIEW IF EXISTS temp.links;DROP TABLE IF EXISTS temp.merges;"
                   "CREATE TABLE main.merges(id INTEGER PRIMARY KEY,parent INTEGER NOT NULL);PRAGMA user_version=3;"
                   "CREATE TEMP VIEW links AS SELECT id,parent FROM revisions WHERE parent IS NOT NULL "
                   "UNION ALL SELECT id,parent FROM merges");
}

static bool packed(sqlite3 *db)
{
#ifdef CZ_CZGITFS
    return czgit_packed(db);
#else
    (void)db;
    return false;
#endif
}

/* `czgit init` starts with a revision without files.  Git has no such commit:
 * roots and the edge of a shallow clone hang below it, and it is never sent. */
static bool empty_root(sqlite3 *db)
{
    int n = 0;
    return number(query(db, packed(db) ? "SELECT 1 FROM snapshots JOIN edges USING(dir) WHERE rev=0 LIMIT 1" :
                                         "SELECT 1 FROM files WHERE rev=0 LIMIT 1"), &n) == 0;
}

/* ---- objects in the database --------------------------------------------------- */
static int tree_data(ctx_t *c, const u8 *id, u8 **data, size_t *len)
{
    char hex[41];
    *data = NULL;
    *len = 0;
    if (!id)
        return 0;
    gitpack_hex(id, hex);
    if (!strcmp(hex, EMPTY_TREE))
        return 0;
    sqlite3_stmt *s = query(c->db, "SELECT data FROM git_trees WHERE oid=%Q", hex);
    int rc = -1;
    if (s && sqlite3_step(s) == SQLITE_ROW) {
        int n = sqlite3_column_bytes(s, 0);
        const void *p = sqlite3_column_blob(s, 0);
        *data = malloc((size_t)n + 1);
        if (*data) {
            if (n) memcpy(*data, p, (size_t)n);
            *len = (size_t)n;
            rc = 0;
        }
    }
    sqlite3_finalize(s);
    return rc ? fail(c->out, "Tree %.10s is missing", hex) : 0;
}

static int store(sqlite3 *db, const char *sql, const char *oid, const void *data, size_t len)
{
    sqlite3_stmt *s = query(db, "%s", sql);
    int rc = !s || sqlite3_bind_text(s, 1, oid, -1, SQLITE_STATIC) ||
             sqlite3_bind_blob(s, 2, len ? data : "", (int)len, SQLITE_STATIC) || sqlite3_step(s) != SQLITE_DONE;
    sqlite3_finalize(s);
    return rc ? -1 : 0;
}

#define PUT_TREE "INSERT OR IGNORE INTO git_trees VALUES(?,?)"

static bool file_mode(u32 mode) { return (mode & 0170000) == 0100000 || mode == GIT_M_LINK; }

/* Names that a worktree can hold: FAT's rules, and the limits of czgit. */
static bool representable(const char *path)
{
    size_t len = strlen(path);
    if (len > 430 || !cz_utf8_validate(path, len) || strpbrk(path, "\\:*?\"<>|"))
        return false;
    int depth = 0;
    for (const char *p = path; ; p++) {
        size_t n = strcspn(p, "/");
        if (!n || n > 200 || ++depth > 16 || p[n - 1] == '.' || p[n - 1] == ' ' || (n == 4 && !strncasecmp(p, ".git", 4)))
            return false;
        for (size_t i = 0; i < n; i++)
            if ((u8)p[i] < 32 || p[i] == 127)
                return false;
        p += n;
        if (!*p)
            return true;
    }
}

/* Content ID of a blob that is stored here: 1 = yes, 0 = no, -1 = error.
 * The content can be gone after a gc while git_blobs still names it. */
static int stored(ctx_t *c, const u8 *id, char hash[65])
{
    char hex[41];
    gitpack_hex(id, hex);
    int r = text(query(c->db, "SELECT hash FROM git_blobs WHERE oid=%Q", hex), hash, 65);
    if (r <= 0)
        return r;
    int one;
    sqlite3_stmt *s = query(c->db, packed(c->db) ? "SELECT 1 FROM payload WHERE " BY_HASH :
                                                   "SELECT 1 FROM blobs WHERE " BY_HASH);
    if (s)
        sqlite3_bind_text(s, 1, hash, -1, SQLITE_STATIC);
    return number(s, &one);
}

/* As stored(), and takes the blob from the pack when it is new. */
static int import_blob(ctx_t *c, const u8 *id, char hash[65])
{
    int r = stored(c, id, hash);
    int i = r || !c->pack.count ? -1 : gitpack_find(&c->pack, id);
    if (r || i < 0)
        return r;
    if (c->pack.obj[i].type != GIT_BLOB || (c->pack.obj[i].kind <= GIT_TAG && c->pack.obj[i].size > CZGIT_FILE_LIMIT))
        return 0;
    u32 n;
    const u8 *data = gitpack_read(&c->pack, i, &n);
    if (!data)
        return fail(c->out, "Fetch: %s", c->pack.why);
    if (n > CZGIT_FILE_LIMIT)
        return 0;
    char hex[41];
    gitpack_hex(id, hex);
    if (czgit_blob(c->db, data, (int)n, hash) || czgit_exec(c->db, "INSERT OR REPLACE INTO git_blobs VALUES(?,?)", hex, hash))
        return -1;
    return 1;
}

/* An entry of a Git tree without a file in the worktree. */
static int hidden(ctx_t *c, u32 mode, const char *path, const u8 *id)
{
    char hash[65];
    if (!mode)
        return 0;
    if (!file_mode(mode) || !representable(path))
        return 1;
    int r = stored(c, id, hash);
    return r < 0 ? -1 : !r;
}

/* ---- comparing two Git trees ------------------------------------------------------ */
/* An absent side has mode 0.  Called for the directories of the new side too. */
typedef int (*diff_fn)(ctx_t *c, const char *path, u32 omode, const u8 *oid, u32 nmode, const u8 *nid);

static int diff(ctx_t *c, const u8 *a, const u8 *b, size_t at, int depth, diff_fn fn)
{
    u8 *x, *y;
    size_t xn, yn, xp = 0, yp = 0;
    if (depth > DEPTH_MAX)
        return fail(c->out, "Directories nested too deeply");
    if (tree_data(c, a, &x, &xn))
        return -1;
    if (tree_data(c, b, &y, &yn)) {
        free(x);
        return -1;
    }
    gitpack_entry_t e, f;
    int i = gitpack_tree_next(x, xn, &xp, &e), j = gitpack_tree_next(y, yn, &yp, &f), rc = 0;
    while (!rc && (i > 0 || j > 0)) {
        int cmp = i <= 0 ? 1 : j <= 0 ? -1 : gitpack_entry_cmp(e.name, e.mode, f.name, f.mode);
        bool l = cmp <= 0, r = cmp >= 0;
        if (!l || !r || e.mode != f.mode || memcmp(e.id, f.id, 20)) {
            const char *name = l ? e.name : f.name;
            size_t n = strlen(name);
            if (at + n + 2 > sizeof c->path) {
                rc = fail(c->out, "Path too long");
                break;
            }
            memcpy(c->path + at, name, n + 1);
            bool ld = l && e.mode == GIT_M_DIR, rd = r && f.mode == GIT_M_DIR;
            if (rd || !ld)
                rc = fn(c, c->path, l ? e.mode : 0, l ? e.id : NULL, r ? f.mode : 0, r ? f.id : NULL);
            if (!rc && (ld || rd)) {
                c->path[at + n] = '/';
                rc = diff(c, ld ? e.id : NULL, rd ? f.id : NULL, at + n + 1, depth + 1, fn);
            }
        }
        if (l) i = gitpack_tree_next(x, xn, &xp, &e);
        if (r) j = gitpack_tree_next(y, yn, &yp, &f);
    }
    if (!rc && (i < 0 || j < 0))
        rc = fail(c->out, "Damaged tree object");
    free(x);
    free(y);
    return rc;
}

/* ---- fetch ---------------------------------------------------------------------------- */
static int import_change(ctx_t *c, const char *path, u32 omode, const u8 *oid, u32 nmode, const u8 *nid)
{
    (void)oid;
    char hash[65];
    if (nmode == GIT_M_DIR)
        return 0;
    int have = nmode && file_mode(nmode) && representable(path) ? import_blob(c, nid, hash) : 0;
    if (have < 0)
        return -1;
    if (!have && !omode)
        return 0;
    return czgit_exec(c->db, have ? "INSERT OR REPLACE INTO git_delta VALUES(?,?)" :
                                    "INSERT OR IGNORE INTO git_delta VALUES(?,NULL)", path, hash);
}

/* Files of a new revision: those of parent with git_delta applied. */
static int import_files(sqlite3 *db, int parent, int rev)
{
#ifdef CZ_CZGITFS
    if (czgit_packed(db))
        return czgit_import_tree(db, parent, rev);
#endif
    char sql[700];
    /* FAT cannot hold two names that differ in case only; the first one stays */
    snprintf(sql, sizeof sql,
        "INSERT INTO files SELECT %d,path,hash FROM files WHERE rev=%d AND path NOT IN (SELECT path FROM git_delta);"
        "CREATE TEMP TABLE git_first AS SELECT min(path) path FROM git_delta WHERE hash IS NOT NULL AND "
        "lower(path) NOT IN (SELECT lower(path) FROM files WHERE rev=%d) GROUP BY lower(path);"
        "INSERT INTO files SELECT %d,path,hash FROM git_first JOIN git_delta USING(path);"
        "DROP TABLE git_first", rev, parent, rev, rev);
    return run(db, sql);
}

/* The next header line "key value"; NULL at the end of the headers. */
static const char *header(const char **p, const char *key, char *value, size_t size)
{
    size_t k = strlen(key), n = strcspn(*p, "\n");
    if (strncmp(*p, key, k) || (*p)[k] != ' ' || n - k - 1 >= size)
        return NULL;
    memcpy(value, *p + k + 1, n - k - 1);
    value[n - k - 1] = 0;
    *p += n + ((*p)[n] == '\n');
    return value;
}

static int mapped(sqlite3 *db, const char *oid, int *rev)
{
    return number(query(db, "SELECT rev FROM git_commits WHERE oid=%Q ORDER BY rev LIMIT 1", oid), rev);
}

static int import_commit(ctx_t *c, const char *oid, const u8 *raw, u32 len)
{
    sqlite3 *db = c->db;
    char *buf = malloc((size_t)len + 1), tree[80], value[512];
    if (!buf)
        return -1;
    memcpy(buf, raw, len);
    buf[len] = 0;
    const char *p = buf;
    int rc = -1, parent = 0, second = 0, seen = 0, rev;
    bool shallow = false;
    u8 base[20], id[20];
    if (!header(&p, "tree", tree, sizeof tree) || strlen(tree) != 40 || !gitpack_unhex(tree, id))
        goto damaged;
    while (header(&p, "parent", value, sizeof value)) {
        int r;
        seen++;
        int found = strlen(value) == 40 ? mapped(db, value, &r) : -1;
        if (found < 0)
            goto damaged;
        if (!found)
            shallow = true;
        else if (!parent)
            parent = r;
        else if (!second && r != parent)
            second = r;                 /* further parents of an octopus stay in the raw object only */
    }
    if (!header(&p, "author", value, sizeof value) || !header(&p, "committer", value, sizeof value))
        goto damaged;
    char *end = strrchr(value, '>');
    time_t when = end ? (time_t)strtoll(end + 1, NULL, 10) : 0;
    struct tm tm;
    char stamp[32];
    if (when < 0 || when > 253402300799LL || !gmtime_r(&when, &tm))
        when = 0, gmtime_r(&when, &tm);
    strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M", &tm);
    if (strlen(stamp) != 16)
        strcpy(stamp, "1970-01-01 00:00");
    const char *body = strstr(p, "\n\n");
    char *msg = *p == '\n' ? (char *)p + 1 : body ? (char *)body + 2 : "";
    size_t n = strlen(msg);
    while (n && msg[n - 1] == '\n')
        msg[--n] = 0;
    if (!cz_utf8_validate(msg, n))
        for (char *q = msg; *q; q++)
            if ((u8)*q >= 128) *q = '?';
    if (!*msg)
        msg = "(no message)";

    char native[65], digest[65];
    u8 sha[32];
    cz_sha256(raw, len, sha);
    czgit_hex(sha, digest);
    /* starts with Git's ID, so that `git log` shows the same as the server */
    snprintf(native, sizeof native, "%s%.24s", oid, digest);
    if (second && merges(db))
        goto done;
    char num[3][16];
    if (number(query(db, "SELECT min(id)-1 FROM revisions"), &rev) != 1)
        goto done;
    snprintf(num[0], 16, "%d", rev);
    snprintf(num[1], 16, "%d", parent);
    snprintf(num[2], 16, "%d", c->lane);
    if (czgit_exec(db, "INSERT INTO revisions SELECT ?1+0,?2,?3,substr(?4,1,instr(?4||char(10),char(10))-1),?4,?5+0,?6+0",
                   num[0], native, stamp, msg, num[2], num[1]))
        goto done;
    if (second) {
        snprintf(num[1], 16, "%d", second);
        if (czgit_exec(db, "INSERT INTO main.merges VALUES(?1+0,?2+0)", num[0], num[1]))
            goto done;
    }
    int known = text(query(db, "SELECT tree FROM git_commits WHERE rev=%d", parent), value, sizeof value);
    if (known < 0 || (known && !gitpack_unhex(value, base)) || run(db, "DELETE FROM git_delta") ||
        diff(c, known ? base : NULL, id, 0, 0, import_change) || import_files(db, parent, rev))
        goto done;
    sqlite3_stmt *s = query(db, "INSERT INTO git_commits VALUES(%d,%Q,%Q,%d,?)", rev, oid, tree, shallow);
    rc = !s || sqlite3_bind_blob(s, 1, raw, (int)len, SQLITE_STATIC) || sqlite3_step(s) != SQLITE_DONE ? -1 : 0;
    sqlite3_finalize(s);
    c->job->commits++;
    goto done;
damaged:
    fail(c->out, "Damaged commit %.10s", oid);
done:
    free(buf);
    return rc;
}

/* Parents first.  A commit is visited twice: before and after its parents. */
static int import_commits(ctx_t *c)
{
    gitpack_t *p = &c->pack;
    u8 *state = calloc(p->count + 1, 1);
    int *stack = NULL, top = 0, cap = 0, rc = state ? 0 : -1;
    for (u32 i = 0; i < p->count && !rc; i++) {
        if (p->obj[i].type != GIT_COMMIT || state[i])
            continue;
        for (int at = (int)i; !rc; at = stack[--top]) {
            u32 n;
            const u8 *raw = state[at] < 2 ? gitpack_read(p, at, &n) : NULL;
            if (raw && state[at] == 1) {
                char oid[41];
                int rev;
                gitpack_hex(p->obj[at].id, oid);
                state[at] = 2;
                int found = mapped(c->db, oid, &rev);
                rc = found < 0 ? -1 : found ? 0 : import_commit(c, oid, raw, n);
                cz_yield();
            } else if (raw) {
                state[at] = 1;
                int parents = 0;
                const u8 *q = memchr(raw, '\n', n), *end = raw + n;
                for (const u8 *t = q; t && end - t > 48 && !memcmp(t + 1, "parent ", 7); t += 48)
                    parents++;
                if (top + parents + 2 > cap) {
                    int *more = realloc(stack, (size_t)(cap = 2 * cap + parents + 64) * sizeof *stack);
                    if (!more) {
                        rc = -1;
                        break;
                    }
                    stack = more;
                }
                stack[top++] = at;
                /* the first parent is taken last from the stack's end, so it comes first */
                for (int k = parents; k--;) {
                    u8 id[20];
                    int j = gitpack_unhex((const char *)q + 48 * k + 8, id) ? gitpack_find(p, id) : -1;
                    if (j >= 0 && p->obj[j].type == GIT_COMMIT && !state[j])
                        stack[top++] = j;
                }
            } else if (state[at] < 2)
                rc = fail(c->out, "Fetch: %s", p->why);
            if (!top)
                break;
        }
    }
    free(stack);
    free(state);
    return rc;
}

static int count_hidden(ctx_t *c, const char *path, u32 omode, const u8 *oid, u32 nmode, const u8 *nid)
{
    (void)omode; (void)oid;
    if (nmode == GIT_M_DIR)
        return 0;
    int h = hidden(c, nmode, path, nid);
    if (h > 0 && ++c->job->hidden <= 8)
        sqlite3_str_appendf(c->names, "  %s%s\n", path, nmode == GIT_M_SUB ? " (submodule)" : "");
    return h < 0 ? -1 : 0;
}

static bool branch_name(const char *name)
{
    return *name && strlen(name) < 100 && *name != '-' && cz_utf8_validate(name, strlen(name)) &&
           !strpbrk(name, " ~^:?*[\\\r\n\t") && !strstr(name, "..");
}

/* A local branch for refs[0].  An untouched `init` gives up its "main". */
static int clone_branch(ctx_t *c, int rev)
{
    sqlite3 *db = c->db;
    const char *name = c->job->refs[0].name + strlen("refs/heads/");
    int n = 0, used;
    if (run(db, "DELETE FROM tips WHERE name='main' AND rev=0 AND (SELECT count(*) FROM tips)=1 AND "
                "NOT EXISTS(SELECT 1 FROM staged WHERE branch='main') AND NOT EXISTS(SELECT 1 FROM git_upstream)"))
        return -1;
    if (number(query(db, "SELECT count(*) FROM tips"), &n) != 1)
        return -1;
    if (n >= CZGIT_BRANCHES)
        return fail(c->out, "All %d branches are in use; delete one first", CZGIT_BRANCHES);
    strlcpy(c->job->branch, name, sizeof c->job->branch);
    used = number(query(db, "SELECT 1 FROM tips WHERE name=%Q", name), &n);
    if (used > 0)
        snprintf(c->job->branch, sizeof c->job->branch, "%s/%s", c->job->remote, name);
    if (used < 0 || !branch_name(c->job->branch))
        return fail(c->out, "Cannot use the branch name");
    char num[2][16];
    snprintf(num[0], 16, "%d", rev);
    snprintf(num[1], 16, "%d", c->lane);
    if (czgit_exec(db, "INSERT INTO tips VALUES(?,?+0,'','',?+0)", c->job->branch, num[0], num[1]))
        return fail(c->out, "Branch %s exists", c->job->branch);
    return czgit_exec(db, "INSERT OR REPLACE INTO git_upstream VALUES(?,?,?)", c->job->branch, c->job->remote,
                      c->job->refs[0].name);
}

static int import(ctx_t *c)
{
    czgit_job_t *job = c->job;
    sqlite3 *db = c->db;
    if (!empty_root(db))
        return fail(c->out, "Remotes need a store made by czgit init or git clone");
    if (job->clone && czgit_exec(db, "INSERT INTO git_remotes VALUES(?,?)", job->remote, job->url))
        return fail(c->out, "Remote %s exists", job->remote);
    if (number(query(db, "SELECT coalesce((SELECT lane FROM tips JOIN git_upstream ON branch=name WHERE remote=%Q),"
                         "(SELECT n FROM (SELECT 0 n UNION SELECT 1 UNION SELECT 2 UNION SELECT 3) "
                         "ORDER BY (SELECT count(*) FROM tips WHERE lane=n AND rev<>0),n LIMIT 1))", job->remote), &c->lane) != 1)
        return -1;
    if (job->pack) {
        if (gitpack_open(&c->pack, job->pack, job->pack_len))
            return fail(c->out, "Fetch: %s", c->pack.why);
        for (u32 i = 0; i < c->pack.count; i++) {
            if (c->pack.obj[i].type != GIT_TREE)
                continue;
            u32 n;
            const u8 *data = gitpack_read(&c->pack, (int)i, &n);
            char oid[41];
            gitpack_hex(c->pack.obj[i].id, oid);
            if (!data || store(db, PUT_TREE, oid, data, n))
                return fail(c->out, "Fetch: %s", data ? sqlite3_errmsg(db) : c->pack.why);
        }
        if (import_commits(c))
            return -1;
    }
    c->names = sqlite3_str_new(db);
    for (int i = 0; i < job->nrefs; i++) {
        const czgit_ref_t *r = &job->refs[i];
        const char *oid = *r->peeled ? r->peeled : r->oid;
        int rev = 0, found = mapped(db, oid, &rev);
        if (found < 0)
            return -1;
        char num[16];
        snprintf(num, sizeof num, "%d", rev);
        if (!strncmp(r->name, "refs/tags/", 10)) {
            /* only tags of commits that are here, and never over a local one */
            if (found && branch_name(r->name + 10) && strlen(r->name + 10) < 64 &&
                czgit_exec(db, "INSERT OR IGNORE INTO tags SELECT ?1,?2+0 WHERE NOT EXISTS(SELECT 1 FROM tips WHERE name=?1)",
                           r->name + 10, num))
                return -1;
            continue;
        }
        if (!found)
            return fail(c->out, "The server did not send %.80s", r->name);
        const char *name = r->name + strlen("refs/heads/");
        int before = 1;
        if (number(query(db, "SELECT rev FROM git_refs WHERE remote=%Q AND name=%Q", job->remote, name), &before) < 0 ||
            czgit_exec(db, "INSERT OR REPLACE INTO git_refs VALUES(?,?,?+0)", job->remote, name, num))
            return -1;
        if (before == rev)
            continue;
        char tree[41];
        u8 id[20];
        sqlite3_str_appendf(c->names, "%s %s/%s %.10s\n", before == 1 ? "new" : "updated", job->remote, name, oid);
        job->hidden = 0;
        if (text(query(db, "SELECT tree FROM git_commits WHERE rev=%d", rev), tree, sizeof tree) != 1 ||
            !gitpack_unhex(tree, id) || diff(c, NULL, id, 0, 0, count_hidden))
            return -1;
        if (job->hidden)
            sqlite3_str_appendf(c->names, "%d not in the worktree (over 256 KiB, submodule or name); kept when you push\n",
                                job->hidden);
        if (job->clone && !i && clone_branch(c, rev))
            return -1;
    }
    char *note = sqlite3_str_finish(c->names);
    c->names = NULL;
    job->note = strdup(note ? note : "");
    sqlite3_free(note);
    return 0;
}

/* ---- push: a Git tree in memory ------------------------------------------------------------ */
static void node_free(node_t *n)
{
    while (n) {
        node_t *next = n->next;
        node_free(n->kids);
        free(n);
        n = next;
    }
}

static node_t *node_new(const char *name, size_t len, u32 mode, const u8 *id)
{
    node_t *n = calloc(1, sizeof *n + len + 1);
    if (n) {
        memcpy(n->name, name, len);
        n->mode = mode;
        if (id) memcpy(n->id, id, 20);
        else n->loaded = true;
    }
    return n;
}

static int node_load(ctx_t *c, node_t *dir)
{
    if (dir->loaded)
        return 0;
    u8 *data;
    size_t len, pos = 0;
    if (tree_data(c, dir->id, &data, &len))
        return -1;
    gitpack_entry_t e;
    int r;
    while ((r = gitpack_tree_next(data, len, &pos, &e)) > 0) {
        node_t *n = node_new(e.name, strlen(e.name), e.mode, e.id);
        if (!n) {
            r = -1;
            break;
        }
        n->next = dir->kids;
        dir->kids = n;
    }
    free(data);
    dir->loaded = true;
    return r;
}

/* The entry at path; NULL = none, or an error in c->out. */
static node_t *node_find(ctx_t *c, node_t *dir, const char *path)
{
    for (;;) {
        size_t n = strcspn(path, "/");
        if (dir->mode != GIT_M_DIR || node_load(c, dir))
            return NULL;
        node_t *k = dir->kids;
        while (k && (strncmp(k->name, path, n) || k->name[n]))
            k = k->next;
        if (!k || !path[n])
            return k;
        dir = k;
        path += n + 1;
    }
}

/* mode 0 removes the entry. */
static int node_set(ctx_t *c, node_t *dir, const char *path, u32 mode, const u8 *id)
{
    for (;;) {
        size_t n = strcspn(path, "/");
        if (node_load(c, dir))
            return -1;
        dir->dirty = true;
        node_t **link = &dir->kids;
        while (*link && (strncmp((*link)->name, path, n) || (*link)->name[n]))
            link = &(*link)->next;
        node_t *k = *link;
        bool last = !path[n];
        if (k && (last || k->mode != GIT_M_DIR) && (!mode || k->mode == GIT_M_DIR || !last)) {
            if (!mode && !last)
                return 0;
            *link = k->next;            /* removed, or replaced by another kind */
            k->next = NULL;
            node_free(k);
            k = NULL;
        }
        if (!mode && !k)
            return 0;
        if (!k) {
            k = node_new(path, n, last ? mode : GIT_M_DIR, last ? id : NULL);
            if (!k)
                return -1;
            k->next = dir->kids;
            dir->kids = k;
        }
        if (last) {
            k->mode = mode;
            memcpy(k->id, id, 20);
            return 0;
        }
        dir = k;
        path += n + 1;
    }
}

/* Names the changed directories, bottom up; empty ones disappear. */
static int node_write(ctx_t *c, node_t *dir)
{
    if (!dir->dirty)
        return 0;
    int count = 0;
    size_t size = 0;
    for (node_t **link = &dir->kids; *link;) {
        node_t *k = *link;
        if (k->dirty && node_write(c, k))
            return -1;
        if (k->dirty && !k->kids) {
            *link = k->next;
            free(k);
            continue;
        }
        count++;
        size += strlen(k->name) + 32;
        link = &k->next;
    }
    node_t **list = malloc((size_t)(count + 1) * sizeof *list);
    char *buf = malloc(size + 1), *p = buf;
    int rc = -1;
    if (list && buf) {
        int n = 0;
        for (node_t *k = dir->kids; k; k = k->next) {
            int i = n++;
            for (; i && gitpack_entry_cmp(k->name, k->mode, list[i - 1]->name, list[i - 1]->mode) < 0; i--)
                list[i] = list[i - 1];
            list[i] = k;
        }
        for (int i = 0; i < count; i++) {
            p += snprintf(p, size - (size_t)(p - buf), "%o %s", (unsigned)list[i]->mode, list[i]->name) + 1;
            memcpy(p, list[i]->id, 20);
            p += 20;
        }
        char oid[41];
        gitpack_id(GIT_TREE, buf, (size_t)(p - buf), dir->id);
        gitpack_hex(dir->id, oid);
        rc = store(c->db, PUT_TREE, oid, buf, (size_t)(p - buf));
    }
    free(list);
    free(buf);
    return rc;
}

/* ---- push: local revisions as Git commits ----------------------------------------------------- */
static int content(ctx_t *c, const char *hash, sqlite3_stmt **s)
{
    *s = query(c->db, "SELECT data FROM blobs WHERE " BY_HASH);
    if (*s && !sqlite3_bind_text(*s, 1, hash, -1, SQLITE_STATIC) && sqlite3_step(*s) == SQLITE_ROW &&
        sqlite3_column_type(*s, 0) == SQLITE_BLOB)
        return 0;
    sqlite3_finalize(*s);
    *s = NULL;
    return -1;
}

static bool same(u32 amode, const u8 *a, u32 bmode, const u8 *b)
{
    return amode == bmode && (!amode || !memcmp(a, b, 20));
}

/* What the other side of a merge changed and the worktree does not show. */
static int merge_change(ctx_t *c, const char *path, u32 omode, const u8 *oid, u32 nmode, const u8 *nid)
{
    if (nmode == GIT_M_DIR)
        return 0;
    if (omode == GIT_M_DIR)
        omode = 0;
    node_t *k = node_find(c, c->root, path);
    if (*c->out->error)
        return -1;
    int before = hidden(c, omode, path, oid), after = hidden(c, nmode, path, nid);
    if (before < 0 || after < 0)
        return -1;
    u32 mode = k ? k->mode : 0;
    if (!before && !after) {
        if (k && nmode && (omode ? mode == omode : !memcmp(k->id, nid, 20)) && mode != nmode) {
            u8 id[20];
            memcpy(id, k->id, 20);
            return node_set(c, c->root, path, nmode, id);
        }
        return 0;
    }
    if (same(mode, k ? k->id : NULL, nmode, nid))
        return 0;
    if (same(mode, k ? k->id : NULL, omode, oid) || (!k && after && !before))
        return node_set(c, c->root, path, nmode, nid);
    return fail(c->out, "Both sides changed %.50s; merge on a PC", path);
}

static int commit_tree(ctx_t *c, int rev, u8 id[20])
{
    if (text(query(c->db, "SELECT tree FROM git_commits WHERE rev=%d", rev), c->path, 41) != 1 || !gitpack_unhex(c->path, id))
        return fail(c->out, "A parent commit is not known to Git");
    return 0;
}

static int local_changes(sqlite3 *db, int parent, int rev, bool root)
{
    const char *sql = root ? CZGIT_SNAPSHOT(db, "?2", "INSERT INTO git_delta SELECT path,hash FROM (", ")") :
#ifdef CZ_CZGITFS
        czgit_packed(db) ? CZGIT_TREE_DELTA("?1", "?2") "INSERT INTO git_delta SELECT path,new FROM changes" :
#endif
        "INSERT INTO git_delta SELECT path,hash FROM files f WHERE rev=?2 AND hash IS NOT "
        "(SELECT hash FROM files WHERE rev=?1 AND path=f.path) UNION ALL "
        "SELECT path,NULL FROM files WHERE rev=?1 AND path NOT IN (SELECT path FROM files WHERE rev=?2)";
    sqlite3_stmt *s = NULL;
    if (run(db, "DELETE FROM git_delta") || sqlite3_prepare_v2(db, sql, -1, &s, NULL))
        return -1;
    if (!root)
        sqlite3_bind_int(s, 1, parent);
    sqlite3_bind_int(s, 2, rev);
    int rc = sqlite3_step(s);
    sqlite3_finalize(s);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int export_commit(ctx_t *c, int rev, bool skip_root)
{
    sqlite3 *db = c->db;
    int rc = -1, parent[2], np = 0;
    char oid[2][41], hex[41], stamp[24] = "";
    u8 tree[2][20], none[20];
    sqlite3_stmt *s = query(db, "SELECT parent FROM links WHERE id=%d", rev);
    int step;
    while (s && (step = sqlite3_step(s)) == SQLITE_ROW) {
        int r = sqlite3_column_int(s, 0);
        if (np < 2 && !(skip_root && !r))
            parent[np++] = r;
    }
    sqlite3_finalize(s);
    if (!s || step != SQLITE_DONE)
        return -1;
    int first = np ? parent[0] : 0;
    for (int i = 0; i < np; i++)
        if (commit_tree(c, parent[i], tree[i]) ||
            text(query(db, "SELECT oid FROM git_commits WHERE rev=%d", parent[i]), oid[i], 41) != 1)
            return -1;
    gitpack_unhex(EMPTY_TREE, none);
    c->root = node_new("", 0, GIT_M_DIR, np ? tree[0] : none);
    if (!c->root)
        return -1;
    c->root->dirty = true;
    if (local_changes(db, first, rev, !np && !skip_root))
        goto done;
    /* removals first: a file can become a directory */
    s = query(db, "SELECT path,hash FROM git_delta ORDER BY hash IS NOT NULL,path");
    step = SQLITE_ERROR;
    while (s && (step = sqlite3_step(s)) == SQLITE_ROW) {
        const char *path = col(s, 0), *hash = (const char *)sqlite3_column_text(s, 1);
        if (!hash) {
            if (node_set(c, c->root, path, 0, NULL))
                break;
            continue;
        }
        sqlite3_stmt *b;
        if (content(c, hash, &b))
            break;
        u8 id[20];
        gitpack_id(GIT_BLOB, sqlite3_column_blob(b, 0), (size_t)sqlite3_column_bytes(b, 0), id);
        sqlite3_finalize(b);
        gitpack_hex(id, hex);
        node_t *k = node_find(c, c->root, path);
        if (czgit_exec(db, "INSERT OR REPLACE INTO git_blobs VALUES(?,?)", hex, hash) ||
            node_set(c, c->root, path, k && file_mode(k->mode) ? k->mode : GIT_M_FILE, id))
            break;
    }
    sqlite3_finalize(s);
    if (step != SQLITE_DONE)
        goto done;
    if (np == 2) {
        czgit_request_t q = { 0 };
        int base = 0, tip;
        u8 id[20];
        if (text(query(db, "SELECT oid FROM revisions WHERE id=%d", parent[0]), q.oid, 65) != 1 ||
            text(query(db, "SELECT oid FROM revisions WHERE id=%d", parent[1]), q.other, 65) != 1)
            goto done;
        if (czgit_merge_base(db, &q, &base, &tip) < 0) {
            fail(c->out, "No single merge base; push this merge from a PC");
            goto done;
        }
        bool fromroot = !base && skip_root;
        if ((!fromroot && commit_tree(c, base, id)) || diff(c, fromroot ? NULL : id, tree[1], 0, 0, merge_change))
            goto done;
    }
    if (node_write(c, c->root))
        goto done;
    gitpack_hex(c->root->id, hex);
    s = query(db, "SELECT message,coalesce(strftime('%%s',stamp),0) FROM revisions WHERE id=%d", rev);
    if (s && sqlite3_step(s) == SQLITE_ROW) {
        strlcpy(stamp, col(s, 1), sizeof stamp);
        sqlite3_str *b = sqlite3_str_new(db);
        sqlite3_str_appendf(b, "tree %s\n", hex);
        for (int i = 0; i < np; i++)
            sqlite3_str_appendf(b, "parent %s\n", oid[i]);
        sqlite3_str_appendf(b, "author %s %s +0000\ncommitter %s %s +0000\n\n%s\n", c->job->ident, stamp, c->job->ident,
                            stamp, col(s, 0));
        int len = sqlite3_str_length(b);
        char *raw = sqlite3_str_finish(b), name[41];
        u8 id[20];
        if (raw) {
            gitpack_id(GIT_COMMIT, raw, (size_t)len, id);
            gitpack_hex(id, name);
            sqlite3_stmt *in = query(db, "INSERT INTO git_commits VALUES(%d,%Q,%Q,0,?)", rev, name, hex);
            if (in && !sqlite3_bind_blob(in, 1, raw, len, SQLITE_STATIC) && sqlite3_step(in) == SQLITE_DONE)
                rc = 0;
            sqlite3_finalize(in);
        }
        sqlite3_free(raw);
    }
    sqlite3_finalize(s);
    int *more = rc ? NULL : realloc(c->job->fresh, (size_t)(c->job->nfresh + 1) * sizeof *more);
    if (more) {
        c->job->fresh = more;
        more[c->job->nfresh++] = rev;
    } else
        rc = -1;
done:
    node_free(c->root);
    c->root = NULL;
    return rc;
}

/* ---- push: the pack ------------------------------------------------------------------------------ */
static int sent(ctx_t *c, const char *oid)      /* 1 = already in the pack */
{
    if (czgit_exec(c->db, "INSERT OR IGNORE INTO git_sent VALUES(?)", oid))
        return -1;
    return !sqlite3_changes(c->db);
}

static int send_change(ctx_t *c, const char *path, u32 omode, const u8 *oid, u32 nmode, const u8 *nid)
{
    if (!nmode || nmode == GIT_M_SUB || (oid && omode != GIT_M_DIR && nmode != GIT_M_DIR && !memcmp(oid, nid, 20)))
        return 0;
    char hex[41], hash[65];
    gitpack_hex(nid, hex);
    int r = sent(c, hex);
    if (r)
        return r < 0 ? -1 : 0;
    if (nmode == GIT_M_DIR) {
        u8 *data;
        size_t len;
        if (tree_data(c, nid, &data, &len))
            return -1;
        gitpack_add(&c->send, GIT_TREE, data, len);
        free(data);
        return 0;
    }
    sqlite3_stmt *s;
    r = stored(c, nid, hash);
    if (r < 0)
        return -1;
    if (!r) {
        if (c->merge)
            return 0;                       /* from the other side; the server checks */
        return fail(c->out, "%.60s is not on this device", path);
    }
    if (content(c, hash, &s))
        return -1;
    gitpack_add(&c->send, GIT_BLOB, sqlite3_column_blob(s, 0), (size_t)sqlite3_column_bytes(s, 0));
    sqlite3_finalize(s);
    return 0;
}

static int send_commit(ctx_t *c, int rev, bool skip_root)
{
    int first = 0, second = 0, shallow = 0;
    u8 tree[20], base[20];
    char oid[41];
    if (number(query(c->db, "SELECT shallow FROM git_commits WHERE rev=%d", rev), &shallow) != 1 || commit_tree(c, rev, tree))
        return -1;
    if (shallow)
        return fail(c->out, "The server lacks history that this shallow clone does not have");
    int up = number(query(c->db, "SELECT parent FROM revisions WHERE id=%d AND parent IS NOT NULL", rev), &first);
    c->merge = number(query(c->db, "SELECT parent FROM merges WHERE id=%d", rev), &second) > 0;
    bool root = up <= 0 || (!first && skip_root);
    if (up < 0 || (!root && commit_tree(c, first, base)))
        return -1;
    sqlite3_stmt *s = query(c->db, "SELECT raw,oid FROM git_commits WHERE rev=%d", rev);
    int rc = -1;
    if (s && sqlite3_step(s) == SQLITE_ROW) {
        strlcpy(oid, col(s, 1), sizeof oid);
        rc = sent(c, oid);
        if (!rc)
            gitpack_add(&c->send, GIT_COMMIT, sqlite3_column_blob(s, 0), (size_t)sqlite3_column_bytes(s, 0));
    }
    sqlite3_finalize(s);
    if (rc)
        return rc < 0 ? -1 : 0;
    u8 id[20];
    gitpack_unhex(EMPTY_TREE, id);
    if ((root || memcmp(base, tree, 20)) && memcmp(id, tree, 20) &&
        send_change(c, "", root ? 0 : GIT_M_DIR, root ? NULL : base, GIT_M_DIR, tree))
        return -1;
    if (!memcmp(id, tree, 20) && !sent(c, EMPTY_TREE))
        gitpack_add(&c->send, GIT_TREE, "", 0);
    return diff(c, root ? NULL : base, tree, 0, 0, send_change);
}

static int make_pack(ctx_t *c)
{
    czgit_job_t *job = c->job;
    sqlite3 *db = c->db;
    int tip, prev, r;
    bool tag = !strncmp(job->ref, "refs/tags/", 10), skip_root = empty_root(db);
    memset(job->old, '0', 40);
    job->old[40] = 0;
    strcpy(job->new, job->old);
    for (int i = 0; i < job->nrefs; i++)
        if (!strcmp(job->refs[i].name, job->ref))
            strcpy(job->old, job->refs[i].oid);
    bool exists = strspn(job->old, "0") != 40;
    /* Overwriting is only safe for what was fetched: like --force-with-lease */
    if ((job->force || job->delete) && exists) {
        char seen[41] = "";
        if (!tag && text(query(db, "SELECT oid FROM git_refs JOIN git_commits USING(rev) WHERE remote=%Q AND name=%Q",
                               job->remote, job->ref + strlen("refs/heads/")), seen, sizeof seen) < 0)
            return -1;
        if (tag && text(query(db, "SELECT oid FROM tags JOIN git_commits USING(rev) WHERE name=%Q", job->ref + 10), seen,
                        sizeof seen) < 0)
            return -1;
        if (strcmp(seen, job->old))
            return fail(c->out, "%.50s changed on the server; git fetch first", job->ref);
    }
    if (job->delete)
        return exists ? 0 : fail(c->out, "%.60s is not on the server", job->ref);
    if (number(query(db, "SELECT rev FROM %s WHERE name=%Q", tag ? "tags" : "tips", job->branch), &tip) != 1)
        return fail(c->out, "Unknown branch or tag %.60s", job->branch);
    if (!tip && skip_root)
        return fail(c->out, "Nothing to push: commit first");
    if (run(db, "CREATE TEMP TABLE git_have(id INTEGER PRIMARY KEY);CREATE TEMP TABLE git_tips(id INTEGER);"
                "CREATE TEMP TABLE git_sent(oid TEXT PRIMARY KEY)"))
        return -1;
    for (int i = 0; i < job->nrefs; i++) {
        const czgit_ref_t *ref = &job->refs[i];
        if (czgit_exec(db, "INSERT INTO git_tips SELECT rev FROM git_commits WHERE oid IN (?,?)", ref->oid, ref->peeled))
            return -1;
    }
    if (run(db, "INSERT INTO git_have WITH RECURSIVE w(id) AS (SELECT id FROM git_tips UNION "
                "SELECT parent FROM links JOIN w USING(id)) SELECT id FROM w"))
        return -1;
    char now[41] = "";
    if (text(query(db, "SELECT oid FROM git_commits WHERE rev=%d", tip), now, sizeof now) < 0)
        return -1;
    if (exists && !strcmp(now, job->old)) {
        strcpy(job->new, now);
        return 0;
    }
    if (exists && tag && !job->force)
        return fail(c->out, "Tag exists on the server");
    if (exists && !job->force) {
        int found = mapped(db, job->old, &prev);
        r = found <= 0 ? found :
            number(query(db, "WITH RECURSIVE w(id) AS (SELECT %d UNION SELECT parent FROM links JOIN w USING(id)) "
                             "SELECT 1 FROM w WHERE id=%d", tip, prev), &prev);
        if (r < 0)
            return -1;
        if (!r)
            return fail(c->out, "The server has newer commits: git pull first (or push --force)");
    }
    char sql[300];
    snprintf(sql, sizeof sql, "CREATE TEMP TABLE git_todo AS WITH RECURSIVE w(id) AS (SELECT %d UNION "
                              "SELECT parent FROM links JOIN w USING(id)) SELECT id FROM w WHERE id NOT IN git_have%s",
             tip, skip_root ? " AND id<>0" : "");
    if (run(db, sql))
        return -1;
    gitpack_begin(&c->send, PACK_MAX);
    for (int pass = 0; pass < 2; pass++) {
        sqlite3_stmt *s = query(db, pass ? "SELECT id FROM git_todo ORDER BY id DESC" :
                                "SELECT id FROM git_todo WHERE id NOT IN (SELECT rev FROM git_commits) ORDER BY id DESC");
        int rc = SQLITE_ERROR;
        while (s && (rc = sqlite3_step(s)) == SQLITE_ROW) {
            int rev = sqlite3_column_int(s, 0);
            if (pass ? send_commit(c, rev, skip_root) : export_commit(c, rev, skip_root))
                break;
            job->commits += pass;
            cz_yield();
        }
        sqlite3_finalize(s);
        if (rc != SQLITE_DONE)
            return -1;
    }
    if (gitpack_end(&c->send))
        return fail(c->out, "Too much to push at once (64 MiB) or out of memory");
    if (text(query(db, "SELECT oid FROM git_commits WHERE rev=%d", tip), job->new, 41) != 1)
        return -1;
    job->objects = (int)c->send.count;
    job->out = c->send.buf;
    job->out_len = c->send.len;
    c->send.buf = NULL;
    return 0;
}

/* The names of new commits only become final when the server has them: until
 * then a changed user.name must still have an effect. */
static int pushed(ctx_t *c)
{
    czgit_job_t *job = c->job;
    sqlite3 *db = c->db;
    if (!job->accepted) {
        for (int i = 0; i < job->nfresh; i++) {
            char num[16];
            snprintf(num, sizeof num, "%d", job->fresh[i]);
            if (czgit_exec(db, "DELETE FROM git_commits WHERE rev=?+0", num))
                return -1;
        }
        return 0;
    }
    if (strncmp(job->ref, "refs/heads/", 11))
        return 0;
    const char *name = job->ref + 11;
    if (job->delete)
        return czgit_exec(db, "DELETE FROM git_refs WHERE remote=? AND name=?", job->remote, name) ||
               czgit_exec(db, "DELETE FROM git_upstream WHERE remote=? AND ref=?", job->remote, job->ref);
    return czgit_exec(db, "INSERT OR REPLACE INTO git_refs SELECT ?,?,rev FROM git_commits WHERE oid=? LIMIT 1", job->remote,
                      name, job->new) ||
           czgit_exec(db, job->track ? "INSERT OR REPLACE INTO git_upstream SELECT name,?2,?3 FROM tips WHERE name=?1" :
                                       "INSERT OR IGNORE INTO git_upstream SELECT name,?2,?3 FROM tips WHERE name=?1",
                      job->branch, job->remote, job->ref);
}

/* ---- what the network part needs to know ------------------------------------------------------------ */
static int state(ctx_t *c)
{
    czgit_job_t *job = c->job;
    sqlite3 *db = c->db;
    char up[48] = "", ref[200] = "";
    int n = 0;
    if (job->clone) {
        /* a free name for the remote, before anything is downloaded */
        if (!empty_root(db))
            return fail(c->out, "Remotes need a store made by czgit init or git clone");
        if (number(query(db, "SELECT count(*) FROM tips WHERE rev<>0 OR name<>'main'"), &n) != 1)
            return -1;
        if (n >= CZGIT_BRANCHES)
            return fail(c->out, "All %d branches are in use; delete one first", CZGIT_BRANCHES);
        if (number(query(db, "SELECT 1 FROM git_remotes WHERE name='origin'"), &n) == 0)
            strcpy(job->remote, "origin");
        else if (number(query(db, "SELECT 1 FROM git_remotes WHERE name=%Q", job->remote), &n))
            return fail(c->out, "Remote %s exists; use git fetch %s", job->remote, job->remote);
        if (*job->branch && has_table(db, "worktrees") &&
            number(query(db, "SELECT 1 FROM worktrees WHERE name=%Q", job->branch), &n))
            return fail(c->out, "Worktree %s exists; give another name", job->branch);
    } else {
        if (*job->branch && (text(query(db, "SELECT remote FROM git_upstream WHERE branch=%Q", job->branch), up, sizeof up) < 0 ||
                             text(query(db, "SELECT ref FROM git_upstream WHERE branch=%Q", job->branch), ref, sizeof ref) < 0))
            return -1;
        strcpy(job->upstream, up);
        if (!*job->remote)
            strcpy(job->remote, up);
        if (!*job->remote &&
            text(query(db, "SELECT name FROM git_remotes WHERE name='origin' OR (SELECT count(*) FROM git_remotes)=1"),
                 job->remote, sizeof job->remote) < 0)
            return -1;
        if (!*job->remote)
            return fail(c->out, "No remote; use git remote add origin URL");
        if (text(query(db, "SELECT url FROM git_remotes WHERE name=%Q", job->remote), job->url, sizeof job->url) != 1)
            return fail(c->out, "Unknown remote %s", job->remote);
        strcpy(job->ref, strcmp(up, job->remote) ? "" : ref);
    }
    job->have = lines(query(db, "SELECT oid FROM (SELECT oid,0 k,rev FROM git_refs JOIN git_commits USING(rev) UNION "
                                "SELECT * FROM (SELECT oid,1,rev FROM git_commits ORDER BY rev LIMIT 256)) "
                                "GROUP BY oid ORDER BY min(k),rev"));
    job->shallow = lines(query(db, "SELECT oid FROM git_commits WHERE shallow ORDER BY rev"));
    job->tracked = lines(query(db, "SELECT name FROM git_refs WHERE remote=%Q ORDER BY name", job->remote));
    return job->have && job->shallow && job->tracked ? 0 : -1;
}

static int run_job(sqlite3 *db, czgit_job_t *job, czgit_reply_t *out)
{
    ctx_t *c = calloc(1, sizeof *c);
    if (!c)
        return fail(out, "Out of memory");
    c->db = db;
    c->job = job;
    c->out = out;
    int rc = -1;
    if (!run(db, "PRAGMA synchronous=FULL;BEGIN IMMEDIATE") && !schema(db)) {
        rc = job->kind == CZGIT_JOB_STATE ? state(c) : job->kind == CZGIT_JOB_IMPORT ? import(c) :
             job->kind == CZGIT_JOB_PACK ? make_pack(c) : pushed(c);
        if (rc && !*out->error)
            fail(out, "Repository: %.80s", sqlite3_errcode(db) == SQLITE_OK || sqlite3_errcode(db) >= SQLITE_ROW ?
                 "out of memory or damaged data" : sqlite3_errmsg(db));
        if (!rc && run(db, "COMMIT"))
            rc = fail(out, "Cannot save: %.80s", sqlite3_errmsg(db));
    } else
        fail(out, "Cannot change the repository: %.60s", sqlite3_errmsg(db));
    if (rc) {
        run(db, "ROLLBACK");
        job->nfresh = 0;
    }
    if (c->names)
        sqlite3_free(sqlite3_str_finish(c->names));
    gitpack_close(&c->pack);
    free(c->send.buf);
    free(c);
    return rc;
}

/* A job has pointers and does not fit a port message: the service takes it from here. */
static czgit_job_t *pending_job;
static cz_mutex_t job_lock;

int czgit_job(czgit_job_t *job, czgit_reply_t *out)
{
    czgit_request_t *q = calloc(1, sizeof *q);
    if (!q)
        return fail(out, "Out of memory");
    q->op = CZGIT_REMOTE;
    strcpy(q->repo, job->repo);
    cz_mutex_lock(&job_lock);
    pending_job = job;
    int rc = czgit_read(q, out);
    pending_job = NULL;
    cz_mutex_unlock(&job_lock);
    free(q);
    return rc;
}

int czgit_run_pending(sqlite3 *db, czgit_reply_t *out)
{
    czgit_job_t *job = pending_job;
    pending_job = NULL;
    return job ? run_job(db, job, out) : fail(out, "No remote job");
}

void czgit_job_free(czgit_job_t *job)
{
    free(job->have);
    free(job->shallow);
    free(job->tracked);
    free(job->out);
    free(job->fresh);
    free(job->note);
    job->have = job->shallow = job->tracked = job->note = NULL;
    job->out = NULL;
    job->fresh = NULL;
    job->nfresh = 0;
}

/* ---- hooks of the other commands ------------------------------------------------------------------------ */
/* git remote, git branch -r (inside czgit_command's transaction) */
int czgit_remotes(sqlite3 *db, const czgit_request_t *q, int n, char **a, czgit_reply_t *out)
{
    if (schema(db))
        return -1;
    sqlite3_stmt *s = NULL;
    if (!strcmp(q->other, "branch"))
        s = query(db, "SELECT remote||'/'||name||' '||substr(oid,1,10) FROM git_refs JOIN git_commits USING(rev) ORDER BY 1");
    else if (!n || (n == 1 && !strcmp(a[0], "-v")))
        s = query(db, n ? "SELECT name||' '||url FROM git_remotes ORDER BY name" : "SELECT name FROM git_remotes ORDER BY name");
    else if (n == 3 && (!strcmp(a[0], "add") || !strcmp(a[0], "set-url"))) {
        char url[256];
        if (czgit_remote_url(a[2], url, sizeof url))
            return fail(out, CZGIT_URL_HELP);
        if (strlen(a[1]) > 40 || !branch_name(a[1]) || strchr(a[1], '/'))
            return fail(out, "Invalid remote name");
        if (czgit_exec(db, *a[0] == 'a' ? "INSERT OR IGNORE INTO git_remotes VALUES(?1,?2)" :
                       "UPDATE git_remotes SET url=?2 WHERE name=?1", a[1], url))
            return -1;
        if (!sqlite3_changes(db))
            return fail(out, *a[0] == 'a' ? "Remote %s exists" : "Unknown remote %s", a[1]);
        snprintf(out->text, sizeof out->text, "%s %s", a[1], url);
        return 0;
    } else if (n == 2 && (!strcmp(a[0], "remove") || !strcmp(a[0], "rm"))) {
        if (czgit_exec(db, "DELETE FROM git_remotes WHERE name=?", a[1]))
            return -1;
        if (!sqlite3_changes(db))
            return fail(out, "Unknown remote %s", a[1]);
        return czgit_exec(db, "DELETE FROM git_refs WHERE remote=?", a[1]) ||
               czgit_exec(db, "DELETE FROM git_upstream WHERE remote=?", a[1]);
    } else
        return fail(out, "Check the arguments");
    int rc = SQLITE_ERROR;
    while (s && (rc = sqlite3_step(s)) == SQLITE_ROW)
        if (czgit_line(out, "%s\n", col(s, 0)))
            break;
    sqlite3_finalize(s);
    return rc == SQLITE_DONE ? 0 : -1;
}

/* "origin/main", or the start of a commit's name on the server */
int czgit_remote_ref(sqlite3 *db, const char *name, char oid[65])
{
    if (!has_table(db, "git_refs") || !*name || strlen(name) > 250)
        return -1;
    if (strchr(name, '/') && text(query(db, "SELECT oid FROM git_refs JOIN revisions ON rev=id WHERE remote||'/'||name=%Q", name),
                                  oid, 65) == 1)
        return 0;
    if (strlen(name) < 4 || name[strspn(name, "0123456789abcdef")])
        return -1;
    int n = 0;
    if (number(query(db, "SELECT count(DISTINCT oid) FROM git_commits WHERE oid>=%Q AND oid<%Q||'g'", name, name), &n) != 1 || n != 1)
        return -1;
    return text(query(db, "SELECT r.oid FROM git_commits g JOIN revisions r ON r.id=g.rev WHERE g.oid>=%Q AND g.oid<%Q||'g' LIMIT 1",
                      name, name), oid, 65) == 1 ? 0 : -1;
}

/* A local branch was renamed, or deleted (to NULL). */
int czgit_remote_branch(sqlite3 *db, const char *from, const char *to)
{
    if (!has_table(db, "git_upstream"))
        return 0;
    return to ? czgit_exec(db, "UPDATE OR REPLACE git_upstream SET branch=? WHERE branch=?", to, from) :
                czgit_exec(db, "DELETE FROM git_upstream WHERE branch=?", from);
}

/* After gc removed revisions: drop their names, and the trees only they used. */
int czgit_remote_gc(sqlite3 *db)
{
    if (!has_table(db, "git_trees"))
        return 0;
    if (run(db, "DELETE FROM git_commits WHERE rev NOT IN (SELECT id FROM revisions);"
                "DELETE FROM git_blobs WHERE hash IN (SELECT hash FROM trash);"
                "CREATE TEMP TABLE git_mark(id INTEGER PRIMARY KEY,oid TEXT UNIQUE);"
                "INSERT OR IGNORE INTO git_mark(oid) SELECT tree FROM git_commits"))
        return -1;
    sqlite3_stmt *next = query(db, "SELECT m.id,data FROM git_mark m JOIN git_trees USING(oid) WHERE m.id>? ORDER BY m.id LIMIT 1");
    sqlite3_stmt *add = query(db, "INSERT OR IGNORE INTO git_mark(oid) VALUES(?)");
    int rc = SQLITE_ERROR;
    for (sqlite3_int64 at = 0; next && add; ) {
        sqlite3_bind_int64(next, 1, at);
        if ((rc = sqlite3_step(next)) != SQLITE_ROW)
            break;
        at = sqlite3_column_int64(next, 0);
        size_t len = (size_t)sqlite3_column_bytes(next, 1), pos = 0;
        const u8 *data = sqlite3_column_blob(next, 1);
        gitpack_entry_t e;
        int r = 0;
        while (len && (r = gitpack_tree_next(data, len, &pos, &e)) > 0) {
            char hex[41];
            if (e.mode != GIT_M_DIR)
                continue;
            gitpack_hex(e.id, hex);
            if (sqlite3_bind_text(add, 1, hex, 40, SQLITE_STATIC) || sqlite3_step(add) != SQLITE_DONE || sqlite3_reset(add)) {
                r = -1;
                break;
            }
        }
        sqlite3_reset(next);
        if (r < 0) {
            rc = SQLITE_ERROR;
            break;
        }
    }
    sqlite3_finalize(next);
    sqlite3_finalize(add);
    return rc == SQLITE_DONE ? run(db, "DELETE FROM git_trees WHERE oid NOT IN (SELECT oid FROM git_mark)") : -1;
}

/* ---- URLs --------------------------------------------------------------------------------------------------- */
static const char word[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.";

/* What a repository may be called: it goes into a URL, or in quotes into a command. */
static bool plain_path(const char *s)
{
    return !strpbrk(s, "?# \t\r\n\"'\\!") && cz_utf8_validate(s, strlen(s));
}

int czgit_ssh_parts(const char *url, czgit_ssh_t *out)
{
    bool scheme = !strncmp(url, "ssh://", 6);
    const char *p = scheme ? url + 6 : url;
    if (!scheme && strstr(url, "://"))
        return -1;
    size_t n = strspn(p, word);
    memset(out, 0, sizeof *out);
    strcpy(out->user, "git");
    out->port = 22;
    if (p[n] == '@') {
        if (!n || *p == '-' || n >= sizeof out->user)
            return -1;
        snprintf(out->user, sizeof out->user, "%.*s", (int)n, p);
        p += n + 1;
        n = strspn(p, word);
    } else if (!scheme)
        return -1;                      /* USER@HOST:PATH, as scp has it */
    if (!n || *p == '-' || n >= sizeof out->host)
        return -1;
    snprintf(out->host, sizeof out->host, "%.*s", (int)n, p);
    p += n;
    if (scheme && *p == ':') {
        char *end;
        unsigned long port = strtoul(p + 1, &end, 10);
        if (end == p + 1 || !port || port > 65535)
            return -1;
        out->port = (u16)port;
        p = end;
    }
    if (*p != (scheme ? '/' : ':'))
        return -1;
    if (!scheme || p[1] == '~')         /* ssh://HOST/~/x is below the home directory */
        p++;
    if (*p == '-' || !p[strspn(p, "/")] || !plain_path(p))
        return -1;
    return strlcpy(out->path, p, sizeof out->path) < sizeof out->path ? 0 : -1;
}

int czgit_remote_url(const char *in, char *url, size_t size)
{
    char tmp[256];
    const char *slash = strchr(in, '/');
    czgit_ssh_t ssh;
    bool github = slash && slash > in && slash[1] && strspn(in, word) == (size_t)(slash - in) && !slash[1 + strspn(slash + 1, word)];
    int n = snprintf(tmp, sizeof tmp, github ? "https://github.com/%s" : "%s", in);
    if (n < 0 || n >= (int)sizeof tmp)
        return -1;
    while (n && tmp[n - 1] == '/')
        tmp[--n] = 0;
    if (czgit_ssh_parts(tmp, &ssh)) {
        const char *host = !strncmp(tmp, "https://", 8) ? tmp + 8 : !strncmp(tmp, "http://", 7) ? tmp + 7 : NULL;
        if (!host || !strchr(host, '/') || host[0] == '/' || strchr(tmp, '@') || !plain_path(tmp))
            return -1;
    }
    return strlcpy(url, tmp, size) < size ? 0 : -1;
}
#endif
