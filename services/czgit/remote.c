#ifdef CZ_CZGIT
/* Git remotes over HTTPS and SSH, for GitHub and other servers of the smart protocol:
 * version 2 for fetching, version 0 for pushing (there is no newer one).
 * Everything that waits for the network runs here, in the caller's thread;
 * lib/czgit/remote.c does the work on the database. */
#include <cz/czgit.h>
#include <cz/crypto.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/ssh.h>
#include <cz/tls.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "remote.h"
#include <cz/czgit_net.h>

#define CREDENTIALS "/sd/system/git-credentials"
#define SSH_KEY     "/sd/system/ssh/id_ed25519"
#define GITHUB      "https://github.com"
/* docs.github.com, "GitHub's SSH key fingerprints"; also https://api.github.com/meta */
#define GITHUB_KEY  "SHA256:+DiY3wvvV6TuJJhbpZisF/zLDA0zPMSvHdkr4UvCOqU"
#define AGENT       "git/2-czgit"
#define PACK_MAX    (64u << 20)
#define REFS_MAX    20000
#define DEPTH       50
#define BLOB_LIMIT  "262145"        /* first size that is left out; czgit stores up to 256 KiB */
#define SSH_WAIT_MS 120000
#define USAGE       (-1)

typedef struct {
    u8 *data;
    size_t len, cap;
} buf_t;

static int put(buf_t *b, const void *data, size_t len)
{
    if (b->len + len > b->cap) {
        size_t cap = b->cap + b->cap / 2;
        if (cap < b->len + len + 1024)
            cap = b->len + len + 1024;
        u8 *more = realloc(b->data, cap);
        if (!more)
            return -CZ_ENOMEM;
        b->data = more;
        b->cap = cap;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    return 0;
}

/* pkt-line: four hex digits of the length, themselves included */
static int pkt(buf_t *b, const char *fmt, ...)
{
    char line[1000], head[5];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof line)
        return -CZ_EINVAL;
    snprintf(head, sizeof head, "%04x", n + 4);
    return put(b, head, 4) || put(b, line, (size_t)n) ? -CZ_ENOMEM : 0;
}

enum { FLUSH = -1, DELIM = -2 };

typedef struct session session_t;
typedef int (*pkt_fn)(session_t *s, char *line, int len);      /* len FLUSH, DELIM; line is NUL-terminated */

typedef struct {
    char *buf;                      /* 65536 */
    u32 have;
    pkt_fn fn;
} reader_t;

struct session {
    cz_tty_t *tty;
    char base[256];                 /* the repository, after redirects */
    cz_ssh_client_t *ssh;           /* the running command of an SSH address */
    bool ended;                     /* a flush packet came: over SSH, the end of an answer */
    char error[200];
    char caps[1000];
    reader_t in, inner;             /* inner: the report inside the side band */
    czgit_ref_t *refs;
    int nrefs, cap;
    char head[200];                 /* the server's default branch, refs/heads/... */
    bool v2, sideband, flushed, done, unpacked, accepted;
    int section;
    u8 *pack;                       /* received */
    size_t pack_len, pack_cap;
    char ref[200];                  /* pushed */
    u64 shown;
    char remote_line[200];
};

static int fail(session_t *s, const char *fmt, ...)
{
    if (!*s->error) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(s->error, sizeof s->error, fmt, ap);
        va_end(ap);
    }
    return -CZ_EPROTO;
}

/* Text of a server goes to a terminal: no control characters */
static void clean(char *s)
{
    for (; *s; s++)
        if ((u8)*s < 32 || *s == 127) *s = ' ';
}

static int feed(session_t *s, reader_t *r, const u8 *data, size_t len)
{
    while (len) {
        u32 want = 4;
        if (r->have >= 4) {
            char head[5];
            memcpy(head, r->buf, 4);
            head[4] = 0;
            want = (u32)strtoul(head, NULL, 16);
        }
        size_t n = want - r->have;
        if (n > len) n = len;
        memcpy(r->buf + r->have, data, n);
        r->have += (u32)n;
        data += n;
        len -= n;
        if (r->have < 4)
            continue;
        if (r->have == 4) {
            r->buf[4] = 0;
            if (strspn(r->buf, "0123456789abcdefABCDEF") != 4)
                return fail(s, "This is not a Git server");
            want = (u32)strtoul(r->buf, NULL, 16);
            if (want > 65520 || want == 3)
                return fail(s, "Damaged answer from the server");
            if (want > 4)
                continue;
        }
        if (r->have == want || want <= 4) {
            int size = want == 1 ? DELIM : want < 4 ? FLUSH : (int)want - 4;
            r->have = 0;
            r->buf[want < 4 ? 4 : want] = 0;
            if (r == &s->in && size == FLUSH) s->ended = true;
            int rc = r->fn(s, r->buf + 4, size);
            if (rc < 0)
                return rc;
        }
    }
    return 0;
}

/* ---- credentials ------------------------------------------------------------------- */
/* The format of `git credential-store`: https://user:token@host[:port] */
static void origin_of(const char *url, char *origin, size_t size)
{
    const char *host = strstr(url, "://");
    size_t n = host ? (size_t)(host + 3 - url) + strcspn(host + 3, "/") : 0;
    snprintf(origin, size, "%.*s", (int)n, url);
}

static void unescape(char *s)
{
    char *d = s;
    for (; *s; s++) {
        unsigned c;
        char hex[3] = { s[0] == '%' ? s[1] : 0, s[0] == '%' && s[1] ? s[2] : 0, 0 };
        if (strlen(hex) == 2 && strspn(hex, "0123456789abcdefABCDEF") == 2) {
            c = (unsigned)strtoul(hex, NULL, 16);
            *d++ = (char)c;
            s += 2;
        } else
            *d++ = *s;
    }
    *d = 0;
}

static void escape(char *d, size_t size, const char *s)
{
    size_t n = 0;
    for (; *s && n + 4 < size; s++) {
        bool plain = (*s >= '0' && *s <= '9') || ((*s | 32) >= 'a' && (*s | 32) <= 'z') || strchr("-_.~", *s);
        n += (size_t)snprintf(d + n, size - n, plain ? "%c" : "%%%02X", (u8)*s);
    }
    d[n] = 0;
}

/* Splits a line in place; false = not an entry. */
static bool entry(char *line, char **origin_end, char **user, char **token, char **host)
{
    char *p = strstr(line, "://"), *at = strrchr(line, '@');
    if (!p || !at || at < p)
        return false;
    *origin_end = p + 3;
    *user = p + 3;
    *host = at + 1;
    *at = 0;
    *token = strchr(*user, ':');
    if (!*token)
        return false;
    *(*token)++ = 0;
    return true;
}

typedef int (*entry_fn)(void *arg, const char *origin, const char *user, const char *token, const char *line);

static void entries(entry_fn fn, void *arg)
{
    char *data = NULL;
    size_t len;
    if (cz_read_file(CREDENTIALS, &data, &len))
        return;
    for (char *p = data, *next; p && *p; p = next) {
        next = strchr(p, '\n');
        if (next) *next++ = 0;
        p[strcspn(p, "\r")] = 0;
        char copy[600], origin[300], *scheme, *user, *token, *host;
        if (strlcpy(copy, p, sizeof copy) >= sizeof copy || !entry(copy, &scheme, &user, &token, &host))
            continue;
        snprintf(origin, sizeof origin, "%.*s%.200s", (int)(scheme - copy), copy, host);
        origin[strcspn(origin + (scheme - copy), "/") + (size_t)(scheme - copy)] = 0;
        unescape(user);
        unescape(token);
        int stop = fn(arg, origin, user, token, p);
        cz_secure_zero(copy, sizeof copy);
        if (stop) break;
    }
    cz_secure_zero(data, len);
    free(data);
}

