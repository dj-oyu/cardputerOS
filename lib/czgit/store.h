#pragma once
#include <cz/czgit.h>
#include <sqlite3.h>

/* repo.c */
#define CZGIT_REPO_FILE (CZGIT_REPO+16)
size_t czgit_repo_prefix(const char *tree,char repo[CZGIT_REPO]);
int czgit_repo_vacant(const char *repo,czgit_reply_t *);
int czgit_repo_destroy(const czgit_request_t *,czgit_reply_t *);
/* worktree.c */
bool czgit_tree_name(const char *);
bool czgit_trees_changed(sqlite3 *);

int czgit_index_token(sqlite3 *db,const char *branch,char token[65]);

#ifdef CZ_CZGITFS
typedef struct { u64 db, journal, syncs, truncates; } czgit_io_t;
extern czgit_io_t czgit_io;
/* Restrict file enumeration at the root, before the recursive walk. */
#define CZGIT_AT(REV) \
    "WITH RECURSIVE walk(id) AS (SELECT dir FROM snapshots WHERE rev=" REV \
    " UNION ALL SELECT child FROM walk w JOIN edges e ON e.dir=w.id WHERE child IS NOT NULL) " \
    "SELECT d.prefix||e.name path,p.hash hash FROM walk w JOIN dirs d ON d.id=w.id " \
    "JOIN edges e ON e.dir=w.id JOIN payload p ON p.id=e.obj "

/* Walk changed directory pairs only. Walk the second side separately
 * for additions, including a file becoming a directory or vice versa. */
#define CZGIT_TREE_DELTA(LEFT,RIGHT) \
    "WITH RECURSIVE pairs(a,b) AS (SELECT x.dir,y.dir FROM snapshots x,snapshots y " \
    "WHERE x.rev=" LEFT " AND y.rev=" RIGHT " AND x.dir<>y.dir UNION ALL " \
    "SELECT e.child,f.child FROM pairs p JOIN edges e ON e.dir=p.a " \
    "LEFT JOIN edges f ON f.dir=p.b AND f.name=e.name " \
    "WHERE e.child IS NOT NULL AND e.child IS NOT f.child UNION ALL " \
    "SELECT NULL,f.child FROM pairs p JOIN edges f ON f.dir=p.b " \
    "LEFT JOIN edges e ON e.dir=p.a AND e.name=f.name WHERE f.child IS NOT NULL AND e.child IS NULL)," \
    "changes(path,old,new) AS (" \
    "SELECT d.prefix||e.name,x.hash,y.hash FROM pairs p JOIN dirs d ON d.id=p.a " \
    "JOIN edges e ON e.dir=p.a JOIN payload x ON x.id=e.obj " \
    "LEFT JOIN edges f ON f.dir=p.b AND f.name=e.name LEFT JOIN payload y ON y.id=f.obj " \
    "WHERE e.obj IS NOT f.obj UNION ALL " \
    "SELECT d.prefix||f.name,NULL,y.hash FROM pairs p JOIN dirs d ON d.id=p.b " \
    "JOIN edges f ON f.dir=p.b JOIN payload y ON y.id=f.obj " \
    "LEFT JOIN edges e ON e.dir=p.a AND e.name=f.name WHERE e.obj IS NULL) "

bool czgit_packed(sqlite3 *);
int czgit_storage_init(sqlite3 *);
int czgit_pack(sqlite3 *,const void *,int,const char *,sqlite3_int64 *);
typedef struct { u32 start,end,offset; } czgit_extent_t;
typedef struct {
    czgit_extent_t *items;
    unsigned count,capacity;
    size_t base;
} czgit_edits_t;
void czgit_forget_prefix(void);
sqlite3_int64 czgit_overwrite(sqlite3 *,sqlite3_int64,int,const czgit_edits_t *,const u8 *,
                              char hash[65],unsigned *scanned);
