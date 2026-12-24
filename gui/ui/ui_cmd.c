/* Shell commands of the UI manager:
 *   app [list]            list registered apps (* = foreground)
 *   app <id> | app home   bring an app / the launcher to the foreground
 *   app install FILE | remove ID | info ID | rescan   user apps on the SD card
 *   app toast <text...>   show a toast;  app notify <title> <text...>
 *   screenshot [FILE]     the screen as a BMP (default /sd/screenshot.bmp) */
#include <cz/appmod.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/mem.h>
#include <cz/vfs.h>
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

/* The list of apps changed: the launcher, if in front, shows it. */
static void apps_changed(void)
{
    const cz_app_t *fg = cz_ui_foreground();
    if (fg && strcmp(fg->id, "launcher") == 0)
        cz_ui_request_redraw();
}

/* install, remove, info, rescan; -1: argv is something else */
static int cmd_app_user(cz_tty_t *tty, int argc, char **argv)
{
    const char *sub = argv[1];
    if (strcmp(sub, "rescan") == 0) {
        int r = cz_appmod_rescan();
        if (r < 0) {
            cz_tty_printf(tty, "app: cannot read " CZ_APPS_DIR " (error %d)\n", r);
            return 1;
        }
        apps_changed();
        cz_tty_printf(tty, "%d user apps%s\n", cz_appmod_count(), r ? "" : " (no change)");
        return 0;
    }
    bool install = strcmp(sub, "install") == 0, remove = strcmp(sub, "remove") == 0;
    if (!install && !remove && strcmp(sub, "info") != 0)
        return -1;
    if (argc != 3) {
        cz_tty_printf(tty, "usage: app %s %s\n", sub, install ? "FILE" : "ID");
        return 2;
    }
    char id[24], err[96] = "", path[256];
    cz_appmod_info_t in;
    if (install) {
        if (cz_shell_path(tty, argv[2], path, sizeof(path)) < 0 ||
            cz_appmod_install(path, id, err, sizeof(err)) < 0) {
            cz_tty_printf(tty, "app: %s: %s\n", argv[2], err[0] ? err : "cannot install");
            return 1;
        }
        apps_changed();
        cz_appmod_info(id, &in);
        cz_tty_printf(tty, "installed %s %s\n", in.id, in.version);
        return 0;
    }
    if (cz_appmod_info(argv[2], &in) < 0) {
        cz_tty_printf(tty, "app: %s: %s\n", argv[2], cz_app_find(argv[2]) ? "built in" : "no such app");
        return 1;
    }
    if (remove) {
        int r = cz_appmod_remove(in.id);
        if (r < 0) {
            cz_tty_printf(tty, "app: cannot remove %s (error %d)\n", in.path, r);
            return 1;
        }
        apps_changed();
        cz_tty_printf(tty, "removed %s\n", in.id);
        return 0;
    }
    cz_tty_printf(tty, "id: %s\nversion: %s\nfile: %s (%u bytes)\nmemory: %u bytes\n", in.id, in.version,
                  in.path, in.file_size, in.mem_size);
    if (in.loaded)
        cz_tty_printf(tty, "loaded at %p\n", (void *)in.base);
    else
        cz_tty_puts(tty, "not loaded\n");
    return 0;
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
            cz_appmod_info_t in;
            bool user = (a->flags & CZ_APP_F_EXTERNAL) && cz_appmod_info(a->id, &in) == 0;
            cz_tty_printf(tty, "%c %-12s %s%s", a == fg ? '*' : ' ', a->id, a->title ? a->title : "",
                          (a->flags & CZ_APP_F_HIDDEN)            ? " (hidden)"
                          : (a->available && !a->available()) ? " (no hardware)"
                                                              : "");
            if (user)
                cz_tty_printf(tty, " (SD card, %s)", in.version);
            cz_tty_puts(tty, "\n");
        }
        return 0;
    }
    if (strcmp(argv[1], "home") == 0) {
        cz_ui_home();
        return 0;
    }
    if (strcmp(argv[1], "quit") == 0 && argc > 2) {
        int r = cz_app_quit(argv[2]);
        if (r < 0) {
            cz_tty_printf(tty, "app: %s: %s\n", argv[2], r == -CZ_ENOENT ? "not running" : "did not quit");
            return 1;
        }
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
    int u = cmd_app_user(tty, argc, argv);
    if (u >= 0)
        return u;
    int r = cz_app_launch(argv[1], NULL);
    if (r < 0) {
        cz_tty_printf(tty, "app: %s: %s\n", argv[1], r == -CZ_ENOENT ? "no such app" : "cannot launch");
        return 1;
    }
    return 0;
}
CZ_SHELL_CMD(app, "app [list|home|<id>|quit ID|install FILE|remove ID|info ID|rescan|toast TEXT|notify TITLE TEXT] - list apps, bring one to the foreground or quit it, manage the user apps on the SD card", cmd_app);

