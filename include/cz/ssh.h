/* SSH-2 client and server (owner: net/ssh).
 * The protocol core is transport agnostic (I/O callbacks) so it can be unit
 * tested on the host against OpenSSH; on the device it runs over cz_sock_t.
 *
 * Server: `sshd` service listening on port 22, host key at
 *   /sd/system/ssh/ssh_host_ed25519_key (generated on first start),
 *   users: password from settings "ssh.password" and/or keys in
 *   /sd/system/ssh/authorized_keys. Each session runs cz_shell_run().
 * Client: used by the SSH app / `ssh` shell command.                       */
#pragma once
#include <cz/types.h>
#include <cz/tty.h>

/* ---- server ---------------------------------------------------------------- */
int  cz_sshd_start(u16 port);   /* starts the listener thread */
void cz_sshd_stop(void);
bool cz_sshd_running(void);
int  cz_sshd_sessions(void);    /* active sessions */

/* ---- client ---------------------------------------------------------------- */
typedef struct cz_ssh_client cz_ssh_client_t;
typedef struct {
    const char *host;
    u16         port;           /* 22 */
    const char *user;
    const char *password;       /* NULL = try keys / ask */
    const char *key_path;       /* ed25519 private key (OpenSSH format) or NULL */
    /* Called when the password is needed / host key is unknown. May be NULL. */
    int  (*ask_password)(void *ctx, char *buf, size_t len);
    bool (*confirm_hostkey)(void *ctx, const char *fingerprint_sha256);
    void *ctx;
    int  cols, rows;            /* pty size */
    const char *term;           /* "xterm-256color" / "vt100" */
    const char *command;        /* NULL = interactive shell */
    const char *env;            /* "NAME=VALUE" for the command, or NULL; servers may ignore it */
    bool        split_stderr;   /* keep stderr out of the tty: cz_ssh_client_stderr() */
} cz_ssh_client_opts_t;
int  cz_ssh_connect(const cz_ssh_client_opts_t *opts, cz_ssh_client_t **out);
/* After connect the session behaves like a tty (read = remote output). */
cz_tty_t *cz_ssh_client_tty(cz_ssh_client_t *c);
int  cz_ssh_client_resize(cz_ssh_client_t *c, int cols, int rows);
void cz_ssh_client_close(cz_ssh_client_t *c);
const char *cz_ssh_last_error(void);

/* ---- additions (net/ssh) ------------------------------------------------------ */
/* Remote exit status once the session ended (-1 while running / unknown). */
int  cz_ssh_client_exit_status(cz_ssh_client_t *c);
/* With split_stderr: the start of what the command wrote to stderr. */
const char *cz_ssh_client_stderr(cz_ssh_client_t *c);
/* Send at most n bytes, as many as the server takes now; waits up to timeout_ms
 * for room.  Returns the count (0 = timeout) or <0. */
int  cz_ssh_client_write_some(cz_ssh_client_t *c, const void *data, size_t n, int timeout_ms);
/* Signal end of input to the remote command (like closing its stdin). */
int  cz_ssh_client_send_eof(cz_ssh_client_t *c);
/* True once the remote side closed the session or the connection dropped. */
bool cz_ssh_client_closed(cz_ssh_client_t *c);
/* Wait (timeout_ms, -1 = forever) until the session is closed; returns the
 * exit status (-1 unknown) or -CZ_ETIMEDOUT.  Use after the tty read returned
 * <0: the exit status may arrive after the end of output. */
int  cz_ssh_client_wait(cz_ssh_client_t *c, int timeout_ms);
/* Note: cz_ssh_client_close() frees the client; no other thread may still be
 * using its tty at that point. */

/* SHA256 fingerprint of the server host key ("SHA256:..."), "" if not loaded. */
const char *cz_sshd_fingerprint(void);
u16  cz_sshd_port(void);
/* Create an ed25519 key pair at path (NULL = /sd/system/ssh/id_ed25519, also
 * writes path.pub).  Fails with -CZ_EEXIST unless overwrite.  publine (may be
 * NULL) receives "ssh-ed25519 AAAA... comment". */
int  cz_ssh_keygen(const char *path, bool overwrite, char *publine, size_t len);
/* Public key line of an existing private key file (NULL = default key). */
int  cz_ssh_pubkey(const char *path, char *publine, size_t len);
