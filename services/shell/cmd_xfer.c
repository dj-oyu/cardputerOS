/* recv: binary upload over the shell's tty (USB serial console, UART).
 *
 *   recv PATH SIZE [SHA256]
 * prints "recv: ready for SIZE bytes", then reads exactly SIZE raw bytes,
 * writes them to PATH.part, checks the SHA-256 (if given) and renames the
 * file to PATH: "recv: OK <sha256>" or "recv: FAILED <reason>".  A pause of
 * more than 10 s aborts.  The sender must wait for the "ready" line (input
 * typed before it is discarded).  tools/czterm.py `put` speaks this.       */
#include "sh_priv.h"
#include <cz/crypto.h>

#define CHUNK 4096
#define IDLE_MS 10000

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void hex32(const u8 *d, char out[65])
{
    static const char x[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[2 * i] = x[d[i] >> 4];
        out[2 * i + 1] = x[d[i] & 15];
    }
    out[64] = 0;
}

static int cmd_recv(cz_tty_t *t, int argc, char **argv)
{
    if (argc < 3 || argc > 4) {
        cz_tty_puts(t, "usage: recv PATH SIZE [SHA256]\n");
        return 2;
    }
    char path[SH_PATH_MAX], part[SH_PATH_MAX + 8];
    if (cz_shell_path(t, argv[1], path, sizeof(path)) < 0) {
        cz_tty_puts(t, "recv: FAILED path too long\n");
        return 1;
    }
    char *end;
    unsigned long long size = strtoull(argv[2], &end, 10);
    if (*end || size > (1ull << 31)) {
        cz_tty_puts(t, "recv: FAILED bad size\n");
        return 1;
    }
    u8 want[32];
    bool check = argc == 4;
    if (check) {
        if (strlen(argv[3]) != 64) {
            cz_tty_puts(t, "recv: FAILED bad sha256\n");
            return 1;
        }
        for (int i = 0; i < 32; i++) {
            int h = hexval(argv[3][2 * i]), l = hexval(argv[3][2 * i + 1]);
            if (h < 0 || l < 0) {
                cz_tty_puts(t, "recv: FAILED bad sha256\n");
                return 1;
            }
            want[i] = (u8)(h << 4 | l);
        }
    }
    snprintf(part, sizeof(part), "%s.part", path);
    cz_file_t *f;
    int r = cz_open(part, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f);
    if (r) {
        cz_tty_printf(t, "recv: FAILED cannot create %s (%d)\n", part, r);
        return 1;
    }
    u8 *buf = cz_malloc(CHUNK);
    if (!buf) {
        cz_close(f);
        cz_unlink(part);
        cz_tty_puts(t, "recv: FAILED out of memory\n");
        return 1;
    }
    /* anything already typed (e.g. the LF of a CR LF line end) is not data */
    while (cz_tty_read_raw(t, buf, CHUNK, 0) > 0)
        ;
    cz_tty_printf(t, "recv: ready for %llu bytes\n", size);
    cz_sha256_ctx h;
    cz_sha256_init(&h);
    unsigned long long got = 0;
    const char *err = NULL;
    u64 t0 = cz_time_ms();
    while (got < size) {
        size_t want_n = size - got < CHUNK ? (size_t)(size - got) : CHUNK;
        int n = cz_tty_read_raw(t, buf, want_n, IDLE_MS);
        if (n < 0) {
            err = "connection closed";
            break;
        }
        if (n == 0) {
            err = "timeout (no data for 10 s)";
            break;
        }
        cz_sha256_update(&h, buf, (size_t)n);
        if (cz_write(f, buf, (size_t)n) != n) {
            err = "write error (card full?)";
            break;
        }
        got += (unsigned)n;
    }
    cz_free(buf);
    if (!err && cz_fsync(f))
        err = "write error (sync)";
    cz_close(f);
    u8 dig[32];
    cz_sha256_final(&h, dig);
    char hex[65];
    hex32(dig, hex);
    if (!err && check && memcmp(dig, want, 32))
        err = "sha256 mismatch";
    if (!err) {
        cz_unlink(path);
        if (cz_rename(part, path))
            err = "rename failed";
    }
    if (err) {
        cz_unlink(part);
        cz_tty_printf(t, "recv: FAILED %s after %llu of %llu bytes\n", err, got, size);
        return 1;
    }
    u64 ms = cz_time_ms() - t0;
    cz_tty_printf(t, "recv: OK %s %llu bytes in %llu ms\n", hex, size, (unsigned long long)ms);
    return 0;
}
CZ_SHELL_CMD(recv, "recv PATH SIZE [SHA256] - receive a file over this terminal (tools/czterm.py put)", cmd_recv);