int czgit_range(sqlite3 *,sqlite3_int64,int,int,int,u8 *);
int czgit_snapshot_tree(sqlite3 *,const char *,bool,const char *,const char *);
int czgit_import_tree(sqlite3 *,int parent,int rev);
int czgit_storage_check(sqlite3 *);
int czgit_check_payloads(sqlite3 *);
int czgit_collect_candidates(sqlite3 *,const char *);
int czgitfs_version(sqlite3 *);
int czgitfs_forget(const char *repo,bool force);
bool czgitfs_object(sqlite3 *,const char *,char hash[65]);
int czgitfs_mount(void);
void czgitfs_enter(void);
sqlite3 *czgitfs_session(const czgit_request_t *);
int czgit_prepare(sqlite3 *,const char *,sqlite3_stmt **);
void czgit_done(sqlite3_stmt *);
void czgitfs_leave(void);
int czgitfs_check(sqlite3 *, const czgit_request_t *, czgit_reply_t *);
bool czgitfs_busy(const char *, bool);
void czgitfs_switched(const char *);
int czgitfs_before_commit(sqlite3 *, const char *);
int czgitfs_after_commit(sqlite3 *, const char *);
int czgit_file_state(sqlite3 *,const czgit_request_t *,char state[200]);
int czgitfs_stage(sqlite3 *,const char *,const char *,const char *);
#else
#define czgit_prepare(db,sql,out) sqlite3_prepare_v2(db,sql,-1,out,NULL)
#define czgit_done sqlite3_finalize
#endif
/* Use a revision-scoped iterator where the flat schema has an index. */
#ifdef CZ_CZGITFS
#define CZGIT_SNAPSHOT(DB,REV,BEFORE,AFTER) (czgit_packed(DB) ? \
    BEFORE CZGIT_AT(REV) AFTER : BEFORE "SELECT path,hash FROM files WHERE rev=" REV " " AFTER)
#else
#define CZGIT_SNAPSHOT(DB,REV,BEFORE,AFTER) BEFORE "SELECT path,hash FROM files WHERE rev=" REV " " AFTER
#endif
#define CZGIT_FILE_LIMIT (256 * 1024)

int czgit_open_schema(sqlite3 *);
int czgit_draft_active(sqlite3 *db, const char *tree);
int czgit_exec(sqlite3 *db, const char *sql, ...);
void czgit_hex(const u8 digest[32],char dst[65]);
int czgit_blob(sqlite3 *db, const void *bytes, int size, char hash[65]);
int czgit_read_bytes(const char *path, char **data, czgit_reply_t *out);
int czgit_save_blob(sqlite3 *db, const char *path, char hash[65], czgit_reply_t *out);
int czgit_record(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out);
int czgit_shelves(sqlite3 *db, bool create);
int czgit_replay(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out);
int czgit_inventory(char *path, unsigned depth, sqlite3_stmt *insert, size_t prefix);
int czgit_retire(sqlite3 *db, const char *oid);
int czgit_maintenance(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out);
int czgit_changes(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out);
int czgit_worktree(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out);
int czgit_tree(sqlite3 *db, const char *branch, char tree[48]);
int czgit_filter(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out);
int czgit_change(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out);
int czgit_patch(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out);

int czgit_command(sqlite3 *, const czgit_request_t *, czgit_reply_t *);
int czgit_snapshot(sqlite3 *);
int czgit_logged_commit(sqlite3 *, const char *);
int czgit_publish_delta(sqlite3 *,const char *,const char *,czgit_reply_t *);
int czgit_line(czgit_reply_t *,const char *,...);
int czgit_matching_lines(const char *left,int n,const char *right,int m);
int czgit_blame(sqlite3 *,const char *,const char *,czgit_reply_t *);
int czgit_merge_base(sqlite3 *, const czgit_request_t *, int *base, int *tip);
int czgit_run_pending(sqlite3 *, czgit_reply_t *);
int czgit_remotes(sqlite3 *, const czgit_request_t *, int, char **, czgit_reply_t *);
int czgit_remote_ref(sqlite3 *, const char *name, char oid[65]);
int czgit_remote_branch(sqlite3 *, const char *from, const char *to);
int czgit_remote_gc(sqlite3 *);
int czgit_export(sqlite3 *,const char *,const char *,bool,czgit_reply_t *);
