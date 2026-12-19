/* Shell commands of the UI manager:
 *   app [list]            list registered apps (* = foreground)
 *   app <id> | app home   bring an app / the launcher to the foreground
 *   app toast <text...>   show a toast;  app notify <title> <text...>  */
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <string.h>

static void join(char *out, size_t len, int argc, char **argv)
{
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < argc && n + 1 < len; i++) {
        size_t l = strlen(argv[i]);
        if (i && n + 1 < len)
            out[n++] = ' ';
        if (l > len - 1 - n)
            l = len - 1 - n;
        memcpy(out + n, argv[i], l);
        n += l;
        out[n] = 0;
    }
}

static int cmd_app(cz_tty_t *tty, int argc, char **argv)
{
    if (!cz_ui_running()) {
        cz_tty_printf(tty, "app: no UI (no display)\n");
        return 1;
    }
    const cz_app_t *fg = cz_ui_foreground();
    if (argc < 2 || strcmp(argv[1], "list") == 0 || strcmp(argv[1], "ls") == 0) {
        for (int i = 0; i < cz_app_count(); i++) {
            const cz_app_t *a = cz_app_get(i);
            cz_tty_printf(tty, "%c %-12s %s%s\n", a == fg ? '*' : ' ', a->id,
                          a->title ? a->title : "", (a->flags & CZ_APP_F_HIDDEN) ? " (hidden)" : "");
        }
        return 0;
    }
    if (strcmp(argv[1], "home") == 0) {
        cz_ui_home();
        return 0;
    }
    if (strcmp(argv[1], "toast") == 0 || strcmp(argv[1], "notify") == 0) {
        char msg[96];
        bool toast = argv[1][0] == 't';
        int first = toast ? 2 : 3;
        if (argc <= first) {
            cz_tty_printf(tty, "usage: app toast <text> | app notify <title> <text>\n");
            return 1;
        }
        join(msg, sizeof(msg), argc - first, argv + first);
        if (toast)
            cz_ui_toast(msg, 0);
        else
            cz_ui_notify(argv[2], msg);
        return 0;
    }
    int r = cz_app_launch(argv[1], NULL);
    if (r < 0) {
        cz_tty_printf(tty, "app: %s: %s\n", argv[1], r == -CZ_ENOENT ? "no such app" : "cannot launch");
        return 1;
    }
    return 0;
}
CZ_SHELL_CMD(app, "app [list|home|<id>|toast TEXT|notify TITLE TEXT] - list apps or bring one to the foreground", cmd_app);
