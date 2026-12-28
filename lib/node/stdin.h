#pragma once
#include <cz/tty.h>

// Take at most one line per turn. Leave subsequent input in the shell's
// type-ahead buffer when the JS consumer pauses in its callback.
static inline int node_read_line(cz_tty_t *tty, u8 buf[256])
{
    size_t n = 0;
    while (n < 256) {
        int c = cz_tty_getc(tty, 0);
        if (c == -CZ_ETIMEDOUT) break;
        if (c < 0 || c == 3) {
            return -1;
        }
        buf[n++] = (u8)c;
        if (c == '\n' || c == '\r' || c == 4) break;
    }
    return (int)n;
}