static char refused_by[300];

const char *czgit_net_refused(void) { return refused_by; }

typedef struct { char origin[300], header[800]; } lookup_t;

static int match(void *arg, const char *origin, const char *user, const char *token, const char *line)
{
    (void)line;
    lookup_t *l = arg;
    if (strcasecmp(origin, l->origin))
        return 0;
    char plain[540], code[740];
    int n = snprintf(plain, sizeof plain, "%s:%s", user, token);
    if (n > 0 && n < (int)sizeof plain) {
        size_t m = cz_base64_encode(code, sizeof code, plain, (size_t)n);
        if (m) snprintf(l->header, sizeof l->header, "Authorization: Basic %s\r\n", code);
    }
    cz_secure_zero(plain, sizeof plain);
    cz_secure_zero(code, sizeof code);
    return 1;
}

typedef struct { buf_t out; char origin[300]; bool found; } rewrite_t;

static int keep_other(void *arg, const char *origin, const char *user, const char *token, const char *line)
{
    (void)user; (void)token;
    rewrite_t *r = arg;
    if (!strcasecmp(origin, r->origin))
        r->found = true;
    else {
        put(&r->out, line, strlen(line));
        put(&r->out, "\n", 1);
    }
    return 0;
}

static int host_origin(const char *host, char *origin, size_t size)
{
    char url[300];
    snprintf(url, sizeof url, "%s%.200s/", strstr(host, "://") ? "" : "https://", host);
    if ((strncmp(url, "https://", 8) && strncmp(url, "http://", 7)) || strpbrk(host, "@ \t\\?#%"))
        return -1;
    origin_of(url, origin, size);
    return strlen(origin) > 8 ? 0 : -1;
}

int czgit_auth_set(const char *host, const char *user, const char *token)
{
    rewrite_t r = { 0 };
    if (host_origin(host, r.origin, sizeof r.origin))
        return -CZ_EINVAL;
    entries(keep_other, &r);
    int rc = 0;
    if (!*user) user = "x-access-token";
    if (token) {
        char u[200], t[500], line[1000];
        if (strlen(token) > 160 || strlen(user) > 60 || strpbrk(token, "\r\n") || strchr(user, ':'))
            rc = -CZ_EINVAL;
        escape(u, sizeof u, user);
        escape(t, sizeof t, token);
        const char *rest = strstr(r.origin, "://") + 3;
        int n = snprintf(line, sizeof line, "%.*s%s:%s@%s\n", (int)(rest - r.origin), r.origin, u, t, rest);
        if (!rc) rc = put(&r.out, line, (size_t)n);
        cz_secure_zero(t, sizeof t);
        cz_secure_zero(line, sizeof line);
    } else if (!r.found)
        rc = -CZ_ENOENT;
    if (!rc)
        rc = cz_publish_file(CREDENTIALS, r.out.data ? r.out.data : (u8 *)"", r.out.len, false, NULL);
    if (r.out.data)
        cz_secure_zero(r.out.data, r.out.len);
    free(r.out.data);
    return rc;
}

static int print_entry(void *arg, const char *origin, const char *user, const char *token, const char *line)
{
    (void)token; (void)line;
    cz_tty_printf(arg, "%s %s\n", origin, user);
    return 0;
}

/* The key of the ssh command, made when there is none */
static int auth_ssh(cz_tty_t *tty)
{
    char line[200];
    int rc = cz_ssh_pubkey(NULL, line, sizeof line);
    if (rc == -CZ_ENOENT)
        rc = cz_ssh_keygen(NULL, false, line, sizeof line);
    if (rc) {
        cz_tty_puts(tty, "Cannot use the key " SSH_KEY "\n");
        return 1;
    }
    cz_tty_printf(tty, "%s\n\nThis is the public key of this device, also in\n" SSH_KEY ".pub\n"
                       "Add it on github.com: Settings > SSH and GPG keys (all repositories), or in one\n"
                       "repository: Settings > Deploy keys, with write access for a push.\n", line);
    return 0;
}

static bool have_key(void)
{
    char line[200];
    return !cz_ssh_pubkey(NULL, line, sizeof line);
}

static int count_entry(void *arg, const char *origin, const char *user, const char *token, const char *line)
{
    (void)origin; (void)user; (void)token; (void)line;
    ++*(int *)arg;
    return 0;
}

static int auth_help(cz_tty_t *tty)
{
    cz_tty_puts(tty,
        "Reading public repositories needs no login. For a push or a\n"
        "private repository, use one of these:\n\n"
        "SSH key (nothing secret to type)\n"
        "  1. git auth --ssh   makes the key and shows its public line\n"
        "  2. Add that line on GitHub: github.com/settings/ssh/new,\n"
        "     or for one repository: Settings > Deploy keys\n"
        "     (with write access for a push)\n"
        "  The line is also in " SSH_KEY ".pub\n\n"
        "Token\n"
        "  git auth github.com           asks for it and saves it\n"
        "  git auth --remove github.com  deletes it\n\n"
        "git auth lists what is set up.\n");
    return 0;
}

static int auth(cz_tty_t *tty, const char *cwd, int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[2], "--ssh"))
        return auth_ssh(tty);
    if (argc == 3 && (!strcmp(argv[2], "help") || !strcmp(argv[2], "--help") || !strcmp(argv[2], "-h")))
        return auth_help(tty);
    if (argc == 2) {
        int found = 0;
        entries(count_entry, &found);
        if (!found && !have_key())
            return auth_help(tty);
        entries(print_entry, tty);
        if (have_key()) cz_tty_puts(tty, "SSH key " SSH_KEY " (git auth --ssh shows it)\n");
        return 0;
    }
    if (argc == 4 && !strcmp(argv[2], "--remove")) {
        int rc = czgit_auth_set(argv[3], "", NULL);
        cz_tty_puts(tty, rc == -CZ_ENOENT ? "No token for this host\n" : rc ? "Cannot change " CREDENTIALS "\n" : "Removed\n");
        return rc != 0;
    }
    char origin[300], token[200], prompt[340];
    if (argc > 4 || argv[2][0] == '-')
        return USAGE;
    if (host_origin(argv[2], origin, sizeof origin)) {
        cz_tty_puts(tty, "Give a host such as github.com\n");
        return 1;
    }
    /* never an argument: the shell keeps a history */
    snprintf(prompt, sizeof prompt, "Token for %s: ", origin);
    int n = cz_tty_readline_ex(tty, prompt, token, sizeof token, CZ_RL_NOECHO | CZ_RL_NOHISTORY | CZ_RL_NOCOMPLETE);
    cz_tty_puts(tty, "\n");
    int rc = n > 0 ? czgit_auth_set(argv[2], argc == 4 ? argv[3] : "", token) : -CZ_ECANCELED;
    cz_secure_zero(token, sizeof token);
    cz_tty_puts(tty, n <= 0 ? "Nothing saved\n" : rc ? "Cannot save the token\n" : "Saved in " CREDENTIALS "\n");
    return rc != 0;
}

/* ---- HTTP ------------------------------------------------------------------------------ */
typedef struct {
    session_t *s;
    const u8 *part[2];
    size_t len[2], pos;
} upload_t;

