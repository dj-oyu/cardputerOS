#ifdef CZ_CZGIT
#include "store.h"
#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>

#define GRACE (14LL*24*60*60)
#define CLOCK_MIN 1577836800LL
#define AGE_SCHEMA "CREATE TABLE IF NOT EXISTS gc_age(id INTEGER PRIMARY KEY,since INTEGER NOT NULL)"

static int run(sqlite3 *db, const char *sql)
{
    return sqlite3_exec(db,sql,NULL,NULL,NULL)==SQLITE_OK ? 0 : -1;
}

static int fail(czgit_reply_t *out, const char *msg)
{
    strlcpy(out->error,msg,sizeof out->error);
    return -1;
}

static int number(sqlite3 *db, const char *sql, i64 *value)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    int rc=sqlite3_step(s);
    if (rc==SQLITE_ROW) *value=sqlite3_column_int64(s,0);
    sqlite3_finalize(s);
    return rc==SQLITE_ROW ? 0 : -1;
}

static int timed(sqlite3 *db, const char *sql, i64 time, const char *oid)
{
    sqlite3_stmt *s;
    if (sqlite3_prepare_v2(db,sql,-1,&s,NULL)) return -1;
    int rc=sqlite3_bind_int64(s,1,time);
    if (!rc && oid) rc=sqlite3_bind_text(s,2,oid,-1,SQLITE_STATIC);
    if (!rc) rc=sqlite3_step(s);
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : -1;
}

/* Timestamp the lost tip in the same transaction as branch -D. A later
 * deletion of a recovered branch restarts the grace period. */
int czgit_retire(sqlite3 *db, const char *oid)
{
    if (run(db,AGE_SCHEMA)) return -1;
    return timed(db,"INSERT OR REPLACE INTO gc_age SELECT id,?1 FROM revisions WHERE oid=?2",
                 cz_wallclock(),oid);
}

static int stats(sqlite3 *db, char *dest, int capacity, i64 *bytes)
{
    i64 pages, size, available, commits, blobs;
    if (number(db,"PRAGMA page_size",&size) || number(db,"PRAGMA page_count",&pages) ||
        number(db,"PRAGMA freelist_count",&available) ||
        number(db,"SELECT count(*) FROM revisions",&commits) ||
        number(db,"SELECT count(*) FROM blobs",&blobs)) return -1;
    *bytes=pages*size;
    sqlite3_snprintf(capacity,dest,"commits=%lld blobs=%lld\ndb=%lld used=%lld reusable=%lld bytes",
                     commits,blobs,*bytes,*bytes-available*size,available*size);
    return 0;
}

static int check_blobs(sqlite3 *db, czgit_reply_t *out)
{
    sqlite3_stmt *s;
#ifdef CZ_CZGITFS
    if (czgit_packed(db)) return czgit_check_payloads(db) ? fail(out,"fsck: blob hash or size mismatch") : 0;
#endif
    if (sqlite3_prepare_v2(db,"SELECT hash,data FROM blobs",-1,&s,NULL)) return -1;
    int rc;
    while ((rc=sqlite3_step(s))==SQLITE_ROW) {
        if (sqlite3_column_type(s,1)!=SQLITE_BLOB || sqlite3_column_bytes(s,0)!=64) break;
        int n=sqlite3_column_bytes(s,1);
        if (n>CZGIT_FILE_LIMIT) break;
        const u8 *data=sqlite3_column_blob(s,1);
        const u8 *hash=sqlite3_column_text(s,0);
        if (!hash || (n && !data)) break;
        u8 digest[32];
        cz_sha256(n ? data : (const u8 *)"",n,digest);
        const char hex[]="0123456789abcdef";
        int i=0;
        for (;i<32;i++)
            if (hash[2*i]!=hex[digest[i]>>4] || hash[2*i+1]!=hex[digest[i]&15]) break;
        if (i!=32) break;
    }
    sqlite3_finalize(s);
    return rc==SQLITE_DONE ? 0 : fail(out,"fsck: blob hash or size mismatch");
}

