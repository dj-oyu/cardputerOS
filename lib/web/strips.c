#include "strips.h"

void web_strips_start(web_strips_t *s, web_strips_put_t put, void *arg, unsigned rows, unsigned height)
{
    *s = (web_strips_t){ put, arg, rows, height, 0 };
}

int web_strips_add(web_strips_t *s, const uint8_t *j, size_t n)
{
    size_t at = 2, sof = 0, scan = 0;
    unsigned width = 0;
    if (n < 4 || j[0] != 0xff || j[1] != 0xd8 || j[n - 2] != 0xff || j[n - 1] != 0xd9)
        return -1;
    while (!scan) {
        if (at + 4 > n || j[at] != 0xff)
            return -1;
        size_t len = 2 + ((size_t)j[at + 2] << 8 | j[at + 3]);
        if (len < 4 || len > n - 2 - at)
            return -1;
        if (j[at + 1] == 0xc0) {
            if (len < 19 || j[at + 9] != 3 || j[at + 11] != 0x11)
                return -1;
            sof = at;
            width = (unsigned)j[at + 7] << 8 | j[at + 8];
        } else if (j[at + 1] == 0xdd) {
            return -1;                       /* has intervals of its own */
        } else if (j[at + 1] == 0xda) {
            scan = at;
        }
        at += len;
    }
    unsigned units = (width + 7) / 8 * (s->rows / 8);
    if (!sof || !units || units > 65535 || s->height > WEB_STRIPS_MAX)
        return -1;
    int rc;
    if (!s->n) {
        const uint8_t height[2] = { (uint8_t)(s->height >> 8), (uint8_t)s->height };
        const uint8_t every[6] = { 0xff, 0xdd, 0, 4, (uint8_t)(units >> 8), (uint8_t)units };
        if ((rc = s->put(s->arg, j, sof + 5)) < 0 || (rc = s->put(s->arg, height, 2)) < 0 ||
            (rc = s->put(s->arg, j + sof + 7, scan - sof - 7)) < 0 || (rc = s->put(s->arg, every, 6)) < 0 ||
            (rc = s->put(s->arg, j + scan, at - scan)) < 0)
            return rc;
    } else {
        const uint8_t mark[2] = { 0xff, (uint8_t)(0xd0 + (s->n - 1) % 8) };
        if ((rc = s->put(s->arg, mark, 2)) < 0)
            return rc;
    }
    s->n++;
    return s->put(s->arg, j + at, n - 2 - at);
}

int web_strips_end(web_strips_t *s) { return s->put(s->arg, "\xff\xd9", 2); }