/* ---- screenshot ------------------------------------------------------------ */
static void put16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put32(u8 *p, u32 v) { put16(p, v); put16(p + 2, v >> 16); }

/* The frame buffer as a 16-bit BMP: RGB565 bit fields, rows top-down.  The
 * pixels are copied before anything blocks, so no app can draw into the
 * middle of the picture (threads are cooperative).  Lets a PC see the real
 * screen: `czterm.py run 'screenshot; hexdump -C /sd/screenshot.bmp'`. */
static int cmd_screenshot(cz_tty_t *tty, int argc, char **argv)
{
    enum { HDR = 14 + 40 + 12 };
    const int w = CZ_LCD_WIDTH, h = CZ_LCD_HEIGHT;
    const u32 px = (u32)w * h * 2;
    char path[256];
    if (cz_shell_path(tty, argc > 1 ? argv[1] : "/sd/screenshot.bmp", path, sizeof path) < 0) {
        cz_tty_printf(tty, "screenshot: bad path\n");
        return 1;
    }
    u8 *bmp = cz_malloc(HDR + px);
    if (!bmp) {
        cz_tty_printf(tty, "screenshot: out of memory\n");
        return 1;
    }
    cz_gfx_direct_end();                          /* a sketch's picture may not be there */
    memcpy(bmp + HDR, cz_gfx()->fb, px);          /* little-endian RGB565, like BMP */
    memset(bmp, 0, HDR);
    bmp[0] = 'B';
    bmp[1] = 'M';
    put32(bmp + 2, HDR + px);
    put32(bmp + 10, HDR);
    put32(bmp + 14, 40);                           /* BITMAPINFOHEADER */
    put32(bmp + 18, (u32)w);
    put32(bmp + 22, (u32)-h);                      /* negative height: top-down rows */
    put16(bmp + 26, 1);
    put16(bmp + 28, 16);
    put32(bmp + 30, 3);                            /* BI_BITFIELDS */
    put32(bmp + 34, px);
    put32(bmp + 38, 2835);                         /* 72 dpi */
    put32(bmp + 42, 2835);
    put32(bmp + 54, 0xF800);                       /* red, green, blue masks */
    put32(bmp + 58, 0x07E0);
    put32(bmp + 62, 0x001F);
    cz_file_t *f;
    int r = cz_open(path, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f);
    if (r == 0) {
        ssize_t n = cz_write(f, bmp, HDR + px);
        int c = cz_close(f);
        r = n < 0 ? (int)n : n != (ssize_t)(HDR + px) ? -CZ_EIO : c;
    }
    cz_free(bmp);
    if (r < 0) {
        cz_tty_printf(tty, "screenshot: %s: error %d\n", path, r);
        return 1;
    }
    cz_tty_printf(tty, "%s (%dx%d)\n", path, w, h);
    return 0;
}
CZ_SHELL_CMD(screenshot, "screenshot [FILE] - save the screen as a BMP (default /sd/screenshot.bmp)", cmd_screenshot);
