/* clip: the system clipboard in the shell. */
#include "sh_priv.h"
#include <cz/clipboard.h>

static int cmd_clip(cz_tty_t *t, int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "-c")) {
        cz_clipboard_set(NULL, 0);
        return 0;
    }
    if (argc > 1) {
        cz_tty_puts(t, "usage: clip [-c] | clip < FILE | COMMAND | clip\n");
        return 2;
    }
    size_t n = 0;
    if (!cz_shell_stdin_redirected(t)) {
        char *s = cz_clipboard_dup(&n);
        /* a terminal shows the text; its control characters are not run */
        for (size_t i = 0; s && i < n && sh_is_terminal(t); i++)
            if (((u8)s[i] < 0x20 && s[i] != '\n' && s[i] != '\t') || s[i] == 0x7f)
                s[i] = '?';
        if (n) {
            cz_tty_write(t, s, n);
            if (s[n - 1] != '\n' && sh_is_terminal(t))
                cz_tty_puts(t, "\n");
        }
        cz_free(s);
        return n ? 0 : 1;
    }
    char *b = cz_malloc(CZ_CLIPBOARD_MAX + 1);
    if (!b)
        return cz_shell_error(t, "clip", NULL, -CZ_ENOMEM);
    int r = 0;
    while (n <= CZ_CLIPBOARD_MAX && (r = cz_shell_read_stdin(t, b + n, CZ_CLIPBOARD_MAX + 1 - n)) > 0)
        n += (size_t)r;
    if (r >= 0)
        r = cz_clipboard_set(b, n);
    cz_free(b);
    if (r == -CZ_ENOSPC) {
        cz_tty_printf(t, "clip: more than %d KiB\n", CZ_CLIPBOARD_MAX / 1024);
        return 1;
    }
    return r < 0 ? cz_shell_error(t, "clip", NULL, r) : 0;
}
CZ_SHELL_CMD(clip, "clip [-c] - print (-c: empty) the clipboard; `cmd | clip` or `clip < FILE` fills it", cmd_clip);