static ssize_t upload(void *arg, void *buf, size_t n)
{
    upload_t *u = arg;
    size_t at = u->pos;
    int i = at >= u->len[0];
    if (i) at -= u->len[0];
    if (at >= u->len[i])
        return 0;
    if (n > u->len[i] - at) n = u->len[i] - at;
    memcpy(buf, u->part[i] + at, n);
    u->pos += n;
    return (ssize_t)n;
}

static int upload_again(void *arg)
{
    ((upload_t *)arg)->pos = 0;
    return 0;
}

static int progress(session_t *s, const char *what, u64 done)
{
    if (cz_shell_interrupted(s->tty))
        return -CZ_ECANCELED;
    if (done >= s->shown + 65536 && cz_shell_is_terminal(s->tty)) {
        s->shown = done;
        cz_tty_printf(s->tty, "\r%s %u KiB", what, (unsigned)(done >> 10));
    }
    return 0;
}

static int sent(void *arg, u64 done, i64 total)
{
    (void)total;
    return progress(((upload_t *)arg)->s, "Sending", done);
}

static int received(void *arg, const void *data, size_t len)
{
    session_t *s = arg;
    if (cz_shell_interrupted(s->tty))
        return -CZ_ECANCELED;
    return feed(s, &s->in, data, len);
}

static void end_progress(session_t *s)
{
    if (s->shown) cz_tty_puts(s->tty, "\n");
    s->shown = 0;
}

/* ---- SSH ------------------------------------------------------------------------------- */
typedef struct { session_t *s; const char *host; bool refused; } hostkey_t;

static bool new_host(void *arg, const char *fp)
{
    hostkey_t *h = arg;
    cz_tty_t *tty = h->s->tty;
    if (!strcasecmp(h->host, "github.com") || !strcasecmp(h->host, "ssh.github.com")) {
        if (!strcmp(fp, GITHUB_KEY)) return true;
        fail(h->s, "This is not GitHub: its key is %s", fp);
        return false;
    }
    char answer[8];
    if (cz_shell_is_terminal(tty)) {
        cz_tty_printf(tty, "New server %s, key %s\n", h->host, fp);
        if (cz_tty_readline_ex(tty, "Is this the right key (yes/no)? ", answer, sizeof answer,
                               CZ_RL_NOHISTORY | CZ_RL_NOCOMPLETE) >= 0 && !strcmp(answer, "yes"))
            return true;
        fail(h->s, "The key of the server was not accepted");
    } else
        fail(h->s, "New server: run git ls-remote with its address in the Terminal once, to check its key");
    return false;
}

static void ssh_end(session_t *s)
{
    if (s->ssh) cz_ssh_client_close(s->ssh);
    s->ssh = NULL;
}

static int ssh_begin(session_t *s, const char *service)
{
    czgit_ssh_t to;
    char command[300];
    if (czgit_ssh_parts(s->base, &to))
        return fail(s, CZGIT_URL_HELP);
    ssh_end(s);
    snprintf(command, sizeof command, "%s '%s'", service, to.path);
    hostkey_t h = { .s = s, .host = to.host };
    cz_ssh_client_opts_t o = { .host = to.host, .port = to.port, .user = to.user, .command = command, .split_stderr = true,
                               .env = !strcmp(service, "git-upload-pack") ? "GIT_PROTOCOL=version=2" : NULL,
                               .confirm_hostkey = new_host, .ctx = &h };
    if (!cz_ssh_connect(&o, &s->ssh))
        return 0;
    s->ssh = NULL;
    const char *why = cz_ssh_last_error();
    if (strstr(why, "permission denied")) {
        snprintf(refused_by, sizeof refused_by, "ssh://%s", to.host);
        return fail(s, "%.80s does not know the key of this device. Add it there: git auth --ssh shows it", to.host);
    }
    return fail(s, "%.60s: %.120s", to.host, why);
}

/* The command says why on stderr, e.g. "ERROR: Repository not found." */
static int ssh_failed(session_t *s)
{
    char text[400];
    cz_ssh_client_wait(s->ssh, 2000);
    strlcpy(text, cz_ssh_client_stderr(s->ssh), sizeof text);
    clean(text);
    char *p = text + strspn(text, " ");
    for (size_t n = strlen(p); n && p[n - 1] == ' '; ) p[--n] = 0;
    return *p ? fail(s, "The server says: %.170s", p) : fail(s, "The server closed the connection");
}

static int ssh_send(session_t *s, const u8 *data, size_t len, bool show)
{
    int idle = 0;
    for (size_t at = 0; at < len; ) {
        int n = cz_ssh_client_write_some(s->ssh, data + at, CZ_MIN(len - at, (size_t)16384), 250);
        if (n < 0)
            return ssh_failed(s);
        at += (size_t)n;
        idle = n ? 0 : idle + 1;
        if (idle > SSH_WAIT_MS / 250)
            return fail(s, "The server does not answer");
        if (progress(s, "Sending", show ? at : 0))
            return fail(s, "Interrupted");
    }
    return 0;
}

/* One exchange over the same connection: the answer ends with a flush packet. */
static int ssh_request(session_t *s, const char *service, const buf_t *body, const u8 *more, size_t more_len)
{
    int rc = 0;
    if (!body)
        rc = ssh_begin(s, service);
    else {
        rc = ssh_send(s, body->data, body->len, false);
        if (!rc && more_len) rc = ssh_send(s, more, more_len, true);
        if (!rc && !strcmp(service, "git-receive-pack")) cz_ssh_client_send_eof(s->ssh);
        end_progress(s);
    }
    u8 *buf = rc ? NULL : malloc(32768);
    if (!rc && !buf)
        rc = fail(s, "Out of memory");
    cz_tty_t *remote = rc ? NULL : cz_ssh_client_tty(s->ssh);
    s->ended = false;
    for (int idle = 0; !rc && !s->ended; ) {
        ssize_t n = remote->read(remote, buf, 32768, 250);
        if (n < 0)
            rc = ssh_failed(s);
        else if (cz_shell_interrupted(s->tty))
            rc = fail(s, "Interrupted");
        else if (n) {
            idle = 0;
            rc = feed(s, &s->in, buf, (size_t)n);
            if (rc && !*s->error) rc = fail(s, "Interrupted");
        } else if (++idle > SSH_WAIT_MS / 250)
            rc = fail(s, "The server does not answer");
    }
    free(buf);
    end_progress(s);
    return rc ? -1 : 0;
}

