/* Portable shell core: key decoder, history, line editor, tokenizer, path and
 * time helpers.  No kernel dependencies: compiled into the kernel and into the
 * host unit tests (tests/host/shell).                                       */
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <cz/shell_keys.h>

/* ---- key decoder ----------------------------------------------------------- */
#define SH_KEY_NONE (-1)
typedef struct {
    int  state;          /* 0 idle, 1 ESC, 2 CSI, 3 SS3 */
    int  params[4];
    int  nparams;
    bool last_cr;
} sh_keydec_t;
void sh_keydec_reset(sh_keydec_t *d);
/* Feed one input byte: returns a key (byte or CZ_TTY_KEY_*) or SH_KEY_NONE. */
int  sh_keydec_feed(sh_keydec_t *d, int byte);
/* True while inside an escape sequence (caller should wait briefly).      */
bool sh_keydec_pending(const sh_keydec_t *d);
/* No more bytes arrived: lone ESC -> CZ_TTY_KEY_ESC, partial sequences dropped. */
int  sh_keydec_flush(sh_keydec_t *d);

/* ---- history -------------------------------------------------------------- */
#define SH_HIST_MAX 50
typedef struct {
    char *items[SH_HIST_MAX];   /* 0 = oldest */
    int   count;
    int   base;                 /* number of entries dropped (for numbering) */
} sh_hist_t;
void sh_hist_add(sh_hist_t *h, const char *line);
void sh_hist_clear(sh_hist_t *h);

/* ---- completion candidates ----------------------------------------------- */
typedef struct {
    char **items;               /* full replacement words; dirs end with '/' */
    int    n, cap;
} sh_compl_t;
int  sh_compl_add(sh_compl_t *c, const char *word);
void sh_compl_free(sh_compl_t *c);
/* word: the (unescaped) word before the cursor; cmdpos: first word of a command */
typedef void (*sh_complete_fn)(void *ctx, const char *word, bool cmdpos, sh_compl_t *out);

/* ---- line editor ----------------------------------------------------------- */
enum { SH_LE_NOECHO = 1, SH_LE_NOHIST = 2, SH_LE_NOCOMPLETE = 4 };   /* == CZ_RL_* */
enum { SH_LE_MORE = 0, SH_LE_DONE = 1, SH_LE_EOF = -1, SH_LE_INTR = -2 };
typedef void (*sh_write_fn)(void *ctx, const char *s, size_t n);
typedef struct {
    char  *buf;
    size_t cap, len, pos;          /* bytes; buf always NUL terminated */
    const char *prompt;
    int    plen;                   /* visible width of prompt */
    int    cols;
    int    scroll;                 /* first visible column of the line */
    int    flags;
    sh_hist_t *hist;
    int    hidx;
    char  *saved;                  /* line being edited while browsing history */
    char  *kill;                   /* kill buffer (Ctrl+K/U/W, Ctrl+Y yanks) */
    sh_complete_fn complete;
    void  *cctx;
    sh_write_fn write;
    void  *wctx;
    char   obuf[256];
    size_t olen;
} sh_ledit_t;
void sh_ledit_init(sh_ledit_t *e, char *buf, size_t cap, const char *prompt, int cols, int flags,
                   sh_hist_t *hist, sh_write_fn write, void *wctx);
void sh_ledit_start(sh_ledit_t *e);           /* print prompt */
int  sh_ledit_feed(sh_ledit_t *e, int key);   /* SH_LE_* */
void sh_ledit_done(sh_ledit_t *e);            /* free temporaries */
/* Take the prompt and the line off the screen (the cursor is then at the start
 * of an empty row: others may print whole lines), and draw them again. */
void sh_ledit_resize(sh_ledit_t *e, int cols);   /* the terminal's width changed */
void sh_ledit_hide(sh_ledit_t *e);
void sh_ledit_show(sh_ledit_t *e);
/* Visible width: skips ANSI escape sequences, counts UTF-8 code points. */
int  sh_visible_width(const char *s);

