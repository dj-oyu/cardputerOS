#pragma once
#include <cz/types.h>
#include <cz/vfs.h>

bool cz_zclaw_home(void);

#define CZ_SORA_APP "/sd/zclaw/Sora.js"
#define CZ_SORA_CHAT "/sd/zclaw/chat.mjs"

/* Persisted skin numbers are also the order of the Sora.js scene table. */
enum cz_sora_skin { SKIN_SORA, SKIN_FOX, SKIN_JELLY, SKIN_RABBIT, SKIN_DENJIRO, SKIN_BON, SKIN_CAT, SKIN_COUNT };
#define CZ_SORA_SKINS(X) \
    X(SORA,"ソラ") X(FOX,"キツネ") X(JELLY,"ゼリー") X(RABBIT,"ウサギ") \
    X(DENJIRO,"でんじろう") X(BON,"BON") X(CAT,"電脳猫")
enum cz_sora_skin cz_sora_skin(void);
const char *cz_sora_name(enum cz_sora_skin skin);
int cz_sora_fps(void);

/* Home needs only the two visible summaries. The outgoing row is a bitmap. */
enum { CZ_SORA_LINES=2 };
typedef struct {
    char line[CZ_SORA_LINES][64];
    u8 result[CZ_SORA_LINES]; /* 0 running, 1 success, 2 failure */
    unsigned count;
    bool editing;
    u64 started, finished;
} cz_sora_activity_t;

typedef struct {
    cz_sora_activity_t activity;
    char draft[385], reply[1201], path[CZ_PATH_MAX];
    char live[241];             /* what Sora says while busy, may be empty */
    char provider[32], model[48], result[32];
    char expression[16];
    u64 expression_end;
    u64 elapsed_ms;
    enum cz_sora_skin speaker; /* captured when the request starts */
    bool busy, unread, awaiting;
} cz_sora_state_t;

/* Borrowed on the UI core until the next yield. */
const cz_sora_state_t *cz_sora_state(void);
bool cz_sora_enabled(void);
int cz_sora_timeout(void);
void cz_sora_clear(void);
/* Esc: silence Sora, or give up the request she works on (asks first while she develops).  false: nothing to stop. */
bool cz_sora_stop(void);
const char *cz_sora_voice(void);     /* the voice that reads replies aloud (setting sora.voice); NULL: none */
void cz_sora_open_file(void);
/* Send a request at once and open ZClaw.  tree: the worktree Sora may change freely for it, NULL to talk only. */
bool cz_sora_ask(const char *tree, const char *text);
bool cz_sora_play_asked(void);  /* once for each soraPlay() of Sora.js */
int cz_sora_play(void);     /* the linked sketch, moving, full screen; -1: HOME, leave the event loop */
int cz_zcode_from_sora(const char *path);
void cz_sora_review(void);
bool cz_sora_history(void); /* true if caller must leave its event loop */
void cz_sora_record(const char *prompt, bool failed);
typedef struct chat_turn {
    struct chat_turn *next;
    char *reply;
    i64 stamp;
    int tokens;
    bool save;
    u8 speaker;
    char question[];
} chat_turn_t;
bool cz_sora_save_turns(const chat_turn_t *first, const char *model);
bool cz_sora_flush(void);
int cz_sora_event(int task,int kind,const char *label,const char *body,const char *path,
                  const char *patch,const char *model,int tokens,bool finish);
bool cz_sora_from_editor(const char *path);
