/* Internal interface of the MicroPython port (lib/python).
 *
 * One interpreter at a time: MicroPython keeps its state in globals
 * (mp_state_ctx), so `python` refuses to start while another session (other
 * terminal, SSH, USB console) is running it.  The interpreter runs in its own
 * thread with a large stack; the shell thread that typed `python` waits. */
#pragma once
#include <cz/types.h>
#include <cz/tty.h>

#define CZ_MP_RX_SIZE 512

typedef struct cz_mp_session {
    cz_tty_t   *tty;            /* stdin/stdout/stderr                          */
    bool        closed;         /* tty reported EOF / write error               */
    bool        interrupted;    /* Ctrl+C seen while code was running           */
    u8          rx[CZ_MP_RX_SIZE];
    u32         rx_head, rx_tail;
    u64         last_yield_us;
    /* what to run */
    enum { CZ_MP_REPL, CZ_MP_FILE, CZ_MP_STRING, CZ_MP_MODULE } mode;
    const char *target;         /* file path, code string or module name        */
    int         argc;           /* sys.argv[0..] (argv[0] = script / "-c" / "")  */
    char      **argv;
    bool        raw_repl;       /* start in raw REPL (tools)                    */
    bool        inspect;        /* -i: REPL after the script                    */
    char        cwd[512];       /* shell cwd at start: os.getcwd()               */
    size_t      heap_size;
    size_t      stack_size;
    int         exit_code;
    char        fail[96];       /* fatal error text, if any                     */
} cz_mp_session_t;

extern cz_mp_session_t *cz_mp_cur;

/* mphal.c */
void cz_mp_hal_session_start(cz_mp_session_t *s);
void cz_mp_poll_input(int timeout_ms);       /* read tty bytes into the ring */
int  cz_mp_errno(int cz_err);                /* -CZ_E* -> MP_E* (positive)  */

/* vfs_cz.c */
/* Close every file / directory handle Python code left open (session end). */
void cz_mp_vfs_close_all(void);
void cz_mp_vfs_mount_root(const char *cwd);