/* GET BASE/info/refs?service=SERVICE, or POST BASE/SERVICE; or the same over SSH */
static int request(session_t *s, const char *service, const buf_t *body, const u8 *more, size_t more_len, pkt_fn fn)
{
    s->in.have = 0;
    s->in.fn = fn;
    s->flushed = false;
    if (strncmp(s->base, "https://", 8) && strncmp(s->base, "http://", 7))
        return ssh_request(s, service, body, more, more_len);
    bool push = !strcmp(service, "git-receive-pack");
    char url[320], headers[1100], type[80];
    lookup_t *l = calloc(1, sizeof *l);
    if (!l)
        return fail(s, "Out of memory");
    snprintf(url, sizeof url, body ? "%s/%s" : "%s/info/refs?service=%s", s->base, service);
    snprintf(type, sizeof type, "application/x-%s-request", service);
    origin_of(s->base, l->origin, sizeof l->origin);
    entries(match, l);
    snprintf(headers, sizeof headers, "User-Agent: " AGENT "\r\n%s%s%s%s", push ? "" : "Git-Protocol: version=2\r\n",
             body ? "Accept: application/x-" : "Accept: */*", body ? service : "", body ? "-result\r\n" : "\r\n");
    strlcat(headers, l->header, sizeof headers);
    bool known = *l->header;
    cz_http_req_t req = { .timeout_ms = 60000, .headers = headers, .on_data = received, .arg = s };
    upload_t up = { .s = s };
    cz_http_opts_t opts = { 0 };
    if (body) {
        up.part[0] = body->data;
        up.len[0] = body->len;
        up.part[1] = more;
        up.len[1] = more_len;
        opts = (cz_http_opts_t){ .body_type = type, .body_read = upload, .body_rewind = upload_again, .body_arg = &up,
                                 .body_size = (i64)(body->len + more_len), .on_sent = more_len ? sent : NULL };
    }
    i64 rc = cz_http_request(url, &req, &opts);
    cz_secure_zero(l, sizeof *l);
    cz_secure_zero(headers, sizeof headers);
    free(l);
    end_progress(s);
    char origin[300];
    origin_of(s->base, origin, sizeof origin);
    if (rc < 0 && !*s->error) {
        int st = req.status;
        if (!body && !known && (st == 401 || st == 403 || st == 404) && !strcasecmp(origin, GITHUB) && have_key()) {
            /* no token, but the key of this device may do */
            char path[256];
            strlcpy(path, s->base + strlen(GITHUB) + 1, sizeof path);
            snprintf(s->base, sizeof s->base, "git@github.com:%.230s", path);
            cz_tty_puts(s->tty, "Using SSH\n");
            rc = request(s, service, body, more, more_len, fn);
            if (*refused_by) strcpy(refused_by, GITHUB);        /* a token helps as well */
            return (int)rc;
        }
        if (st == 401 || st == 403 || st == 404)
            strlcpy(refused_by, origin, sizeof refused_by);
        if (rc == -CZ_ECANCELED)
            fail(s, "Interrupted");
        else if (rc == -CZ_ENOMEM)
            fail(s, "Out of memory");
        else if (st == 401 || st == 403)
            fail(s, known ? "The server refused the token of %s (HTTP %d). Check its scope" : "%s wants a token or a key: git auth HOST, or git auth --ssh (HTTP %d)",
                 origin, st);
        else if (st == 404)
            fail(s, known ? "No such repository, or the token does not include it" :
                 "No such repository. A private one needs git auth HOST, or git auth --ssh");
        else
            fail(s, "%.60s: %.100s", origin, *cz_http_last_error() ? cz_http_last_error() : strerror((int)rc));
    }
    if (rc < 0)
        return -1;
    if (s->in.have)
        return fail(s, "The answer of the server ends early");
    if (!body) {
        /* a renamed repository: go on at the new place */
        char *q = strstr(req.final_url, "/info/refs?service=");
        if (q && (size_t)(q - req.final_url) < sizeof s->base) {
            if (!strncmp(s->base, "https://", 8) && strncmp(req.final_url, "https://", 8))
                return fail(s, "The server redirects to an insecure address");
            snprintf(s->base, sizeof s->base, "%.*s", (int)(q - req.final_url), req.final_url);
        }
    }
    return 0;
}

static int session_open(session_t *s, cz_tty_t *tty, const char *url)
{
    memset(s, 0, sizeof *s);
    s->tty = tty;
    strlcpy(s->base, url, sizeof s->base);
    s->in.buf = malloc(65536);
    s->inner.buf = malloc(65536);
    return s->in.buf && s->inner.buf ? 0 : fail(s, "Out of memory");
}

static void session_close(session_t *s)
{
    ssh_end(s);
    free(s->in.buf);
    free(s->inner.buf);
    free(s->refs);
    free(s->pack);
}

/* ---- refs ------------------------------------------------------------------------------------ */
static bool cap(const char *caps, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = caps; (p = strstr(p, name)); p += n)
        if ((p == caps || p[-1] == ' ') && (!p[n] || p[n] == ' ' || p[n] == '='))
            return true;
    return false;
}

static int add_ref(session_t *s, const char *oid, const char *name, const char *peeled)
{
    if (strspn(oid, "0123456789abcdef") < 40 || (oid[40] && oid[40] != ' '))
        return fail(s, "The repository does not use SHA-1; this is not supported");
    if (strlen(name) >= sizeof s->refs->name)
        return 0;
    if (s->nrefs == s->cap) {
        if (s->nrefs >= REFS_MAX)
            return fail(s, "Too many branches and tags on the server");
        int want = s->cap ? 2 * s->cap : 64;
        czgit_ref_t *more = realloc(s->refs, (size_t)want * sizeof *more);
        if (!more)
            return fail(s, "Out of memory");
        s->refs = more;
        s->cap = want;
    }
    czgit_ref_t *r = &s->refs[s->nrefs++];
    memset(r, 0, sizeof *r);
    strcpy(r->name, name);
    memcpy(r->oid, oid, 40);
    if (peeled && strspn(peeled, "0123456789abcdef") >= 40)
        memcpy(r->peeled, peeled, 40);
    return 0;
}

static int on_error(session_t *s, char *line)
{
    clean(line);
    return fail(s, "Server: %.150s", line);
}

static int on_v2_caps(session_t *s, char *line, int len)
{
    if (len < 0)
        return 0;
    line[strcspn(line, "\n")] = 0;
    if (!strncmp(line, "ERR ", 4))
        return on_error(s, line + 4);
    if (!strcmp(line, "version 2"))
        s->v2 = true;
    else if (s->v2 && strlen(s->caps) + strlen(line) + 2 < sizeof s->caps) {
        if (*s->caps) strcat(s->caps, "\n");
        strcat(s->caps, line);
    }
    return 0;
}

static int on_ls_refs(session_t *s, char *line, int len)
{
    if (len < 0)
        return 0;
    line[strcspn(line, "\n")] = 0;
    if (!strncmp(line, "ERR ", 4))
        return on_error(s, line + 4);
    char *name = strchr(line, ' ');
    if (!name)
        return fail(s, "Damaged list of branches");
    *name++ = 0;
    char *attr = strchr(name, ' '), *peeled = NULL;
    if (attr) {
        *attr++ = 0;
        char *head = strstr(attr, "symref-target:");
        if (head && !strcmp(name, "HEAD"))
            snprintf(s->head, sizeof s->head, "%.*s", (int)strcspn(head + 14, " "), head + 14);
        peeled = strstr(attr, "peeled:");
        if (peeled) peeled += 7;
    }
    return !strcmp(line, "unborn") || !strcmp(name, "HEAD") ? 0 : add_ref(s, line, name, peeled);
}

static const char *line_of(const char *caps, const char *key)
{
    size_t n = strlen(key);
    for (const char *p = caps; p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL)
        if (!strncmp(p, key, n) && (p[n] == '=' || p[n] == '\n' || !p[n]))
            return p + n;
    return NULL;
}

static bool option(const session_t *s, const char *command, const char *name)
{
    const char *p = line_of(s->caps, command);
    size_t n = strlen(name), len = p ? strcspn(p, "\n") : 0;
    for (size_t i = 1; i < len; i += strcspn(p + i, " \n") + 1)
        if (!strncmp(p + i, name, n) && (p[i + n] == ' ' || p[i + n] == '\n' || !p[i + n]))
            return true;
    return false;
}

