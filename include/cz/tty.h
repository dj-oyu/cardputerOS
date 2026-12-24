/* Byte-stream terminals and the command shell.
 *   tty: owner services/shell (generic helpers); implementations:
 *        - gui/term (on-screen VT100 terminal) - net/ssh (SSH channel)
 *        - kernel serial console
 *   terminal emulator widget: owner gui/term                               */
#pragma once
#include <cz/types.h>
#include <cz/keys.h>

typedef struct cz_tty cz_tty_t;
struct cz_tty {
    /* Read up to n bytes; returns >0 bytes, 0 on timeout, <0 when closed. */
    int  (*read)(cz_tty_t *t, void *buf, size_t n, int timeout_ms);
    int  (*write)(cz_tty_t *t, const void *buf, size_t n);
    void (*get_size)(cz_tty_t *t, int *cols, int *rows);
    void *priv;
    void (*input_ready)(void *arg);
    void *input_arg;
};
/* Producers signal input/close. The hook must be IRQ safe. */
static inline void cz_tty_signal_input(cz_tty_t *t)
{
    if (t->input_ready) t->input_ready(t->input_arg);
}
void cz_shell_watch_input(cz_tty_t *t, void (*ready)(void *), void *arg);
bool cz_shell_check_input(cz_tty_t *t);
int  cz_tty_printf(cz_tty_t *t, const char *fmt, ...) CZ_PRINTF(2, 3);
int  cz_tty_puts(cz_tty_t *t, const char *s);
/* Line editor with history (ANSI sequences). Returns length, -1 on EOF/closed. */
int  cz_tty_readline(cz_tty_t *t, const char *prompt, char *buf, size_t len);
cz_tty_t *cz_serial_tty(void);     /* UART console tty */

/* ---- more tty helpers (services/shell) ----------------------------------------
 * Line endings: cz_tty_write/printf/puts turn "\n" into "\r\n" (like a pty's
 * ONLCR) when the tty is a terminal, and write raw bytes when the shell has
 * redirected the command's output to a file (or after cz_tty_set_onlcr(t, false)).  tty->write implementations get
 * the bytes unmodified.  Commands should always print through these helpers.
 * Input: CR, LF and CR LF all mean Enter; NUL bytes are ignored.           */
#include <cz/shell_keys.h>
int  cz_tty_write(cz_tty_t *t, const void *buf, size_t n);
int  cz_tty_vprintf(cz_tty_t *t, const char *fmt, va_list ap);
/* One input byte (honours type-ahead kept by cz_shell_interrupted()).
 * Returns 0..255, -CZ_ETIMEDOUT, or -CZ_ECLOSED.  timeout -1 = forever.   */
int  cz_tty_getc(cz_tty_t *t, int timeout_ms);
/* Raw bytes (binary transfers): type-ahead first, then up to n bytes from
 * the tty.  Returns >0, 0 on timeout, -CZ_ECLOSED.                         */
int  cz_tty_read_raw(cz_tty_t *t, void *buf, size_t n, int timeout_ms);
/* One decoded key: a byte or a CZ_TTY_KEY_* code (see cz/shell_keys.h).
 * Same error returns as cz_tty_getc.                                       */
int  cz_tty_getkey(cz_tty_t *t, int timeout_ms);
/* Terminal size with a sane fallback (80x24) if the tty does not know it.  */
void cz_tty_size(cz_tty_t *t, int *cols, int *rows);
enum {
    CZ_RL_NOECHO     = 1 << 0,   /* password entry: nothing is echoed       */
    CZ_RL_NOHISTORY  = 1 << 1,   /* do not record / browse history          */
    CZ_RL_NOCOMPLETE = 1 << 2,   /* Tab inserts nothing, no completion      */
};
#define CZ_RL_INTERRUPTED (-2)
/* cz_tty_readline with flags.  Returns length, -1 on EOF (Ctrl+D on an empty
 * line) or closed tty, CZ_RL_INTERRUPTED on Ctrl+C (cz_tty_readline returns
 * 0 with an empty buffer instead).  History: 50 entries per tty.           */
int  cz_tty_readline_ex(cz_tty_t *t, const char *prompt, char *buf, size_t len, int flags);
#ifdef CZ_IME_SKK
bool cz_tty_noecho(cz_tty_t *t);
#endif
/* Free the per-tty state (history, type-ahead) kept by the helpers above.
 * Call it before destroying a tty that used readline/getkey, once no thread
 * reads from it any more (cz_shell_run frees it itself when the session
 * ends; a release during a running shell session is deferred until then). */
void cz_tty_release(cz_tty_t *t);
/* Output post-processing for t: on = LF -> CR LF (the default), off = raw
 * bytes, and commands treat t like a file (no colours, columns or full-screen
 * UI), e.g. an SSH exec session without a pty.  Kept until cz_tty_release().
 * Returns 0 or -CZ_E*.                                                     */
int  cz_tty_set_onlcr(cz_tty_t *t, bool on);

/* ---- shell ------------------------------------------------------------------ */
typedef int (*cz_shell_fn)(cz_tty_t *tty, int argc, char **argv);
/* A background process can supply the command's full stack at spawn.
 * Foreground callers still enter through the regular shell function. */
