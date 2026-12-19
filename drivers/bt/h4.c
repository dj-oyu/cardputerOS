/* H4 (UART HCI) packet reassembly: byte stream -> whole packets.
 * Used by the PV ring transport, the PL011 transport and the host tests. */
#include <string.h>
#include "bt_internal.h"

void bt_h4_reset(bt_h4_rx_t *r)
{
    r->len = 0;
    r->need = 1;
    r->stage = 0;
    r->drop = false;
}

size_t bt_h4_want(const bt_h4_rx_t *r)
{
    return r->need - r->len;
}

static size_t hdr_len(u8 type)
{
    switch (type) {
    case H4_EVT: return 2;
    case H4_ACL: return 4;
    case H4_SCO: return 3;
    case H4_ISO: return 4;
    case H4_CMD: return 3;
    default: return 0;
    }
}

static size_t payload_len(const u8 *b)
{
    switch (b[0]) {
    case H4_EVT: return b[2];
    case H4_ACL: return bt_le16(b + 3);
    case H4_SCO: return b[3];
    case H4_ISO: return bt_le16(b + 3) & 0x3FFF;
    case H4_CMD: return b[3];
    default: return 0;
    }
}

int bt_h4_put(bt_h4_rx_t *r, const u8 *data, size_t n, size_t *used)
{
    size_t done = 0;
    int ret = 0;
    while (done < n) {
        size_t want = r->need - r->len;
        size_t take = n - done < want ? n - done : want;
        if (r->stage == 0) {
            u8 t = data[done];
            if (!hdr_len(t)) {          /* garbage: resynchronise on the next byte */
                r->errors++;
                done++;
                continue;
            }
            r->buf[0] = t;
            r->len = 1;
            r->need = 1 + hdr_len(t);
            r->stage = 1;
            done++;
            continue;
        }
        if (!r->drop)
            memcpy(r->buf + r->len, data + done, take);
        r->len += take;
        done += take;
        if (r->len < r->need)
            break;
        if (r->stage == 1) {
            size_t total = r->need + payload_len(r->buf);
            r->stage = 2;
            if (total > BT_H4_MAX) {
                r->drop = true;
                r->errors++;
            }
            r->need = total;
            if (r->len < r->need)
                continue;
        }
        /* stage 2 complete */
        if (r->drop) {
            bt_h4_reset(r);
            continue;
        }
        ret = (int)r->len;
        r->stage = 0;            /* caller consumes r->buf before the next put */
        r->need = 1;
        r->len = 0;
        break;
    }
    if (used)
        *used = done;
    return ret;
}
