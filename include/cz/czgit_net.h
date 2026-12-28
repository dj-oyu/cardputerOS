/* Git remotes over HTTPS and SSH (services/czgit/remote.c), for the shell and the app.
 * Both calls block the calling thread while they wait for the network. */
#pragma once
#include <cz/tty.h>
#define CZGIT_NOT_NET (-2)
/* clone, fetch, pull, push, ls-remote, auth, config: argv[1..] as in the
 * shell, cwd selects the worktree.  Prints to tty and stops when it sends
 * Ctrl+C.  Returns the exit status, -1 = wrong arguments, or CZGIT_NOT_NET
 * for another command. */
int czgit_net(cz_tty_t *tty, const char *cwd, int argc, char **argv);
/* The server that refused the last command, else "": "https://github.com"
 * without a (valid) token, "ssh://github.com" when it does not know the key of
 * this device (`git auth --ssh` shows it). */
const char *czgit_net_refused(void);
/* The repository that the last successful clone made. */
const char *czgit_net_cloned(void);
/* Keep a token for a host or origin; NULL removes it.  user "" is GitHub's default. */
int czgit_auth_set(const char *host, const char *user, const char *token);