static int begin(session_t *s, buf_t *b, const char *command)
{
    if (pkt(b, "command=%s\n", command) || pkt(b, "agent=" AGENT "\n") ||
        (line_of(s->caps, "object-format") && pkt(b, "object-format=sha1\n")) || put(b, "0001", 4))
        return fail(s, "Out of memory");
    return 0;
}

static int list_refs(session_t *s)
{
    buf_t b = { 0 };
    int rc = request(s, "git-upload-pack", NULL, NULL, 0, on_v2_caps);
    if (!rc && !s->v2)
        rc = fail(s, s->ssh ? "The server does not offer Git protocol 2 (sshd_config: AcceptEnv GIT_PROTOCOL)" :
                  "The server does not offer Git protocol 2");
    const char *format = line_of(s->caps, "object-format");
    if (!rc && format && strncmp(format, "=sha1", 5))
        rc = fail(s, "The repository does not use SHA-1; this is not supported");
    if (!rc)
        rc = begin(s, &b, "ls-refs");
    if (!rc && (pkt(&b, "peel\n") || pkt(&b, "symrefs\n") || pkt(&b, "ref-prefix HEAD\n") ||
                pkt(&b, "ref-prefix refs/heads/\n") || pkt(&b, "ref-prefix refs/tags/\n") || put(&b, "0000", 4)))
        rc = fail(s, "Out of memory");
    if (!rc)
        rc = request(s, "git-upload-pack", &b, NULL, 0, on_ls_refs);
    free(b.data);
    return rc;
}

static const czgit_ref_t *find_ref(const session_t *s, const char *prefix, const char *name)
{
    size_t n = strlen(prefix);
    for (int i = 0; i < s->nrefs; i++)
        if (!strncmp(s->refs[i].name, prefix, n) && !strcmp(s->refs[i].name + n, name))
            return &s->refs[i];
    return NULL;
}

/* ---- fetch ------------------------------------------------------------------------------------- */
static int on_fetch(session_t *s, char *line, int len)
{
    if (len < 0) {
        s->section = 0;
        if (len == FLUSH) s->flushed = true;
        return 0;
    }
    if (!s->section) {
        line[strcspn(line, "\n")] = 0;
        if (!strncmp(line, "ERR ", 4))
            return on_error(s, line + 4);
        s->section = !strcmp(line, "packfile") ? 2 : 1;     /* 1: shallow-info; the importer sees it by itself */
        return 0;
    }
    if (s->section == 1 || !len)
        return 0;
    if (line[0] == 3)
        return on_error(s, line + 1);
    if (line[0] != 1)
        return 0;
    size_t n = (size_t)len - 1;
    if (s->pack_len + n > PACK_MAX)
        return fail(s, "More than 64 MiB; try git clone --depth 1");
    if (s->pack_len + n > s->pack_cap) {
        size_t want = s->pack_cap + s->pack_cap / 2 + 65536;
        if (want > PACK_MAX) want = PACK_MAX;
        u8 *more = realloc(s->pack, want);
        if (!more)
            return fail(s, "Out of memory; try git clone --depth 1");
        s->pack = more;
        s->pack_cap = want;
    }
    memcpy(s->pack + s->pack_len, line + 1, n);
    s->pack_len += n;
    return progress(s, "Receiving", s->pack_len);
}

/* depth 0: all of the history */
static int fetch_pack(session_t *s, const czgit_ref_t *refs, int n, const char *have, const char *shallow, int depth)
{
    buf_t b = { 0 };
    int rc = begin(s, &b, "fetch");
    bool bad = rc || pkt(&b, "ofs-delta\n") || pkt(&b, "no-progress\n") || pkt(&b, "include-tag\n");
    if (!bad && option(s, "fetch", "filter"))
        bad = pkt(&b, "filter blob:limit=" BLOB_LIMIT "\n");
    for (const char *p = shallow; !bad && *p; p += 41)
        bad = pkt(&b, "shallow %.40s\n", p);
    if (!bad && depth && option(s, "fetch", "shallow"))
        bad = pkt(&b, "deepen %d\n", depth);
    for (int i = 0; !bad && i < n; i++)
        if (!strstr(have, refs[i].oid))
            bad = pkt(&b, "want %s\n", refs[i].oid);
    for (const char *p = have; !bad && *p; p += 41)
        bad = pkt(&b, "have %.40s\n", p);
    if (!rc && (bad || pkt(&b, "done\n") || put(&b, "0000", 4)))
        rc = fail(s, "Out of memory");
    s->section = 0;
    s->pack_len = 0;
    if (!rc)
        rc = request(s, "git-upload-pack", &b, NULL, 0, on_fetch);
    if (!rc && (!s->flushed || s->pack_len < 32))
        rc = fail(s, "The answer of the server ends early");
    free(b.data);
    return rc;
}

static int report(cz_tty_t *tty, const char *error)
{
    cz_tty_printf(tty, "czgit: %s\n", error);
    return 1;
}

static int run_job(czgit_job_t *job, czgit_reply_t *out, session_t *s)
{
    return czgit_job(job, out) ? fail(s, "%s", out->error) : 0;
}

/* Gets refs[0..n) and records them; the tags of the server follow. */
static int receive(session_t *s, czgit_job_t *job, czgit_reply_t *out, czgit_ref_t *refs, int n, int depth)
{
    bool need = false;
    for (int i = 0; i < n; i++)
        need |= !strstr(job->have, refs[i].oid);
    if (need && fetch_pack(s, refs, n, job->clone ? "" : job->have, job->clone ? "" : job->shallow, depth))
        return -1;
    int total = n;
    for (int i = 0; i < s->nrefs; i++)
        if (!strncmp(s->refs[i].name, "refs/tags/", 10))
            refs[total++] = s->refs[i];
    job->kind = CZGIT_JOB_IMPORT;
    job->refs = refs;
    job->nrefs = total;
    job->pack = need ? s->pack : NULL;
    job->pack_len = s->pack_len;
    if (need) cz_tty_puts(s->tty, "Storing...\n");
    int rc = run_job(job, out, s);
    if (!rc && job->note && *job->note) {
        for (char *p = job->note; *p; p++)
            if ((u8)*p < 32 && *p != '\n') *p = ' ';
        cz_tty_puts(s->tty, job->note);
    }
    free(s->pack);
    s->pack = NULL;
    s->pack_cap = 0;
    return rc;
}

static void repo_name(const char *url, char *name, size_t size)
{
    const char *p = strrchr(url, '/');
    p = p ? p + 1 : strrchr(url, ':') + 1;
    size_t len = strlen(p), n = 0;
    if (len > 4 && !strcmp(p + len - 4, ".git")) len -= 4;
    for (size_t i = 0; i < len && n + 1 < size; i++) {
        char c = p[i] >= 'A' && p[i] <= 'Z' ? (char)(p[i] + 32) : p[i];
        name[n++] = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ? c : '-';
    }
    while (n && name[n - 1] == '-') n--;
    name[n] = 0;
    if (*name == '-') *name = '_';
}

