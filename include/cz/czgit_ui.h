#pragma once
#include <cz/czgit.h>

/* Shared foreground actions. The caller owns its draft and handles HOME. */
enum czgit_ui_result {
    CZ_GIT_QUIT=-3, CZ_GIT_STALE=-2, CZ_GIT_ERROR=-1, CZ_GIT_CANCEL=0,
    CZ_GIT_ADDED=1, CZ_GIT_REMOVED=2, CZ_GIT_COMMITTED=3
};

int czgit_ui_commit(czgit_request_t *q, czgit_reply_t *out, int staged, const char *token);
int czgit_ui_stage(czgit_request_t *q, czgit_reply_t *out, bool remove);
#ifdef CZ_CZGITFS
typedef bool (*czgit_match_fn)(const void *context, const char *path);
int czgit_file_status(const char *path, czgit_request_t *request, czgit_reply_t *out);
int czgit_ui_file(const char *path, czgit_match_fn matches, const void *context);
int czgit_ui_choose_tree(char name[256]);
#endif
