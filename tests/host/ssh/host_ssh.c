/* Host test client: cz_ssh_connect() over BSD sockets, stdin -> remote,
 * remote -> stdout.  Exit status = remote exit status (255 on error).
 *
 *   host_ssh [-p port] [-i key] [-P password] [-R rekey_bytes] [-c cols] [-v] user@host [command]
 * Files (known_hosts, id_ed25519) live in $CZSSH_DIR.  Without a command an
 * interactive shell with a pty is requested.                                */
#include "os_posix.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static cz_ssh_client_t *g_cl;
static bool g_done, g_using;     /* main is about to close it; the stdin thread is in a call that uses it */

static void stdin_main(void *arg)
{
    (void)arg;
    char buf[16384];
    while (!g_done) {
        host_unlock();
        ssize_t n = read(0, buf, sizeof(buf));
        host_lock();
        if (g_done)
            return;
        cz_tty_t *t = cz_ssh_client_tty(g_cl);
        g_using = true;
        int r = n > 0 ? t->write(t, buf, (size_t)n) : cz_ssh_client_send_eof(g_cl);
        g_using = false;
        if (n <= 0 || r < 0)
            return;
    }
}

static int ask_pw(void *ctx, char *buf, size_t len)
{
    (void)ctx;
    const char *p = getenv("CZSSH_ASKPASS");
    if (!p)
        return -1;
    snprintf(buf, len, "%s", p);
    return (int)strlen(buf);
}

int main(int argc, char **argv)
{
    cz_ssh_client_opts_t o = { 0 };
    o.port = 22;
    o.ask_password = ask_pw;
    int opt;
    while ((opt = getopt(argc, argv, "p:i:P:R:c:v")) != -1) {
        switch (opt) {
        case 'p': o.port = (u16)atoi(optarg); break;
        case 'i': o.key_path = optarg; break;
        case 'P': o.password = optarg; break;
        case 'R': ssh_client_rekey_limit = strtoull(optarg, NULL, 0); break;
        case 'c': o.cols = atoi(optarg); o.rows = 20; break;
        case 'v': ssh_host_log_level = 3; break;
        default:
            fprintf(stderr, "usage: host_ssh [-p port] [-i key] [-P pw] [-R bytes] user@host [cmd]\n");
            return 255;
        }
    }
    if (optind >= argc)
        return 255;
    char target[256];
    snprintf(target, sizeof(target), "%s", argv[optind]);
    char *at = strchr(target, '@');
    if (at) {
        *at = 0;
        o.user = target;
        o.host = at + 1;
    } else {
        o.user = getenv("USER");
        o.host = target;
    }
    char cmd[4096] = "";
    for (int i = optind + 1; i < argc; i++) {
        strlcat(cmd, argv[i], sizeof(cmd));
        if (i + 1 < argc)
            strlcat(cmd, " ", sizeof(cmd));
    }
    o.command = cmd[0] ? cmd : NULL;
    o.term = "vt100";
    host_lock();
    int r = cz_ssh_connect(&o, &g_cl);
    if (r < 0) {
        fprintf(stderr, "host_ssh: %s\n", cz_ssh_last_error());
        return 255;
    }
    ssh_os_thread("stdin", stdin_main, NULL, 0);
    cz_tty_t *t = cz_ssh_client_tty(g_cl);
    char buf[16384];
    for (;;) {
        int n = t->read(t, buf, sizeof(buf), 5000);
        if (n < 0)
            break;
        if (n == 0)
            continue;
        host_unlock();
        fwrite(buf, 1, (size_t)n, stdout);
        fflush(stdout);
        host_lock();
    }
    int st = cz_ssh_client_wait(g_cl, 10000);
    g_done = true;
    for (int i = 0; g_using && i < 5000; i++) {
        host_unlock();
        usleep(1000);
        host_lock();
    }
    if (!g_using)
        cz_ssh_client_close(g_cl);
    host_unlock();
    return st < 0 ? 0 : st;
}
