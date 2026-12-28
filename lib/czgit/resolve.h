#pragma once
#include "store.h"

typedef struct {
    sqlite3 *db;
    const czgit_request_t *cmd;
    czgit_reply_t *out;
    const char *path, *layer;
    char key[65], prior[65], edit[516];
    char summary[2048];
    int count, seen;
    char step[40], subject[100];
    bool waiting, answered, skip;
} resolution_t;

typedef struct { const char *data; int len; } fragment_t;
int czgit_choice(resolution_t *res, int line, fragment_t base, fragment_t ours,
                 fragment_t theirs, fragment_t *chosen);
int czgit_merge_base(sqlite3 *db, const czgit_request_t *q, int *base, int *tip);
int czgit_schema(sqlite3 *db);
static inline bool czgit_planning(int mode)
{
    return mode==CZ_PLANNING || mode==CZ_EDIT_MERGES || mode==CZ_EDIT_COUSINS;
}
int czgit_layout(sqlite3 *db, const char *tree);
int czgit_plan_create(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out);
int czgit_plan_edit(sqlite3 *db, const czgit_request_t *q, czgit_reply_t *out);
int czgit_resume(resolution_t *res, czgit_request_t *q);
int czgit_pause(resolution_t *res, const czgit_request_t *q);
int czgit_clear(sqlite3 *db, const char *tree);
int czgit_resolve_delta(sqlite3 *db, resolution_t *res);
int czgit_merge_local(sqlite3 *db, const char *path, char before[65], char after[65],
                      char **result, resolution_t *res);
