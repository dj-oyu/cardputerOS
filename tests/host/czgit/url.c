/* czgit_remote_url and czgit_ssh_parts (lib/czgit/remote.c), cut out by run.sh */
#include <cz/types.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/utf8.h>
#include "remote.h"
#ifdef NEED_STRLCPY
static size_t strlcpy(char *d, const char *s, size_t n) { snprintf(d, n, "%s", s); return strlen(s); }
#endif
#include "url_part.h"

int main(void)
{
    static const struct { const char *in, *url, *user, *host; int port; const char *path; } t[] = {
        { "o/r", "https://github.com/o/r" },
        { "https://h.example/a/b.git/", "https://h.example/a/b.git" },
        { "git@github.com:o/r.git", "git@github.com:o/r.git", "git", "github.com", 22, "o/r.git" },
        { "me@h:r", "me@h:r", "me", "h", 22, "r" },
        { "ssh://git@ssh.github.com:443/o/r", "ssh://git@ssh.github.com:443/o/r", "git", "ssh.github.com", 443, "/o/r" },
        { "ssh://h/~/r", "ssh://h/~/r", "git", "h", 22, "~/r" },
        { "ssh://h/日本", "ssh://h/日本", "git", "h", 22, "/日本" },
        { "https://u:p@h/a/b" }, { "https://h" }, { "ssh://h" }, { "ssh://h/" }, { "ssh://h:0/x" }, { "ssh://h:70000/x" },
        { "ssh://h:/x" }, { "ssh://-oX@h/x" }, { "ssh://-h/x" }, { "ssh://u:p@h/x" }, { "git@h:" }, { "git@h:-x" }, { "git@h:a'b" },
        { "git@h:a b" }, { "git@h:a\nb" }, { "ftp://h/x" }, { "x" }, { "" }, { "h:x" },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        char url[256] = "";
        czgit_ssh_t s;
        int rc = czgit_remote_url(t[i].in, url, sizeof url);
        bool ok = t[i].url ? !rc && !strcmp(url, t[i].url) : rc != 0;
        if (ok && t[i].url)
            ok = t[i].user ? !czgit_ssh_parts(url, &s) && !strcmp(s.user, t[i].user) && !strcmp(s.host, t[i].host) &&
                             s.port == t[i].port && !strcmp(s.path, t[i].path) : czgit_ssh_parts(url, &s) != 0;
        if (!ok) printf("FAIL %s -> %d %s\n", t[i].in, rc, url), bad = 1;
    }
    if (!bad) puts("addresses OK");
    return bad;
}
