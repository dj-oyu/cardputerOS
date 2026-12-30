/* SSH-2 protocol core: internal definitions shared by buf.c, key.c,
 * transport.c, chan.c, server.c and client.c.  Portable (see ssh_os.h).   */
#pragma once
#include <cz/types.h>
#include <cz/crypto.h>
#include <cz/tty.h>
#include <cz/ssh.h>
#include "ssh_os.h"

#define SSH_VERSION_STRING  "SSH-2.0-CardputerOS_1.0"

/* ---- message numbers (RFC 4250) ------------------------------------------ */
enum {
    SSH_MSG_DISCONNECT = 1, SSH_MSG_IGNORE = 2, SSH_MSG_UNIMPLEMENTED = 3, SSH_MSG_DEBUG = 4,
    SSH_MSG_SERVICE_REQUEST = 5, SSH_MSG_SERVICE_ACCEPT = 6, SSH_MSG_EXT_INFO = 7,
    SSH_MSG_KEXINIT = 20, SSH_MSG_NEWKEYS = 21,
    SSH_MSG_KEX_ECDH_INIT = 30, SSH_MSG_KEX_ECDH_REPLY = 31,
    SSH_MSG_USERAUTH_REQUEST = 50, SSH_MSG_USERAUTH_FAILURE = 51, SSH_MSG_USERAUTH_SUCCESS = 52,
    SSH_MSG_USERAUTH_BANNER = 53, SSH_MSG_USERAUTH_PK_OK = 60, SSH_MSG_USERAUTH_INFO_REQUEST = 60,
    SSH_MSG_USERAUTH_PASSWD_CHANGEREQ = 60, SSH_MSG_USERAUTH_INFO_RESPONSE = 61,
    SSH_MSG_GLOBAL_REQUEST = 80, SSH_MSG_REQUEST_SUCCESS = 81, SSH_MSG_REQUEST_FAILURE = 82,
    SSH_MSG_CHANNEL_OPEN = 90, SSH_MSG_CHANNEL_OPEN_CONFIRMATION = 91,
    SSH_MSG_CHANNEL_OPEN_FAILURE = 92, SSH_MSG_CHANNEL_WINDOW_ADJUST = 93,
    SSH_MSG_CHANNEL_DATA = 94, SSH_MSG_CHANNEL_EXTENDED_DATA = 95, SSH_MSG_CHANNEL_EOF = 96,
    SSH_MSG_CHANNEL_CLOSE = 97, SSH_MSG_CHANNEL_REQUEST = 98, SSH_MSG_CHANNEL_SUCCESS = 99,
    SSH_MSG_CHANNEL_FAILURE = 100,
};
enum {  /* disconnect reasons */
    SSH_DISC_PROTOCOL_ERROR = 2, SSH_DISC_KEY_EXCHANGE_FAILED = 3, SSH_DISC_MAC_ERROR = 5,
    SSH_DISC_SERVICE_NOT_AVAILABLE = 7, SSH_DISC_HOST_KEY_NOT_VERIFIABLE = 9,
    SSH_DISC_BY_APPLICATION = 11, SSH_DISC_TOO_MANY_CONNECTIONS = 12,
    SSH_DISC_NO_MORE_AUTH_METHODS = 14,
};

/* ---- sizes ------------------------------------------------------------------ */
#define SSH_MAX_PACKET      (64 * 1024)  /* largest packet_length we accept      */
#define SSH_CHAN_WINDOW     (32 * 1024)  /* receive window = ring buffer size     */
#define SSH_CHAN_MAXPKT     (16 * 1024)  /* max data per CHANNEL_DATA we accept   */
#define SSH_TX_CHUNK        (16 * 1024)  /* max data per CHANNEL_DATA we send     */
#define SSH_MAX_CHANS       4
#define SSH_REKEY_BYTES     (512ULL * 1024 * 1024)
#define SSH_IO_TIMEOUT_MS   30000        /* mid-packet / handshake read timeout  */

/* ---- buffers (buf.c) --------------------------------------------------------- */
typedef struct { u8 *p; size_t len, cap; bool err; } ssh_buf_t;
void ssh_buf_init(ssh_buf_t *b);
void ssh_buf_free(ssh_buf_t *b);              /* wipes */
bool ssh_buf_reserve(ssh_buf_t *b, size_t extra);
void ssh_put(ssh_buf_t *b, const void *d, size_t n);
void ssh_put_u8(ssh_buf_t *b, u8 v);
void ssh_put_bool(ssh_buf_t *b, bool v);
void ssh_put_u32(ssh_buf_t *b, u32 v);
void ssh_put_str(ssh_buf_t *b, const void *d, size_t n);
void ssh_put_cstr(ssh_buf_t *b, const char *s);
void ssh_put_mpint(ssh_buf_t *b, const u8 *be, size_t n);   /* unsigned big-endian */