static int read_tip(const char *branch, const char *repo, const char *cwd, czgit_reply_t *out, czgit_tip_t *tip, char oid[65])
{
    czgit_request_t *q = calloc(1, sizeof *q);
    if (q) strcpy(q->repo, repo);
    int rc = q ? czgit_read(q, out) : -1;
    free(q);
    if (rc)
        return -1;
    size_t root = strlen(CZGIT_ROOT);
    const char *dir = cwd && !strncmp(cwd, CZGIT_ROOT, root) ? cwd + root : "";
    size_t n = strcspn(dir, "/");
    for (int i = 0; i < out->history.branches; i++) {
        const czgit_tip_t *t = &out->history.tips[i];
        if (branch ? !strcmp(t->name, branch) : n && strlen(t->tree) == n && !strncmp(t->tree, dir, n)) {
            *tip = *t;
            strcpy(oid, out->history.items[t->rev].oid);
            return 0;
        }
    }
    strcpy(out->error, branch ? "Unknown branch" : "Run inside a czgit worktree");
    return -1;
}

typedef struct {
    session_t s;
    czgit_job_t job;
    czgit_reply_t out;
    czgit_request_t q;
    czgit_tip_t tip;
    char oid[65];
} work_t;

static int finish(work_t *w, int rc)
{
    if (rc) report(w->s.tty, *w->s.error ? w->s.error : *w->out.error ? w->out.error : "Failed");
    czgit_job_free(&w->job);
    session_close(&w->s);
    free(w);
    return rc != 0;
}

/* For this command: the repository of the working directory */
static int open_repo(work_t *w, const char *cwd)
{
    char error[100];
    if (czgit_repo_pick(cwd, w->job.repo, error)) return fail(&w->s, "%s", error);
    strcpy(w->q.repo, w->job.repo);
    return 0;
}

static char cloned[CZGIT_REPO];
const char *czgit_net_cloned(void) { return cloned; }

static int clone(cz_tty_t *tty, const char *cwd, int argc, char **argv)
{
    const char *url = NULL, *name = NULL, *branch = NULL;
    int depth = DEPTH;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--full")) depth = 0;
        else if (!strcmp(argv[i], "--depth") && i + 1 < argc) {
            char *end;
            depth = (int)strtol(argv[++i], &end, 10);
            if (*end || depth < 1 || depth > 1000000) return USAGE;
        } else if (!strcmp(argv[i], "-b") && i + 1 < argc) branch = argv[++i];
        else if (argv[i][0] == '-') return USAGE;
        else if (!url) url = argv[i];
        else if (!name) name = argv[i];
        else return USAGE;
    }
    if (!url) return USAGE;
    work_t *w = calloc(1, sizeof *w);
    if (!w) return report(tty, "Out of memory");
    session_t *s = &w->s;
    czgit_job_t *job = &w->job;
    int rc = -1;
    if (session_open(s, tty, ""))
        return finish(w, -1);
    if (czgit_remote_url(url, job->url, sizeof job->url)) {
        fail(s, CZGIT_URL_HELP);
        return finish(w, -1);
    }
    char tree[48];
    if (name) {
        if (strlcpy(tree, name, sizeof tree) >= sizeof tree || !*tree ||
            tree[strspn(tree, "abcdefghijklmnopqrstuvwxyz0123456789_-")] || !strcmp(tree, CZGIT_LOCAL)) {
            fail(s, "Repository names use a-z, 0-9, _ and -");
            return finish(w, -1);
        }
    } else repo_name(job->url, tree, 40);
    if (!*tree || !strcmp(tree, CZGIT_LOCAL)) strcpy(tree, "repo");
    if (czgit_repo_exists(tree)) {
        fail(s, "Repository %s exists; give another name: git clone URL NAME", tree);
        return finish(w, -1);
    }
    strcpy(s->base, job->url);
    cz_tty_printf(tty, "Cloning %s\n", job->url);
    if (list_refs(s))
        return finish(w, -1);
    const czgit_ref_t *pick = branch ? find_ref(s, "refs/heads/", branch) : *s->head ? find_ref(s, "", s->head) : NULL;
    if (!pick && !branch) pick = find_ref(s, "refs/heads/", "main");
    if (!pick && !branch) pick = find_ref(s, "refs/heads/", "master");
    if (!pick) {
        fail(s, branch ? "No such branch on the server" :
             "The repository is empty. Use git init, commit, git remote add origin URL, git push");
        return finish(w, -1);
    }
    strcpy(w->q.repo, tree);
    strcpy(job->repo, tree);
    w->q.op = CZGIT_INIT;
    if (czgit_read(&w->q, &w->out)) return finish(w, -1);
    job->clone = true;
    snprintf(job->remote, sizeof job->remote, "%.40s", tree);
    strcpy(job->branch, tree);
    job->kind = CZGIT_JOB_STATE;
    czgit_ref_t *refs = NULL;
    if (!run_job(job, &w->out, s)) {
        refs = malloc((size_t)(s->nrefs + 1) * sizeof *refs);
        if (refs) {
            refs[0] = *pick;
            *job->branch = 0;
            rc = receive(s, job, &w->out, refs, 1, depth);
        }
    }
    free(refs);
    if (rc) {                           /* leave nothing half done */
        czgit_reply_t *gone = calloc(1, sizeof *gone);
        w->q.op = CZGIT_DESTROY;
        w->q.slot = 1;
        if (gone) czgit_read(&w->q, gone);
        free(gone);
    } else {
        rc = read_tip(job->branch, tree, NULL, &w->out, &w->tip, w->q.oid);
        w->q.op = CZGIT_ADD_TREE;
        strcpy(w->q.path, tree);
        strcpy(w->q.branch, job->branch);
        if (!rc) rc = czgit_read(&w->q, &w->out);
        if (rc) cz_tty_printf(tty, "Fetched %s, but there is no worktree yet: git --repo %s checkout %s\n", job->branch, tree,
                              job->branch);
        else cz_tty_printf(tty, "%d commits. " CZGIT_ROOT "%s is on %s\n", job->commits, tree, job->branch);
        int others = 0;
        for (int i = 0; i < s->nrefs; i++) others += !strncmp(s->refs[i].name, "refs/heads/", 11);
        if (--others > 0)
            cz_tty_printf(tty, "%d more branch%s on the server (git ls-remote): git fetch origin NAME, git branch NAME origin/NAME\n",
                          others, others > 1 ? "es" : "");
        strcpy(cloned, tree);
    }
    return finish(w, rc);
}

/* name: a branch of the server to fetch as well, or NULL.  Needs job->branch for the upstream. */
static int fetch(work_t *w, const char *name)
{
    session_t *s = &w->s;
    czgit_job_t *job = &w->job;
    job->kind = CZGIT_JOB_STATE;
    if (run_job(job, &w->out, s))
        return -1;
    strcpy(s->base, job->url);
    if (list_refs(s))
        return -1;
    czgit_ref_t *refs = malloc((size_t)(s->nrefs + 2) * sizeof *refs);
    if (!refs)
        return fail(s, "Out of memory");
    int n = 0, rc = 0;
    const czgit_ref_t *extra = name ? find_ref(s, "refs/heads/", name) : *job->ref ? find_ref(s, "", job->ref) : NULL;
    if (name && !extra)
        rc = fail(s, "No branch %.80s on the server", name);
    if (extra) refs[n++] = *extra;
    for (char *p = job->tracked, *end; !rc && *p; p = end + 1) {
        end = strchr(p, '\n');
        *end = 0;
        const czgit_ref_t *r = find_ref(s, "refs/heads/", p);
        if (!r) cz_tty_printf(s->tty, "%s/%s is gone from the server\n", job->remote, p);
        else if (!extra || strcmp(extra->name, r->name)) refs[n++] = *r;
    }
    if (!rc && !n) {
        const czgit_ref_t *r = *s->head ? find_ref(s, "", s->head) : NULL;
        if (!r) rc = fail(s, "The repository is empty");
        else refs[n++] = *r;
    }
    if (!rc)
        rc = receive(s, job, &w->out, refs, n, *job->have ? 0 : DEPTH);
    free(refs);
    return rc;
}

