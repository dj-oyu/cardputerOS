#pragma once
#include <cz/types.h>
#include <cz/czgit_repo.h>

#ifdef CZ_CZGITFS
#define CZGIT_ROOT "/wt/"
#define CZGIT_PORT "czgitfs"
#else
#define CZGIT_ROOT "/sd/wt/"
#define CZGIT_PORT "czgit"
#endif
#define CZGIT_WINDOW 16
#define CZGIT_BRANCHES 64       /* local branches of one repository */
#define CZGIT_PAGE 4096
typedef struct {
    char oid[65], stamp[17], title[192];
    unsigned parents, lane;
    int pos, parent;
} czgit_revision_t;

typedef struct {
    char name[128], summary[160], tree[48];
    unsigned rev;
} czgit_tip_t;

typedef struct {
    int count, branches, writable, total, start;
    char newest[65];
    czgit_revision_t items[CZGIT_BRANCHES];     /* a walk fills CZGIT_WINDOW of them */
    czgit_tip_t tips[CZGIT_BRANCHES];
} czgit_history_t;

enum czgit_choice { CZ_VIEW, CZ_OURS, CZ_THEIRS, CZ_EDIT, CZ_UNDO, CZ_CONTINUE, CZ_ABORT, CZ_SKIP };

enum czgit_op { CZGIT_HISTORY, CZGIT_COUNT, CZGIT_FSCK, CZGIT_PLAN, CZGIT_WALK, CZGIT_LOOKUP, CZGIT_PREVIEW, CZGIT_MESSAGE, CZGIT_DIFF, CZGIT_CHECKS,
                CZGIT_STATUS, CZGIT_LS, CZGIT_CACHED, CZGIT_PENDING,
                CZGIT_STASH_LIST, CZGIT_STASH_SHOW, CZGIT_STAGE, CZGIT_UNSTAGE, CZGIT_RECORD,
                CZGIT_INIT, CZGIT_BRANCH, CZGIT_COMMIT, CZGIT_REMOVE,
                CZGIT_RENAME, CZGIT_DELETE, CZGIT_FORCE_DELETE, CZGIT_FILTER,
                CZGIT_GC, CZGIT_VACUUM, CZGIT_ADD_TREE, CZGIT_CHECKOUT, CZGIT_DROP_TREE, CZGIT_FF,
                CZGIT_REVERT, CZGIT_PICK, CZGIT_STASH_PUSH, CZGIT_STASH_APPLY,
                CZGIT_STASH_POP, CZGIT_STASH_DROP, CZGIT_MERGE, CZGIT_RESOLVE, CZGIT_REBASE, CZGIT_TODO, CZGIT_COMMAND, CZGIT_REMOTE,
                CZGIT_DESTROY /* the repository; slot: also what is saved nowhere else */ };
enum czgit_plan_mode { CZ_LINEAR, CZ_PLANNING, CZ_PLANNED, CZ_MERGES, CZ_COUSINS,
                       CZ_EDIT_MERGES, CZ_EDIT_COUSINS, CZ_RUN_MERGES, CZ_RUN_COUSINS };
enum czgit_edit { CZ_LIST, CZ_MOVE, CZ_PICK, CZ_SQUASH, CZ_FIXUP, CZ_DROP, CZ_REWORD };
/* Negative slots select a format or guard, separate from GUI row numbers. */
enum czgit_cli { CZ_NAMES=-1, CZ_STAT=-2, CZ_V2=-3, CZ_AMEND=-4, CZ_KEEP_MSG=-5, CZ_FILE_PATCH=-6, CZ_GUARDED_COMMIT=-7 };
#define CZ_TODO_ROWS 5
typedef struct {
    int first, last, lane, left, right;
    bool merge;
    char action[10], oid[11], title[192];
} czgit_step_t;
typedef struct {
    enum czgit_op op;
    int offset, slot, dest;
    char oid[65], other[65];
    char branch[128], path[512], message[512];
    char repo[CZGIT_REPO];      /* see czgit_repo.h */
} czgit_request_t;

#define CZ_FILE_ROWS 6
typedef struct {
    char path[512];
    char state;
    bool staged;
} czgit_file_row_t;

typedef struct {
    char error[100], stash_id[32];
    char token[65], operation[48];
    int resolved;
    int total, first;
    czgit_step_t rows[CZ_TODO_ROWS];
    bool conflict, ready, editable, rebasing, graph;
    union {
        czgit_history_t history;
        struct {
            czgit_file_row_t files[CZ_FILE_ROWS];
            int staged_count;
            bool pending, planning;
        };
        struct { char text[CZGIT_PAGE+1]; int more, next_slot; };
    };
} czgit_reply_t;

int czgit_read(const czgit_request_t *request, czgit_reply_t *result);