typedef struct { const u8 *p; size_t n; bool err; } ssh_rd_t;
static inline void ssh_rd_init(ssh_rd_t *r, const void *p, size_t n) { r->p = p; r->n = n; r->err = false; }
u8   ssh_get_u8(ssh_rd_t *r);
bool ssh_get_bool(ssh_rd_t *r);
u32  ssh_get_u32(ssh_rd_t *r);
const u8 *ssh_get_str(ssh_rd_t *r, size_t *len);           /* pointer into the packet */
bool ssh_get_cstr(ssh_rd_t *r, char *out, size_t outlen);   /* copy, NUL terminated */
bool ssh_str_is(const u8 *s, size_t n, const char *lit);
bool ssh_namelist_has(const u8 *list, size_t n, const char *name);
/* First entry of client list also present in server list; false if none. */
bool ssh_namelist_pick(const u8 *cl, size_t cn, const u8 *sl, size_t sn, char *out, size_t outlen);
static inline u32 ssh_be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static inline void ssh_wbe32(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

/* ---- keys (key.c) -------------------------------------------------------------- */
#define SSH_ED25519_BLOB_LEN 51       /* string "ssh-ed25519" + string pub[32] */
typedef struct { u8 seed[32], pub[32]; char comment[64]; } ssh_key_t;
void ssh_key_blob(const u8 pub[32], u8 blob[SSH_ED25519_BLOB_LEN]);
int  ssh_key_blob_parse(const u8 *blob, size_t len, u8 pub[32]);   /* 0 or -CZ_EPROTO */
void ssh_fingerprint(const u8 pub[32], char out[64]);              /* "SHA256:..." */
int  ssh_key_generate(ssh_key_t *k, const char *comment);
int  ssh_key_parse_private(const char *text, size_t len, ssh_key_t *k);
int  ssh_key_format_private(const ssh_key_t *k, char **out, size_t *len);  /* malloc'd */
int  ssh_key_format_public(const u8 pub[32], const char *comment, char *out, size_t outlen);
int  ssh_key_load(const char *path, ssh_key_t *k);
int  ssh_key_save(const char *path, const ssh_key_t *k);           /* + path.pub */
/* Load, or generate and save (save failures are reported via *saved=false). */
int  ssh_key_load_or_create(const char *path, ssh_key_t *k, const char *comment,
                            bool *created, bool *saved);
/* authorized_keys: 1 if pub is listed. */
bool ssh_authorized_key(const char *path, const u8 pub[32]);
/* known_hosts: 0 match, 1 unknown host, -CZ_EAUTH key mismatch. */
int  ssh_known_hosts_check(const char *path, const char *host, u16 port, const u8 pub[32]);
int  ssh_known_hosts_add(const char *path, const char *host, u16 port, const u8 pub[32]);
/* Parse one "ssh-ed25519 BASE64 [comment]" (with optional leading options). */
int  ssh_parse_pubkey_line(const char *line, size_t len, u8 pub[32]);

/* ---- transport (transport.c) ------------------------------------------------- */
enum { SSH_ROLE_CLIENT = 0, SSH_ROLE_SERVER = 1 };
enum { SSH_CIPHER_NONE = 0, SSH_CIPHER_CHACHAPOLY, SSH_CIPHER_AES128_CTR, SSH_CIPHER_AES256_CTR };
enum { SSH_MAC_NONE = 0, SSH_MAC_HMAC_SHA256, SSH_MAC_HMAC_SHA256_ETM };

typedef struct {
    int  cipher, mac;
    u32  seq;
    u32  block;          /* padding alignment */
    u32  taglen;         /* bytes after the packet (poly1305 tag or HMAC) */
    cz_chachapoly_ctx cp;
    cz_aes_ctx aes;
    u8   ctr[16];
    u8   mac_key[32];
    u64  bytes;          /* since the last key exchange */
    u32  packets;
} ssh_dir_t;

typedef struct ssh_conn ssh_conn_t;
typedef struct ssh_chan ssh_chan_t;

struct ssh_conn {
    int        role;
    ssh_io_t  *io;
    char       peer[80];
    int        refs;
    char       v_local[64], v_peer[256];
    ssh_dir_t  tx, rx;
    ssh_wq_t   wq;             /* any state change: tx lock, kex, windows, data */
    /* transmit */
    ssh_buf_t  txb;            /* packet under construction */
    bool       tx_busy;
    bool       tx_defer;       /* current packet goes to `deferred` */
    bool       tx_hold;        /* new keys active, deferred queue not yet flushed */
    ssh_buf_t  deferred;       /* control messages built during a key exchange */
    /* receive */
    u8        *rxb;
    size_t     rxb_cap;
    const u8  *in;             /* current payload (in[0] = message number) */
    size_t     in_len;
    u32        in_seq;
    /* key exchange */
    bool       kex_active;     /* our KEXINIT sent, NEWKEYS not yet */
    bool       kex_done_once;
    bool       in_first_kex;
    bool       strict;         /* kex-strict-*-v00@openssh.com negotiated */
    bool       peer_ext_info;  /* server: client offered ext-info-c */
    bool       skip_guess;     /* first_kex_packet_follows with a wrong guess */
    ssh_buf_t  kex_local;      /* our KEXINIT payload (I_C or I_S) */
    u8         session_id[32];
    u8         peer_hostkey[32];    /* client: server host key of the first kex */
    u64        rekey_limit;
    u32        rx_since_kexinit;
    /* server host key */
    const ssh_key_t *hostkey;
    /* client: accept host key? 0 = yes */
    int      (*verify_hostkey)(ssh_conn_t *c, const u8 pub[32]);
    void      *user;
    /* state */
    bool       dead;
    bool       closing;
    char       err[160];
    u64        last_rx_ms;
    /* connection protocol */
    ssh_chan_t *chans[SSH_MAX_CHANS];
    u32        chan_seq;
    /* role hooks: CHANNEL_OPEN (NULL = refuse all), CHANNEL_REQUEST (return 1
     * if handled incl. the reply, 0 = unknown -> FAILURE if want_reply) */
    int      (*chan_open)(ssh_conn_t *c, const u8 *type, size_t tlen, u32 sender, u32 win, u32 maxpkt);
    int      (*chan_request)(ssh_conn_t *c, ssh_chan_t *ch, const u8 *type, size_t tlen,
                             bool want_reply, ssh_rd_t *r);
};

ssh_conn_t *ssh_conn_new(int role, ssh_io_t *io);
void ssh_conn_ref(ssh_conn_t *c);
void ssh_conn_unref(ssh_conn_t *c);        /* last ref: closes io, frees */
void ssh_conn_fail(ssh_conn_t *c, const char *fmt, ...) CZ_PRINTF(2, 3);
int  ssh_tp_handshake(ssh_conn_t *c);      /* version exchange + first key exchange */
/* Next higher-layer message: returns its number (c->in / c->in_len),
 * -CZ_ETIMEDOUT if nothing arrived within timeout_ms, <0 on error. Key
 * re-exchanges, IGNORE, DEBUG, UNIMPLEMENTED, EXT_INFO are handled inside. */
int  ssh_tp_recv(ssh_conn_t *c, int timeout_ms);
/* Packet construction: begin acquires the transmit lock (application
 * messages also wait for a running key exchange); end sends and releases. */
ssh_buf_t *ssh_tx_begin(ssh_conn_t *c, u8 type);       /* control messages */
ssh_buf_t *ssh_tx_begin_data(ssh_conn_t *c, u8 type);  /* bulk data: waits for kex */
int  ssh_tx_end(ssh_conn_t *c);
/* Mark dead, wait for an in-flight write, close the stream (reader thread). */
void ssh_conn_shutdown(ssh_conn_t *c);
int  ssh_send_disconnect(ssh_conn_t *c, u32 reason, const char *msg);
int  ssh_send_unimplemented(ssh_conn_t *c, u32 seq);
int  ssh_tp_rekey(ssh_conn_t *c);          /* initiate a key re-exchange */

/* ---- channels (chan.c) --------------------------------------------------------- */
struct ssh_chan {
    cz_tty_t    tty;           /* tty.priv = this */
    ssh_conn_t *c;
    u32  lid, rid;
    u32  lwin, lmaxpkt;        /* what the peer may still send us */
    u32  rwin, rmaxpkt;        /* what we may still send */
    u8  *ring;
    u32  rcap, rhead, rlen, consumed;
    bool confirmed, open_failed;
    bool eof_rx, close_rx, eof_tx, close_tx;
    bool pty, onlcr, last_cr;
    char term[32];
    int  cols, rows;
    int  exit_status;          /* -1 unknown */
    char *cmd;                 /* server: exec command */
    bool busy;                 /* a session thread / user still references it */
    int  pins;                 /* messages being handled: a send may block meanwhile, so it must not be freed */
    int  req_state;            /* client: 0 idle, 1 pending, 2 success, 3 failure */
    bool sftp;                 /* server: "sftp" subsystem instead of shell/exec */
    bool raw_stderr;           /* extended data goes to the same tty */
    char errtext[400];         /* else its start is kept here */
    bool eof_is_close;         /* client: peer EOF ends tty reads (server: only CLOSE) */
    bool strip_cr;             /* server exec without pty: "\r\n" -> "\n" */
    bool held_cr;              /* strip_cr: last byte written was a held '\r' */
};
ssh_chan_t *ssh_chan_new(ssh_conn_t *c);
void ssh_chan_free(ssh_chan_t *ch);
ssh_chan_t *ssh_chan_find(ssh_conn_t *c, u32 lid);
/* Handle channel / global messages common to client and server.  Returns 1
 * if consumed, 0 if not a channel message, <0 on protocol error. */
int  ssh_chan_dispatch(ssh_conn_t *c, int type);
int  ssh_chan_send_eof(ssh_chan_t *ch);
int  ssh_chan_send_close(ssh_chan_t *ch);
int  ssh_chan_send_request(ssh_chan_t *ch, const char *type, bool want_reply,
                           const ssh_buf_t *extra);
int  ssh_chan_write(ssh_chan_t *ch, const void *data, size_t n);
void ssh_chan_flush(ssh_chan_t *ch);         /* emit a held '\r' (strip_cr) */
int  ssh_chan_read(ssh_chan_t *ch, void *buf, size_t n, int timeout_ms);
/* Free channels that are fully closed and not busy. */
void ssh_chan_reap(ssh_conn_t *c);
int  ssh_chan_reply(ssh_chan_t *ch, bool ok);   /* CHANNEL_SUCCESS / FAILURE */

/* ---- misc ------------------------------------------------------------------------ */
void ssh_set_error(const char *fmt, ...) CZ_PRINTF(1, 2);
char *ssh_path(char *out, size_t len, const char *name);   /* ssh_os_dir()/name */

/* ---- server core (server.c) ---------------------------------------------------------- */
typedef struct {
    const ssh_key_t *hostkey;
    const char *user;              /* required user name; NULL/"" = any */
    const char *password;          /* NULL/"" = password authentication off */
    const char *authorized_keys;   /* path; NULL = public key authentication off */
    /* Session bodies, run in their own thread; return the exit status. */
    int  (*shell)(cz_tty_t *tty, void *ctx);
    int  (*exec)(cz_tty_t *tty, const char *cmd, void *ctx);
    void *ctx;
    size_t session_stack;          /* 0 = default */
    int  idle_timeout_s;           /* 0 = never */
    int  login_grace_s;            /* 0 = 60 */
    int  max_auth_tries;           /* 0 = 6 */
    u64  rekey_limit;              /* 0 = default */
    bool strip_cr;                 /* sessions without pty: undo the shell's LF -> CR LF */
    /* The "sftp" subsystem: off when sftp_home is NULL.  Client paths are
     * sftp_root + path ("" = the real file system); relative ones start at
     * sftp_home. */
    const char *sftp_root;
    const char *sftp_home;
} ssh_server_cfg_t;
/* Serve one connection until it closes (blocks; run it in its own thread).
 * Takes ownership of io. */
int  ssh_server_conn(ssh_io_t *io, const ssh_server_cfg_t *cfg);
int  ssh_server_count(void);       /* connections being served */
void ssh_server_stop_all(void);    /* disconnect every connection */

/* ---- client core (client.c) ---------------------------------------------------------- */
/* Like cz_ssh_connect() but over an existing stream (takes ownership of io). */
int  ssh_client_start(ssh_io_t *io, const cz_ssh_client_opts_t *opts, cz_ssh_client_t **out);
extern u64 ssh_client_rekey_limit;   /* tests: force frequent re-keys (0 = default) */

/* ---- file transfer (sftp.c) ---------------------------------------------------------- */
/* SFTP v3 server on a channel's byte stream until the client closes it.
 * Returns the exit status. */
int ssh_sftp_serve(cz_tty_t *t, const char *root, const char *home);
/* The remote end of classic scp: `scp -t|-f [-r] [-p] [-d] PATH...`
 * (argv[0] = "scp").  Paths are relative to cwd, real paths root + path.
 * The channel's EOF must end reads (ssh_chan_t.eof_is_close). */
int ssh_scp_main(cz_tty_t *t, int argc, char **argv, const char *root, const char *cwd);