static int fetch_or_pull(cz_tty_t *tty, const char *cwd, int argc, char **argv)
{
    bool pull = !strcmp(argv[1], "pull");
    const char *remote = "", *name = NULL;
    bool only = false;
    for (int i = 2; i < argc; i++) {
        if (pull && !strcmp(argv[i], "--ff-only")) only = true;
        else if (argv[i][0] == '-' || name) return USAGE;
        else if (*remote) name = argv[i];
        else remote = argv[i];
    }
    work_t *w = calloc(1, sizeof *w);
    if (!w) return report(tty, "Out of memory");
    session_t *s = &w->s;
    czgit_job_t *job = &w->job;
    if (session_open(s, tty, "")) return finish(w, -1);
    if (strlcpy(job->remote, remote, sizeof job->remote) >= sizeof job->remote) return finish(w, fail(s, "Unknown remote"));
    if (open_repo(w, cwd)) return finish(w, -1);
    int rc = read_tip(NULL, job->repo, cwd, &w->out, &w->tip, w->oid);
    if (rc && pull) return finish(w, rc);
    if (!rc) strcpy(job->branch, w->tip.name);
    rc = fetch(w, name);
    if (rc || !pull) {
        if (!rc && !(job->note && *job->note)) cz_tty_puts(tty, "Already up to date\n");
        return finish(w, rc);
    }
    if (!name && !*job->ref) return finish(w, fail(s, "Branch %s has no upstream: git pull REMOTE BRANCH", w->tip.name));
    const char *from = name ? name : job->ref + strlen("refs/heads/");
    w->q.op = CZGIT_LOOKUP;
    char full[260];
    snprintf(full, sizeof full, "%s/%s", job->remote, from);
    if (strlen(full) > 64) {
        const czgit_ref_t *r = find_ref(s, "refs/heads/", from);
        snprintf(full, sizeof full, "%s", r ? r->oid : "");
    }
    strcpy(w->q.oid, full);
    rc = czgit_read(&w->q, &w->out);
    if (!rc) {
        strcpy(w->q.other, w->out.text);
        w->q.op = only ? CZGIT_FF : CZGIT_MERGE;
        strcpy(w->q.oid, w->oid);
        strcpy(w->q.branch, w->tip.name);
        strcpy(w->q.path, w->tip.tree);
        rc = czgit_read(&w->q, &w->out);
    }
    if (!rc && w->out.conflict && !w->out.ready)
        cz_tty_printf(tty, "Conflict: choose with git resolve, then git resolve --continue\n");
    if (!rc && *w->out.text) cz_tty_printf(tty, "%s\n", w->out.text);
    return finish(w, rc);
}

/* ---- push ----------------------------------------------------------------------------------------- */
static int on_advert(session_t *s, char *line, int len)
{
    if (len < 0 || !strncmp(line, "# service=", 10))
        return 0;
    if (!strncmp(line, "ERR ", 4))
        return on_error(s, line + 4);
    size_t n = strcspn(line, "\n");
    line[n] = 0;
    if (!s->done) {
        s->done = true;
        if (n + 1 < (size_t)len) {
            strlcpy(s->caps, line + n + 1, sizeof s->caps);
            s->caps[strcspn(s->caps, "\n")] = 0;
        }
    }
    char *name = strchr(line, ' ');
    if (!name)
        return fail(s, "Damaged list of branches");
    name++;
    const char *format = strstr(s->caps, "object-format=");
    if (format && strncmp(format + 14, "sha1", 4))
        return fail(s, "The repository does not use SHA-1; this is not supported");
    return !strcmp(name, "capabilities^{}") || *name == '.' ? 0 : add_ref(s, line, name, NULL);
}

static int on_status(session_t *s, char *line, int len)
{
    if (len < 0)
        return 0;
    line[strcspn(line, "\n")] = 0;
    clean(line);
    if (!strcmp(line, "unpack ok"))
        s->unpacked = true;
    else if (!strncmp(line, "unpack ", 7))
        return fail(s, "Server: %.150s", line + 7);
    else if (!strncmp(line, "ok ", 3) && !strcmp(line + 3, s->ref))
        s->accepted = true;
    else if (!strncmp(line, "ng ", 3))
        return fail(s, "Rejected: %.150s", line + 3);
    return 0;
}

static int on_push(session_t *s, char *line, int len)
{
    if (!s->sideband)
        return on_status(s, line, len);
    if (len < 1)
        return 0;
    if (line[0] == 3)
        return on_error(s, line + 1);
    if (line[0] == 1)
        return feed(s, &s->inner, (u8 *)line + 1, (size_t)len - 1);
    /* messages for people, in pieces; \r is for progress lines */
    for (char *p = line + 1; *p; p++) {
        size_t n = strlen(s->remote_line);
        if (*p == '\n') {
            clean(s->remote_line);
            if (n) cz_tty_printf(s->tty, "remote: %s\n", s->remote_line);
            *s->remote_line = 0;
        } else if (*p == '\r') *s->remote_line = 0;
        else if (n + 1 < sizeof s->remote_line) s->remote_line[n] = *p, s->remote_line[n + 1] = 0;
    }
    return 0;
}

