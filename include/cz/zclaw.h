#pragma once
#include <cz/types.h>
#include <cz/keys.h>
#include <cz/vfs.h>

bool cz_zclaw_home(void);
enum cz_zclaw_key_result { ZCLAW_UNHANDLED, ZCLAW_HANDLED, ZCLAW_LEAVE };
enum cz_zclaw_key_result cz_zclaw_shortcut(const cz_key_event_t *key);

const char *cz_zclaw_entry(void);
#define CZ_ZCLAW_CHAT "/sd/zclaw/chat.mjs"

/* Append only: existing SD cards persist the position in this table.
 * The slug selects a fixed module, never an arbitrary settings path. */
#define CZ_ZCLAW_SKINS(X) \
    X(SORA,avatar_sora,"ソラ") X(FOX,avatar_fox,"キツネ") \
    X(JELLY,avatar_jelly,"ゼリー") X(RABBIT,avatar_rabbit,"ウサギ") \
    X(DENJIRO,avatar_denjiro,"でんじろう") X(BON,avatar_bon,"BON") X(CAT,avatar_cat,"電脳猫")
#define SKIN_ENUM(id,slug,name) SKIN_##id,
enum cz_zclaw_skin { CZ_ZCLAW_SKINS(SKIN_ENUM) SKIN_COUNT };
#undef SKIN_ENUM
enum cz_zclaw_skin cz_zclaw_skin(void);
const char *cz_zclaw_name(enum cz_zclaw_skin skin);
int cz_zclaw_fps(void);

/* Home needs only the two visible summaries. The outgoing row is a bitmap. */
enum { CZ_ZCLAW_LINES=2 };
typedef struct {
    char line[CZ_ZCLAW_LINES][64];
    u8 result[CZ_ZCLAW_LINES]; /* 0 running, 1 success, 2 failure */
    unsigned count;
    bool editing;
    u64 started, finished;
} cz_zclaw_activity_t;

typedef struct {
    cz_zclaw_activity_t activity;
    char draft[385], reply[1201], path[CZ_PATH_MAX];
    char live[241];             /* what the agent says while busy, may be empty */
    char provider[32], model[48], result[32];
    char expression[16];
    u64 expression_end;
    u64 elapsed_ms;
    enum cz_zclaw_skin speaker; /* captured when the request starts */
    int request_tokens, input_tokens, output_tokens;
    unsigned verification; /* 0 unseen, 1 pass, 2 fail, 3 running, 4 no verdict */
    bool busy, unread, awaiting;
} cz_zclaw_state_t;

/* Borrowed on the UI core until the next yield. */
const cz_zclaw_state_t *cz_zclaw_state(void);
bool cz_zclaw_enabled(void);
int cz_zclaw_timeout(void);
void cz_zclaw_clear(void);
/* Esc: silence playback or cancel the current request.  false: nothing to stop. */
bool cz_zclaw_stop(void);
const char *cz_zclaw_voice(void);     /* the voice that reads replies aloud (setting zclaw.voice); NULL: none */
void cz_zclaw_open_file(void);
/* Send a request at once and open ZClaw.  tree: the worktree the agent may change freely for it, NULL to talk only. */
bool cz_zclaw_ask(const char *tree, const char *text);
/* A question ("": a summary) about a page: title, address, an empty line, its text (copied).  The chat keeps it for the questions after
 * it, the history on the card does not.  open: ZClaw comes to the front.  0, or -CZ_EBUSY, -CZ_EPERM (off, or offline), -CZ_EINVAL, -CZ_ENOENT, -CZ_ENOMEM. */
int cz_zclaw_ask_page(const char *question, const char *page, bool open);
bool cz_zclaw_undecided(void);   /* an edit waits for the user's yes or no; a new request would drop it */
/* The host of the inference server in use; false: none is set up. */
bool cz_zclaw_server(char *host, size_t n);
bool cz_zclaw_play_asked(void);  /* once for each zclawPlay() from the chat UI */
int cz_zclaw_play(void);     /* the linked sketch, moving, full screen; -1: HOME, leave the event loop */
int cz_zcode_from_zclaw(const char *path);
void cz_zclaw_review(void);
bool cz_zclaw_history(void); /* true if caller must leave its event loop */
void cz_zclaw_record(const char *prompt, bool failed);
typedef struct chat_turn {
    struct chat_turn *next;
    char *reply;
    i64 stamp;
    int tokens, input_tokens, output_tokens;
    bool save;
    unsigned shown;             /* so many bytes of the question go to the history, 0: all */
    u8 speaker;
    char question[];
} chat_turn_t;
const char *cz_zclaw_usage_windows(const chat_turn_t *dirty);
bool cz_zclaw_save_turns(const chat_turn_t *first, const char *model);
bool cz_zclaw_flush(void);
int cz_zclaw_event(int task,int kind,const char *label,const char *body,const char *path,
                  const char *patch,const char *model,int tokens,bool finish);
bool cz_zclaw_from_editor(const char *path);
