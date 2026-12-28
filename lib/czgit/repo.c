#ifdef CZ_CZGIT
/* See cz/czgit_repo.h. */
#include "store.h"
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define DIR   "/sd/git"
#ifdef CZ_CZGITFS
#define LOCAL "/sd/czvfs.db"
#else
#define LOCAL "/sd/czgit.db"
#endif
#define NAME_CHARS "abcdefghijklmnopqrstuvwxyz0123456789_-"

static bool plain(const char *name, size_t n)
{
    return n && n < CZGIT_REPO && strspn(name, NAME_CHARS) >= n;
}

int czgit_repo_file(const char *repo, char *path, size_t size)
{
    if (!*repo) return strlcpy(path, LOCAL, size) < size ? 0 : -1;
    if (!plain(repo, strlen(repo)) || !strcmp(repo, CZGIT_LOCAL)) return -1;
    return snprintf(path, size, DIR "/%s.db", repo) < (int)size ? 0 : -1;
}

bool czgit_repo_exists(const char *repo)
{
    char path[CZGIT_REPO_FILE];
    cz_stat_t st;
    return !czgit_repo_file(repo, path, sizeof path) && !cz_stat(path, &st) && !st.is_dir;
}

int czgit_repo_list(char (*names)[CZGIT_REPO], int max)
{
    int count = 0;
    if (max && czgit_repo_exists("")) names[count++][0] = 0;
    int first = count;
    cz_dir_t *d;
    if (cz_opendir(DIR, &d)) return count;
    cz_dirent_t e;
    while (count < max && cz_readdir(d, &e) > 0) {
        size_t n = strlen(e.name);
        if (e.is_dir || n < 4 || strcmp(e.name + n - 3, ".db")) continue;
        char name[CZGIT_REPO], path[CZGIT_REPO_FILE];
        if (n - 3 >= sizeof name) continue;
        memcpy(name, e.name, n - 3);
        name[n - 3] = 0;
        if (czgit_repo_file(name, path, sizeof path)) continue;
        int i = count++;
        for (; i > first && strcmp(names[i - 1], name) > 0; i--) strcpy(names[i], names[i - 1]);
        strcpy(names[i], name);
    }
    cz_closedir(d);
    return count;
}

/* The part of a worktree's name that names its repository, if there is one. */
size_t czgit_repo_prefix(const char *tree, char repo[CZGIT_REPO])
{
    size_t n = strcspn(tree, "@/");
    *repo = 0;
    if (!plain(tree, n)) return 0;
    memcpy(repo, tree, n);
    repo[n] = 0;
    return n;
}

void czgit_repo_of(const char *path, char repo[CZGIT_REPO])
{
    if (!strncmp(path, CZGIT_ROOT, strlen(CZGIT_ROOT))) path += strlen(CZGIT_ROOT);
    if (czgit_repo_prefix(path, repo) && !czgit_repo_exists(repo)) *repo = 0;
}

int czgit_repo_pick(const char *cwd, char repo[CZGIT_REPO], char error[100])
{
    *repo = 0;
    if (cwd && !strncmp(cwd, CZGIT_ROOT, strlen(CZGIT_ROOT)) && cwd[strlen(CZGIT_ROOT)]) {
        czgit_repo_of(cwd, repo);
        if (*repo || czgit_repo_exists("")) return 0;
        strcpy(error, "Not in a repository: git repo lists them");
        return -1;
    }
    char names[2][CZGIT_REPO];
    int n = czgit_repo_list(names, 2);
    if (n == 1 || (n && !*names[0])) {
        strcpy(repo, names[0]);
        return 0;
    }
    strcpy(error, n ? "Several repositories: cd " CZGIT_ROOT "NAME first (git repo lists them)" :
                      "No repository yet: git clone URL, or git init NAME");
    return -1;
}