static int verify(sqlite3 *db, czgit_reply_t *out, bool full)
{
    sqlite3_stmt *s;
    const char *pragma=full ? "PRAGMA integrity_check(1)" : "PRAGMA quick_check(1)";
    if (sqlite3_prepare_v2(db,pragma,-1,&s,NULL)) return -1;
    const unsigned char *result=sqlite3_step(s)==SQLITE_ROW ? sqlite3_column_text(s,0) : NULL;
    bool ok=result && !strcmp((const char *)result,"ok");
    sqlite3_finalize(s);
    if (!ok) return fail(out,"fsck: SQLite integrity failure");

#ifdef CZ_CZGITFS
    if (czgit_packed(db) && czgit_storage_check(db)) return fail(out,"fsck: broken persistent tree");
#endif
    /* Packed stores verify every edge and snapshot once above. Expanding
     * every file in every historical revision repeats that work. */
#ifdef CZ_CZGITFS
    if (!czgit_packed(db))
#endif
    {
        i64 bad;
        if (number(db,"SELECT EXISTS(SELECT 1 FROM files WHERE rev IS NULL OR rev NOT IN (SELECT id FROM revisions) "
                      "OR path IS NULL OR path='' OR hash IS NULL OR NOT EXISTS(SELECT 1 FROM blobs WHERE blobs.hash=files.hash))",
                   &bad) || bad) return fail(out,"fsck: missing revision or blob");
    }
    /* Every parent must be older, so cycles are impossible. Local IDs
     * encode different inputs across versions; verify format and links. */
    static const struct { const char *query, *error; } checks[]={
        {"SELECT count(*) NOT BETWEEN 1 AND " CZ__STR(CZGIT_BRANCHES) " FROM tips","branch count"},
        {"SELECT EXISTS(SELECT 1 FROM tips WHERE name IS NULL OR name='' OR rev IS NULL "
         "OR rev NOT IN (SELECT id FROM revisions))","broken tip"},
        {"SELECT (SELECT count(*) FROM revisions WHERE parent IS NULL)<>1 OR EXISTS("
         "SELECT 1 FROM revisions WHERE id>0 OR (parent IS NULL AND id<>0) OR parent<=id OR "
         "parent NOT IN (SELECT id FROM revisions) OR length(oid)<>64 OR oid GLOB '*[^0-9a-f]*' "
         "OR lane NOT BETWEEN 0 AND 3 OR length(stamp)<>16 OR title IS NULL OR message IS NULL)",
         "invalid revision or parent"},
        {"SELECT EXISTS(SELECT 1 FROM merges m LEFT JOIN revisions r USING(id) WHERE r.id IS NULL OR "
         "m.parent IS NULL OR m.parent<=m.id OR m.parent=r.parent OR m.parent NOT IN (SELECT id FROM revisions))",
         "invalid merge parent"},
        {"SELECT EXISTS(SELECT 1 FROM tags WHERE rev NOT IN (SELECT id FROM revisions))","broken tag"},
        {"SELECT EXISTS(SELECT 1 FROM git_refs WHERE rev NOT IN (SELECT id FROM revisions)) OR "
         "EXISTS(SELECT 1 FROM git_commits WHERE rev NOT IN (SELECT id FROM revisions))","broken remote ref"},
        {"SELECT EXISTS(SELECT 1 FROM hunt WHERE start NOT IN (SELECT id FROM revisions) OR "
         "good NOT IN (SELECT id FROM revisions) OR bad NOT IN (SELECT id FROM revisions))","broken bisect"},
        {"SELECT EXISTS(SELECT 1 FROM staged WHERE branch IS NULL OR branch NOT IN (SELECT name FROM tips) "
         "OR path IS NULL OR path='' OR (hash IS NOT NULL AND NOT EXISTS(SELECT 1 FROM blobs WHERE blobs.hash=staged.hash)))","broken index"},
        {"SELECT EXISTS(SELECT 1 FROM saves WHERE sid NOT IN (SELECT id FROM shelves)) "
         "OR EXISTS(SELECT 1 FROM held WHERE hash NOT IN (SELECT hash FROM blobs))","broken stash"},
#ifdef CZ_CZGITFS
        {"SELECT EXISTS(SELECT 1 FROM overlay WHERE tree NOT IN (SELECT name FROM worktrees) "
         "OR path='' OR (hash<>'' AND hash NOT IN (SELECT hash FROM blobs)))","broken overlay"},
#endif
        {"SELECT EXISTS(SELECT 1 FROM worktrees WHERE branch IS NULL OR branch NOT IN (SELECT name FROM tips))",
         "broken worktree ref"}
    };
    for (unsigned i=0;i<sizeof checks/sizeof checks[0];i++) {
        i64 bad;
        if (number(db,checks[i].query,&bad) || bad) {
            snprintf(out->error,sizeof out->error,"fsck: %s",checks[i].error);
            return -1;
        }
    }
    return full ? check_blobs(db,out) : 0;
}

/* Old v2 cards may lack these optional tables. Shadow missing ones in
 * memory for inspection without modifying the card. */