static int push(cz_tty_t *tty, const char *cwd, int argc, char **argv)
{
    const char *remote = "", *spec = NULL;
    bool force = false, delete = false, track = false;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-u") || !strcmp(argv[i], "--set-upstream")) track = true;     /* without it: only when there is none */
        else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--force") || !strcmp(argv[i], "--force-with-lease")) force = true;
        else if (!strcmp(argv[i], "-d") || !strcmp(argv[i], "--delete")) delete = true;
        else if (argv[i][0] == '-' || spec) return USAGE;
        else if (*remote) spec = argv[i];
        else remote = argv[i];
    }
    if (delete && !spec) return USAGE;
    work_t *w = calloc(1, sizeof *w);
    if (!w) return report(tty, "Out of memory");
    session_t *s = &w->s;
    czgit_job_t *job = &w->job;
    char src[128] = "", dst[200] = "";
    if (session_open(s, tty, "") || open_repo(w, cwd)) return finish(w, -1);
    if (strlcpy(job->remote, remote, sizeof job->remote) >= sizeof job->remote) return finish(w, fail(s, "Unknown remote"));
    const char *colon = spec ? strchr(spec, ':') : NULL;
    if (spec && (snprintf(src, sizeof src, "%.*s", colon ? (int)(colon - spec) : (int)strlen(spec), spec) >= (int)sizeof src ||
                 (colon && strlcpy(dst, colon + 1, sizeof dst - 12) >= sizeof dst - 12)))
        return finish(w, fail(s, "Name too long"));
    if (spec && (!*src || (colon && !*dst))) { finish(w, 0); return USAGE; }
    bool here = !strcmp(src, "HEAD") || !*src, tag = !strncmp(src, "refs/tags/", 10);
    if (tag) memmove(src, src + 10, strlen(src + 10) + 1);
    if (!strncmp(src, "refs/heads/", 11)) memmove(src, src + 11, strlen(src + 11) + 1);
    if (!delete) {
        const char *name = cz_setting_get("git.name", ""), *mail = cz_setting_get("git.email", "");
        if (!*name || !*mail)
            return finish(w, fail(s, "Set your name first: git config user.name NAME; git config user.email MAIL"));
        snprintf(job->ident, sizeof job->ident, "%.90s <%.90s>", name, mail);
        if (!tag && read_tip(here ? NULL : src, job->repo, cwd, &w->out, &w->tip, w->oid)) {
            if (here) return finish(w, -1);
            tag = true;
        }
        if (!tag) strcpy(src, w->tip.name);
    }
    if (!tag && !delete) strcpy(job->branch, src);
    else if (!read_tip(NULL, job->repo, cwd, &w->out, &w->tip, w->oid)) strcpy(job->branch, w->tip.name);
    job->kind = CZGIT_JOB_STATE;
    if (run_job(job, &w->out, s)) return finish(w, -1);
    /* Several repositories may share the local store: "origin" may be another one than where this branch comes from. */
    if (!force && !*job->repo && !strcmp(remote, "origin") && *job->upstream && strcmp(job->upstream, "origin"))
        return finish(w, fail(s, "origin is another repository; this branch follows %s: git push %s ... (or --force)",
                              job->upstream, job->upstream));
    char ref[200];
    if (delete || *dst || tag || !*job->ref) {
        const char *to = *dst ? dst : src;
        snprintf(ref, sizeof ref, "%s%s", !strncmp(to, "refs/", 5) ? "" : tag ? "refs/tags/" : "refs/heads/", to);
    } else strcpy(ref, job->ref);
    if ((strncmp(ref, "refs/heads/", 11) && strncmp(ref, "refs/tags/", 10)) || strpbrk(ref, " ~^:?*[\\") || strstr(ref, ".."))
        return finish(w, fail(s, "Invalid name on the server"));
    strcpy(job->ref, ref);
    strcpy(job->branch, src);
    strcpy(s->ref, ref);
    strcpy(s->base, job->url);
    if (request(s, "git-receive-pack", NULL, NULL, 0, on_advert)) return finish(w, -1);
    if (!cap(s->caps, "report-status") || (delete && !cap(s->caps, "delete-refs")))
        return finish(w, fail(s, delete ? "The server does not allow this" : "This server cannot be used for a push"));
    job->kind = CZGIT_JOB_PACK;
    job->refs = s->refs;
    job->nrefs = s->nrefs;
    job->force = force;
    job->delete = delete;
    job->track = track;
    if (run_job(job, &w->out, s)) return finish(w, -1);
    bool same = !strcmp(job->old, job->new);
    int rc = 0;
    if (same) {
        cz_tty_puts(tty, "Everything up to date\n");
        s->accepted = true;
    } else {
        buf_t b = { 0 };
        char line[560];
        s->sideband = cap(s->caps, "side-band-64k");
        s->inner.fn = on_status;
        int n = snprintf(line + 4, sizeof line - 4, "%s %s %s%c report-status%s agent=" AGENT, job->old, job->new, ref, 0,
                         s->sideband ? " side-band-64k" : "");
        char head[5];
        snprintf(head, sizeof head, "%04x", n + 4);
        memcpy(line, head, 4);
        if (!delete) cz_tty_printf(tty, "Sending %d commits, %d objects, %u KiB\n", job->commits, job->objects,
                                   (unsigned)((job->out_len + 1023) >> 10));
        if (put(&b, line, (size_t)n + 4) || put(&b, "0000", 4)) rc = fail(s, "Out of memory");
        else rc = request(s, "git-receive-pack", &b, job->out, job->out_len, on_push);
        free(b.data);
        s->accepted &= s->unpacked;
        if (!rc && !s->accepted) rc = fail(s, "The server did not confirm the push");
    }
    /* On a lost connection nobody knows; the names then stay, a later fetch or push finds out. */
    bool refused = rc && (!strncmp(s->error, "Rejected", 8) || !strncmp(s->error, "Server", 6) || strstr(s->error, "HTTP 4"));
    if (s->accepted || refused) {
        job->kind = CZGIT_JOB_PUSHED;
        job->accepted = s->accepted;
        if (czgit_job(job, &w->out) && !rc) rc = fail(s, "Pushed, but: %s", w->out.error);
        else if (!rc && !same)
            cz_tty_printf(tty, delete ? "Deleted %s%s\n" : "%s -> %s\n", delete ? "" : src, strchr(ref + 5, '/') + 1);
    }
    return finish(w, rc);
}

static int ls_remote(cz_tty_t *tty, const char *cwd, int argc, char **argv)
{
    if (argc > 3 || (argc == 3 && argv[2][0] == '-')) return USAGE;
    work_t *w = calloc(1, sizeof *w);
    if (!w) return report(tty, "Out of memory");
    session_t *s = &w->s;
    int rc = session_open(s, tty, "");
    if (!rc && (argc < 3 || !strchr(argv[2], '/'))) {
        w->job.kind = CZGIT_JOB_STATE;
        if (argc == 3) snprintf(w->job.remote, sizeof w->job.remote, "%.47s", argv[2]);
        rc = open_repo(w, cwd);
        if (!rc && argc < 3 && !read_tip(NULL, w->job.repo, cwd, &w->out, &w->tip, w->oid)) strcpy(w->job.branch, w->tip.name);
        if (!rc) rc = run_job(&w->job, &w->out, s);
        strcpy(s->base, w->job.url);
    } else if (!rc && czgit_remote_url(argv[2], s->base, sizeof s->base))
        rc = fail(s, CZGIT_URL_HELP);
    if (!rc) rc = list_refs(s);
    for (int i = 0; !rc && i < s->nrefs; i++) {
        clean(s->refs[i].name);
        cz_tty_printf(tty, "%s %s%s\n", s->refs[i].oid, s->refs[i].name, !strcmp(s->refs[i].name, s->head) ? " (default)" : "");
    }
    return finish(w, rc);
}

static int config(cz_tty_t *tty, const char *cwd, int argc, char **argv)
{
    int i = 2;
    while (i < argc && (!strcmp(argv[i], "--global") || !strcmp(argv[i], "--get"))) i++;
    if (i >= argc || argc - i > 2) return USAGE;
    const char *key = !strcmp(argv[i], "user.name") ? "git.name" : !strcmp(argv[i], "user.email") ? "git.email" : NULL;
    if (!key) return USAGE;
    if (argc - i == 1) {
        cz_tty_printf(tty, "%s\n", cz_setting_get(key, ""));
        return 0;
    }
    if (!argv[i + 1][0] || strlen(argv[i + 1]) > 90 || strpbrk(argv[i + 1], "<>\r\n"))
        return report(tty, "Invalid value");
    return cz_setting_set(key, argv[i + 1]) ? report(tty, "Cannot save") : 0;
}

int czgit_net(cz_tty_t *tty, const char *cwd, int argc, char **argv)
{
    static const struct { const char *name; int (*fn)(cz_tty_t *, const char *, int, char **); } list[] = {
        { "clone", clone }, { "fetch", fetch_or_pull }, { "pull", fetch_or_pull }, { "push", push },
        { "ls-remote", ls_remote }, { "auth", auth }, { "config", config },
    };
    for (size_t i = 0; i < sizeof list / sizeof *list; i++)
        if (!strcmp(argv[1], list[i].name)) {
            *refused_by = 0;
            return list[i].fn(tty, cwd, argc, argv);
        }
    return CZGIT_NOT_NET;
}
#endif