int czgit_repo_tree(const char *repo, const char *name, char tree[CZGIT_REPO])
{
    size_t n = strlen(repo);
    if (!strncmp(name, CZGIT_ROOT, strlen(CZGIT_ROOT))) name += strlen(CZGIT_ROOT);
    bool own = n && !strncmp(name, repo, n) && (!name[n] || name[n] == '@');
    const char *leaf = own ? name[n] ? name + n + 1 : repo : name;
    if (!plain(leaf, strlen(leaf))) return -1;
    return snprintf(tree, CZGIT_REPO, n && !own ? "%s@%s" : "%s%s", n && !own ? repo : "", name) < CZGIT_REPO ? 0 : -1;
}

bool czgit_repo_owns(const char *path)
{
    return !strncasecmp(path, LOCAL, strlen(LOCAL)) || !strncasecmp(path, DIR "/", strlen(DIR "/")) ||
           !strncasecmp(path, CZGIT_ROOT, strlen(CZGIT_ROOT));
}

/* ---- create and delete ------------------------------------------------------------------------------ */
static int fail(czgit_reply_t *out, const char *error)
{
    if (!*out->error) strlcpy(out->error, error, sizeof out->error);
    return -1;
}

static const char *const sidecars[] = { "-wal", "-journal" };

/* Nothing of that name may be there: neither a store nor what a crash left of one. */
int czgit_repo_vacant(const char *repo, czgit_reply_t *out)
{
    char path[CZGIT_REPO_FILE], side[CZGIT_REPO_FILE + 8], names[CZGIT_REPOS + 1][CZGIT_REPO];
    cz_stat_t st;
    if (czgit_repo_file(repo, path, sizeof path)) return fail(out, "Repository names use a-z, 0-9, _ and -");
    if (cz_stat(path, &st) != -CZ_ENOENT) return fail(out, "Database already exists");
    for (int i = 0; i < 2; i++) {
        snprintf(side, sizeof side, "%s%s", path, sidecars[i]);
        if (cz_stat(side, &st) != -CZ_ENOENT) return fail(out, "Recover existing sidecar before init");
    }
    if (!*repo) return 0;
    snprintf(side, sizeof side, CZGIT_ROOT "%s", repo);
    if (cz_stat(side, &st) != -CZ_ENOENT) return fail(out, "A worktree has this name");
    if (czgit_repo_list(names, CZGIT_REPOS + 1) >= CZGIT_REPOS) return fail(out, "Too many repositories");
    return cz_mkdir_p(DIR) ? fail(out, "Cannot create " DIR) : 0;
}

static int count(sqlite3 *db, const char *sql, int *n)
{
    sqlite3_stmt *s = NULL;
    int rc = sqlite3_prepare_v2(db, sql, -1, &s, NULL) ? -1 : 0;
    if (!rc && sqlite3_step(s) == SQLITE_ROW) *n = sqlite3_column_int(s, 0);
    else rc = -1;
    sqlite3_finalize(s);
    return rc;
}

static bool has(sqlite3 *db, const char *table)
{
    return !sqlite3_table_column_metadata(db, "main", table, NULL, NULL, NULL, NULL, NULL, NULL);
}

/* What would be lost.  0 = nothing. */
static int unsaved(sqlite3 *db, czgit_reply_t *out)
{
    static const struct { const char *table, *error; } work[] = {
        { "staged", "Staged changes" }, { "shelves", "Stashed changes" },
#ifdef CZ_CZGITFS
        { "overlay", "Changes that are not committed" },
#endif
    };
    char sql[600];
    int n;
    for (size_t i = 0; i < sizeof work / sizeof *work; i++) {
        if (!has(db, work[i].table)) continue;
        snprintf(sql, sizeof sql, "SELECT count(*) FROM %s", work[i].table);
        if (count(db, sql, &n)) return fail(out, "Damaged repository");
        if (n) return fail(out, work[i].error);
    }
    if (has(db, "pending") && czgit_draft_active(db, NULL)) return fail(out, "An operation is not finished");
    if (czgit_trees_changed(db)) return fail(out, "Changes that are not committed");
    snprintf(sql, sizeof sql, "WITH RECURSIVE w(id) AS (%s UNION SELECT parent FROM links JOIN w USING(id)) "
             "SELECT count(*) FROM (SELECT rev FROM tips%s) WHERE rev NOT IN w AND rev<>0",
             has(db, "git_refs") ? "SELECT rev FROM git_refs" : "SELECT 0",
             has(db, "tags") ? " UNION SELECT rev FROM tags" : "");
    if (count(db, sql, &n)) return fail(out, "Damaged repository");
    if (!n) return 0;
    snprintf(out->error, sizeof out->error, "%d branches or tags have commits that are on no server", n);
    return -1;
}