static int optional(sqlite3 *db, const char *name, const char *sql)
{
    if (sqlite3_table_column_metadata(db,"main",name,NULL,NULL,NULL,NULL,NULL,NULL)==SQLITE_OK) return 0;
    return run(db,sql);
}

static int plan(sqlite3 *db, bool now, bool preview, czgit_reply_t *out)
{
    i64 clock=cz_wallclock();
    if (clock<CLOCK_MIN) clock=0;
    if (preview) {
        if (optional(db,"gc_age","CREATE TEMP TABLE gc_age(id INTEGER PRIMARY KEY,since INTEGER)")) return -1;
    } else if (run(db,AGE_SCHEMA)) return -1;
    /* A paused replay pins its inputs even after a branch is moved or
     * removed. Walk their ancestors just like ordinary branch tips. */
    if (optional(db,"pending","CREATE TEMP TABLE pending(head TEXT,source TEXT)") ||
        optional(db,"steps","CREATE TEMP TABLE steps(oid TEXT)") ||
        run(db,"CREATE TEMP TABLE live(id INTEGER PRIMARY KEY);"
               "WITH RECURSIVE walk(id) AS (SELECT rev FROM tips UNION SELECT rev FROM tags UNION SELECT rev FROM git_refs UNION "
               "SELECT start FROM hunt UNION SELECT good FROM hunt UNION SELECT bad FROM hunt UNION "
               "SELECT id FROM revisions WHERE oid IN (SELECT head FROM pending UNION "
               "SELECT source FROM pending UNION SELECT oid FROM steps) UNION "
               "SELECT parent FROM links JOIN walk USING(id) WHERE parent IS NOT NULL)"
               " INSERT INTO live SELECT id FROM walk;"
               "CREATE TEMP TABLE roots(id INTEGER PRIMARY KEY,since INTEGER);"
               "INSERT INTO roots SELECT id,since FROM gc_age WHERE id IN (SELECT id FROM revisions) "
               "AND id NOT IN live;")) return -1;
    /* Old unreferenced leaves get a full grace period at first collection.
     * Unknown clocks never cause an automatic prune. */
    if (timed(db,"INSERT OR IGNORE INTO roots SELECT id,?1 FROM revisions WHERE id NOT IN live "
                 "AND id NOT IN (SELECT parent FROM links)",clock,NULL) ||
        timed(db,"UPDATE roots SET since=?1 WHERE since<1577836800",clock,NULL)) return -1;
    if (!now && timed(db,"WITH RECURSIVE keep(id) AS (SELECT id FROM roots WHERE since>?1 "
                         "UNION SELECT parent FROM links JOIN keep USING(id) WHERE parent IS NOT NULL) "
                         "INSERT OR IGNORE INTO live SELECT id FROM keep",
                         clock<CLOCK_MIN ? -1 : clock-GRACE,NULL)) return -1;
    if (run(db,"CREATE TEMP TABLE dead(id INTEGER PRIMARY KEY);"
               "INSERT INTO dead SELECT id FROM revisions WHERE id NOT IN live;"
               "CREATE TEMP TABLE trash(hash TEXT PRIMARY KEY)")) return -1;
    const char *sizes="SELECT coalesce(sum(length(data)),0) FROM blobs WHERE hash IN trash";
#ifdef CZ_CZGITFS
    if (czgit_packed(db)) {
        /* Materialize reachable directories once, shared across all roots.
         * Reuse the mark set in both dry-run accounting and sweep. */
        if (run(db,"CREATE TEMP TABLE marked(id INTEGER PRIMARY KEY);"
                   "WITH RECURSIVE walk(id) AS (SELECT dir FROM snapshots WHERE rev IN live UNION "
                   "SELECT child FROM walk w JOIN edges ON dir=w.id WHERE child IS NOT NULL) "
                   "INSERT INTO marked SELECT id FROM walk;"
                   "INSERT INTO trash SELECT hash FROM payload WHERE id NOT IN "
                   "(SELECT obj FROM edges WHERE dir IN marked AND obj IS NOT NULL) "
                   "AND hash NOT IN (SELECT hash FROM held UNION ALL SELECT hash FROM staged "
                   "WHERE hash IS NOT NULL UNION ALL SELECT hash FROM overlay WHERE hash<>'')")) return -1;
        sizes="SELECT coalesce(sum(n),0) FROM payload WHERE hash IN trash";
    } else
#endif
    if (run(db,"INSERT INTO trash SELECT hash FROM blobs WHERE hash NOT IN "
               "(SELECT hash FROM files WHERE rev IN live UNION SELECT hash FROM held UNION SELECT hash FROM staged WHERE hash IS NOT NULL"
#ifdef CZ_CZGITFS
               " UNION SELECT hash FROM overlay WHERE hash<>''"
#endif
               ")"))
        return -1;
    i64 commits, blobs, bytes, protected;
    if (number(db,"SELECT count(*) FROM dead",&commits) ||
        number(db,"SELECT count(*) FROM trash",&blobs) ||
        number(db,sizes,&bytes) ||
        number(db,"SELECT count(*) FROM roots WHERE id IN live",&protected)) return -1;
    sqlite3_snprintf(sizeof out->text,out->text,
        "%s commits=%lld blobs=%lld payload=%lld bytes\nprotected_tips=%lld grace_days=%d",
        preview?"Dry run":"Pruned",commits,blobs,bytes,protected,now?0:14);
    if (preview) return 0;
#ifdef CZ_CZGITFS
    if (czgit_packed(db)) {
        if (run(db,"DELETE FROM snapshots WHERE rev IN dead;"
                   "DELETE FROM edges WHERE dir NOT IN marked;DELETE FROM dirs WHERE id NOT IN marked;"
                   "DELETE FROM payload WHERE hash IN trash")) return -1;
    } else
#endif
    if (run(db,"DELETE FROM files WHERE rev IN dead;DELETE FROM blobs WHERE hash IN trash")) return -1;
    return run(db,
                  "DELETE FROM merges WHERE id IN dead;DELETE FROM revisions WHERE id IN dead;"
                  "DELETE FROM gc_age WHERE id NOT IN (SELECT id FROM roots) OR id IN dead;"
                  "INSERT OR REPLACE INTO gc_age SELECT id,since FROM roots WHERE id NOT IN dead") ||
           czgit_remote_gc(db) ? -1 : 0;
}