/* ---- tokenizer ------------------------------------------------------------- */
#define SH_MAX_ARGS 64
enum { SH_SEP_END = 0, SH_SEP_SEQ, SH_SEP_AND, SH_SEP_OR, SH_SEP_PIPE, SH_SEP_BG };
enum { SH_REDIR_NONE = 0, SH_REDIR_TRUNC, SH_REDIR_APPEND };
typedef struct {
    int   argc;
    char *argv[SH_MAX_ARGS + 1];
    int   nassign;              /* leading NAME=value words in argv */
    int   redir;                /* SH_REDIR_* (output) */
    char *redir_path;
    char *in_path;              /* < FILE, or NULL */
    int   sep;                  /* separator that ended this command */
} sh_cmd_t;
/* Variable lookup for $NAME / ${NAME} / $? / ~ (name "HOME"). tmp may be used
 * to format the value.  Return NULL if unset.                               */
typedef const char *(*sh_lookup_fn)(void *ctx, const char *name, char *tmp, size_t tmplen);
/* Parse the next command of *line and advance *line past its separator.
 * Returns 1 = command parsed (argc may be 0), 0 = end of input,
 * -1 = syntax error (*err set).  Words are stored in store.                */
int  sh_parse_next(const char **line, sh_cmd_t *cmd, char *store, size_t storelen,
                   sh_lookup_fn lookup, void *ctx, const char **err);
/* Look ahead over one list "a | b && c" up to ';', '&' or the end of the line:
 * *len = its length without the separator, *bg = ended by '&'.  Advances *line
 * past the separator; nothing is expanded.  store is scratch space.  Returns
 * like sh_parse_next. */
int  sh_parse_list(const char **line, size_t *len, bool *bg, char *store, size_t storelen, const char **err);
/* Characters of the separator that sh_parse_next consumed (0..2). */
int  sh_sep_len(int sep);
bool sh_valid_name(const char *s, size_t n);
/* sh_parse_next with flags: SH_PARSE_GLOB puts SH_GLOB_MARK before every
 * unquoted '*', '?' and '[' so that sh_glob_match knows which ones are
 * wildcards ("*.txt" vs '*.txt').  Words keep the marks: expand them with
 * sh_glob_match or remove them with sh_glob_strip. */
enum { SH_PARSE_GLOB = 1 };
#define SH_GLOB_MARK '\x01'
int  sh_parse_next_ex(const char **line, sh_cmd_t *cmd, char *store, size_t storelen,
                      sh_lookup_fn lookup, void *ctx, const char **err, int flags);
bool sh_has_glob(const char *word);                 /* contains a marked wildcard */
/* Match name against a marked pattern: '*' any run, '?' one character (UTF-8
 * aware), "[abc]" "[a-z]" "[!x]" "[^x]" classes.  A leading '.' in name is
 * only matched by a literal '.' (hidden files). */
bool sh_glob_match(const char *pat, const char *name);
void sh_glob_strip(char *word);                     /* remove the marks in place */

/* ---- paths / time ---------------------------------------------------------- */
/* Join path to cwd (unless absolute) and normalise "//", "." and "..".
 * Result is absolute without trailing '/'.  Returns 0 or -1 if too long.  */
int  sh_path_join(char *out, size_t outlen, const char *cwd, const char *path);
const char *sh_basename(const char *path);
/* "YYYY-MM-DD HH:MM:SS" (UTC) */
void sh_time_format(long long t, char out[20]);
/* Parse "YYYY-MM-DD HH:MM[:SS]" or "YYYY-MM-DDTHH:MM:SS"; returns 0 or -1. */
int  sh_time_parse(const char *s, long long *t);
/* Parse a decimal number of seconds ("1", "0.25") into ms; -1 on error.  */
long sh_parse_seconds(const char *s);
