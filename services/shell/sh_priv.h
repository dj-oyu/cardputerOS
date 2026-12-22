/* Internal interfaces shared by the shell's source files. */
#pragma once
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh_core.h"

/* The VFS lives in the fs module; reference it weakly so the shell keeps
 * working (with "no filesystem" errors) in builds where fs is missing.    */
#pragma weak cz_open
#pragma weak cz_read
#pragma weak cz_write
#pragma weak cz_seek
#pragma weak cz_fsize
#pragma weak cz_close
#pragma weak cz_opendir
#pragma weak cz_readdir
#pragma weak cz_closedir
#pragma weak cz_stat
#pragma weak cz_mkdir
#pragma weak cz_unlink
#pragma weak cz_rename
#pragma weak cz_statfs

#define SH_PATH_MAX 256

/* ---- background jobs (sh_jobs.c) ------------------------------------------ */
/* Run one parsed command (assignments, redirection) on tty t. */
int  sh_run_parsed(cz_tty_t *t, sh_cmd_t *c);
/* Give tty `to` a session copied from `from`: cwd, variables, $?; output
 * without LF -> CR LF.  0 or -CZ_ENOMEM. */
int  sh_state_clone(cz_tty_t *from, cz_tty_t *to);
/* `cmd &`: start c in a background process.  Returns the shell status. */
int  sh_job_start(cz_tty_t *t, const sh_cmd_t *c);

extern const cz_shell_cmd_t __shell_cmd_start[], __shell_cmd_end[];

const cz_shell_job_t *sh_job_spec(const cz_shell_cmd_t *cmd);
bool sh_have_vfs(void);
/* Prints "<cmd>: no filesystem" and returns false if the VFS is missing. */
bool sh_vfs_check(cz_tty_t *t, const char *cmd);
/* Output of the current command goes to a terminal (not redirected). */
bool sh_is_terminal(cz_tty_t *t);
sh_hist_t *sh_history(cz_tty_t *t);
/* "12.3K" style sizes */
void sh_human(u64 bytes, char out[16]);
const char *sh_strerror(int err);

/* Tiny getopt: spec "ln:" = flags l, n (n takes an argument).
 * Returns index of the first operand, or -1 after printing an error. */
typedef struct {
    bool on[128];
    const char *arg[128];
} sh_opt_t;
int sh_getopt(cz_tty_t *t, int argc, char **argv, const char *spec, sh_opt_t *o);

/* Read a whole file (max bytes) into a malloc'd NUL terminated buffer. */
int sh_read_file(const char *path, size_t max, char **data, size_t *len);