int czgit_maintenance(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out)
{
    bool preview=q->op==CZGIT_PLAN, compact=q->op==CZGIT_VACUUM;
    bool write=compact || q->op==CZGIT_GC;
    i64 before;
    char report[192];
    if (q->op==CZGIT_COUNT) return stats(db,out->text,sizeof out->text,&before);
    if (optional(db,"git_refs","CREATE TEMP TABLE git_refs(rev INTEGER)") ||
        optional(db,"git_commits","CREATE TEMP TABLE git_commits(rev INTEGER)") ||
        optional(db,"tags","CREATE TEMP TABLE tags(rev INTEGER)") ||
        optional(db,"hunt","CREATE TEMP TABLE hunt(start INTEGER,good INTEGER,bad INTEGER)") ||
        optional(db,"staged","CREATE TEMP TABLE staged(branch,path,hash)") ||
        optional(db,"worktrees","CREATE TEMP TABLE worktrees(name,branch)")) return -1;
    if (verify(db,out,q->op==CZGIT_FSCK || compact)) return -1;
    if (q->op==CZGIT_FSCK) {
        strcpy(out->text,"fsck: OK (SQLite, refs, parents, index, SHA-256 blobs)");
        return 0;
    }
    if (stats(db,report,sizeof report,&before)) return -1;
    if (compact) {
        u64 free_bytes;
        if (cz_statfs("/sd",NULL,&free_bytes) || free_bytes<(u64)before*2+1024*1024)
            return fail(out,"Not enough free space for VACUUM");
    }
    if (run(db,write ? "PRAGMA synchronous=FULL; BEGIN IMMEDIATE" : "BEGIN") ||
        plan(db,!strcmp(q->other,"now"),preview,out) || run(db,"COMMIT")) {
        run(db,"ROLLBACK");
        return fail(out,"GC failed; check the database and free space");
    }
    if (compact) {
        /* Change temp_store only after closing all statements and the GC
         * transaction. SQLite discards the temporary planning tables. */
        if (run(db,"PRAGMA temp_store=FILE; VACUUM"))
            return fail(out,"GC committed; VACUUM failed");
        i64 after;
        if (stats(db,report,sizeof report,&after)) return fail(out,"GC committed; cannot read size");
        char line[100];
        sqlite3_snprintf(sizeof line,line,"\nVACUUM before=%lld after=%lld bytes",before,after);
        strcat(out->text,line);
    }
    if (write && !compact && stats(db,report,sizeof report,&before))
        return fail(out,"GC committed; cannot read size");
    strcat(out->text,"\n");
    strcat(out->text,report);
    return 0;
}
#endif