typedef struct {
    size_t stack_size;
    cz_shell_fn run;
} cz_shell_job_t;
typedef struct {
    const char *name;
    const char *help;       /* one line: "usage - description" */
    cz_shell_fn fn;
} cz_shell_cmd_t;
/* Keep the three-word SD command table stable. Only built-in commands
 * with a separate background entry need an additional registration. */
typedef struct {
    const cz_shell_cmd_t *cmd;
    const cz_shell_job_t *job;
} cz_shell_job_entry_t;
#define CZ_SHELL_CMD(cmdname, helptext, func)                                 \
    CZ_SHELL_CMD_ENTRY(#cmdname, helptext, func)
#define CZ_SHELL_CMD_JOB(cmdname, helptext, func, spec)                       \
    CZ_SHELL_CMD_ENTRY(#cmdname, helptext, func);                             \
    static const cz_shell_job_entry_t __cz_job_##func                         \
        __attribute__((used, section(".cz_shell_job"))) = { &__cz_cmd_##func, spec }
#define CZ_SHELL_CMD_ENTRY(name, helptext, func)                              \
    static const cz_shell_cmd_t __cz_cmd_##func                               \
        __attribute__((used, section(".cz_shell_cmd." name))) = { name, helptext, func }
const cz_shell_cmd_t *cz_shell_find(const char *name);
/* Interactive session on tty until "exit" or the tty closes. */
void cz_shell_run(cz_tty_t *tty);
/* Execute one command line. Returns the command's exit status. */
int  cz_shell_exec(cz_tty_t *tty, const char *line);
/* Per-session current directory */
const char *cz_shell_cwd(cz_tty_t *tty);
/* True once the user pressed Ctrl+C on tty since the current command started.
 * Long-running commands must poll it (cheap; it also yields the CPU every
 * ~20 ms) and return 130 when it becomes true.  Other typed bytes are kept as
 * type-ahead for the next prompt.                                          */
bool cz_shell_interrupted(cz_tty_t *t);
/* Standard input of a command: true when it comes from a pipe ("a | cmd")
 * or a file ("cmd < FILE") instead of the terminal.  cz_shell_read_stdin
 * reads it: >0 bytes, 0 at the end (on a terminal: Ctrl+D), <0 error.
 * Filters (cat, grep, wc, ...) read stdin when they get no FILE argument
 * and stdin is redirected.                                                 */
bool cz_shell_stdin_redirected(cz_tty_t *t);
/* The output of t goes to a terminal (not a file, a pipe or a raw SSH exec):
 * only then show progress lines, colours or full-screen output.            */
bool cz_shell_is_terminal(cz_tty_t *t);
int  cz_shell_read_stdin(cz_tty_t *t, void *buf, size_t n);
/* Sleep ms milliseconds (blocking on tty input, no polling); returns true
 * early if Ctrl+C was pressed or the tty closed.                           */
bool cz_shell_sleep(cz_tty_t *t, int ms);
/* Job control (docs/modules/shell.md).  In an interactive session a command runs
 * as a job; it stops (Ctrl+Z) or ends (`kill`) at its next
 * cz_shell_interrupted(), cz_shell_sleep() or read from tty, so there is
 * nothing to do for most commands.  A full-screen command that gets Ctrl+Z
 * (0x1a) as a key restores the screen, calls cz_shell_suspend() and redraws
 * when it returns: true = the job was stopped and continued, false = there is
 * no job control here.
 * cz_shell_background: the job does not own the terminal now.                */
bool cz_shell_suspend(cz_tty_t *t);
bool cz_shell_background(cz_tty_t *t);
/* Resolve path against the session's cwd ("." / ".." normalised). 0 or -CZ_E*. */
int  cz_shell_path(cz_tty_t *tty, const char *path, char *out, size_t outlen);
/* Shell variables of the session running on tty (NULL if unset).           */
const char *cz_shell_getvar(cz_tty_t *tty, const char *name);
int  cz_shell_setvar(cz_tty_t *tty, const char *name, const char *value);
/* Print "cmd: <error text>" for a -CZ_E* code; returns 1 (exit status).    */
int  cz_shell_error(cz_tty_t *tty, const char *cmd, const char *what, int err);

/* ---- on-screen terminal emulator (gui/term) --------------------------------- */
typedef struct cz_term cz_term_t;
cz_term_t *cz_term_create(int x, int y, int w, int h);   /* pixel area, uses cz_font_6x8 */
void cz_term_destroy(cz_term_t *t);
void cz_term_feed(cz_term_t *t, const void *data, size_t n);   /* VT100/xterm subset */
void cz_term_render(cz_term_t *t);                              /* draw dirty cells */
void cz_term_size(cz_term_t *t, int *cols, int *rows);
/* Convert a key event to the byte sequence a terminal sends (arrows -> ESC[A, Ctrl+C -> 0x03). */
int  cz_term_key_to_bytes(const cz_key_event_t *ev, char out[8]);
/* A tty whose output is rendered by t and whose input comes from the UI keyboard. */
cz_tty_t *cz_term_tty(cz_term_t *t);