#ifndef CZ_CZGITFS
/* An ordinary folder on the card.  path is a buffer of CZ_PATH_MAX. */
static int remove_folder(char *path, int depth)
{
    size_t base = strlen(path);
    for (;;) {
        cz_dir_t *d;
        cz_dirent_t e;
        if (depth > 16 || cz_opendir(path, &d)) return -1;
        int r;
        while ((r = cz_readdir(d, &e)) > 0 && (!strcmp(e.name, ".") || !strcmp(e.name, ".."))) {}
        cz_closedir(d);
        if (r < 0) return -1;
        if (!r) return cz_unlink(path);
        if (base + strlen(e.name) + 2 > CZ_PATH_MAX) return -1;
        path[base] = '/';
        strcpy(path + base + 1, e.name);
        r = e.is_dir ? remove_folder(path, depth + 1) : cz_unlink(path);
        path[base] = 0;
        if (r) return -1;
    }
}
#endif

/* q->slot: delete it whatever is lost */
int czgit_repo_destroy(const czgit_request_t *q, czgit_reply_t *out)
{
    char path[CZGIT_REPO_FILE], side[CZGIT_REPO_FILE + 8];
    if (!czgit_repo_exists(q->repo) || czgit_repo_file(q->repo, path, sizeof path)) return fail(out, "No such repository");
#ifdef CZ_CZGITFS
    if (czgitfs_forget(q->repo, q->slot != 0)) return fail(out, "Files of the repository are open");
#endif
    sqlite3 *db = NULL;
    int rc = -1;
#ifndef CZ_CZGITFS
    char (*trees)[CZGIT_REPO] = NULL;
    int ntrees = 0;
#endif
    if (!sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL) &&
        !sqlite3_exec(db, "PRAGMA locking_mode=EXCLUSIVE", NULL, NULL, NULL) && czgit_open_schema(db) >= 2) {
        rc = q->slot ? 0 : unsaved(db, out);
#ifndef CZ_CZGITFS
        sqlite3_stmt *s = NULL;
        if (!rc && has(db, "worktrees") && !sqlite3_prepare_v2(db, "SELECT name FROM worktrees", -1, &s, NULL)) {
            trees = sqlite3_malloc(CZGIT_BRANCHES * sizeof *trees);
            while (trees && ntrees < CZGIT_BRANCHES && sqlite3_step(s) == SQLITE_ROW) {
                const char *name = (const char *)sqlite3_column_text(s, 0);
                if (name && czgit_tree_name(name)) strcpy(trees[ntrees++], name);
            }
            if (!trees) rc = fail(out, "Out of memory");
        }
        sqlite3_finalize(s);
#endif
    } else if (q->slot) rc = 0;         /* damaged: only the files can go */
    else fail(out, "Damaged repository; --force deletes it anyway");
    sqlite3_close(db);
#ifndef CZ_CZGITFS
    for (int i = 0; !rc && i < ntrees; i++) {
        char dir[CZ_PATH_MAX];
        cz_stat_t st;
        snprintf(dir, sizeof dir, CZGIT_ROOT "%s", trees[i]);
        if (!cz_stat(dir, &st) && remove_folder(dir, 0)) rc = fail(out, "Cannot delete a worktree; is a file open?");
    }
    sqlite3_free(trees);
#endif
    /* the database last: what is left after a power cut can be deleted again */
    for (int i = 0; !rc && i < 3; i++) {
        snprintf(side, sizeof side, "%s%s", path, i < 2 ? sidecars[i] : "");
        int r = cz_unlink(side);
        if (r && r != -CZ_ENOENT) rc = fail(out, "Cannot delete the database");
    }
    if (rc) return -1;
    cz_vfs_sync_all();
    snprintf(out->text, sizeof out->text, "Deleted %s", *q->repo ? q->repo : CZGIT_LOCAL);
    return 0;
}
#endif
