#pragma once
#include <cz/czgit.h>
#include <sqlite3.h>

#ifdef CZ_CZGITFS
bool czgit_packed(sqlite3 *);
int czgit_storage_init(sqlite3 *);
int czgit_pack(sqlite3 *,const void *,int,const char *);
sqlite3_int64 czgit_overwrite(sqlite3 *,sqlite3_int64,int,int,int,const u8 *,char hash[65]);
int czgit_range(sqlite3 *,sqlite3_int64,int,int,int,u8 *);
int czgit_snapshot_tree(sqlite3 *,const char *,bool,const char *,const char *);
int czgit_storage_check(sqlite3 *);
int czgit_prune_dirs(sqlite3 *);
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
int czgitfs_stage(sqlite3 *,const char *,const char *,const char *);
#else
#define czgit_prepare(db,sql,out) sqlite3_prepare_v2(db,sql,-1,out,NULL)
#define czgit_done sqlite3_finalize
#endif
#define CZGIT_FILE_LIMIT (256 * 1024)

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
int czgit_blame(sqlite3 *,const char *,const char *,czgit_reply_t *);
int czgit_export(sqlite3 *,const char *,const char *,bool,czgit_reply_t *);
