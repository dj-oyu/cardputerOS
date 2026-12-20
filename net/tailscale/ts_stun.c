/* STUN binding request/response for endpoint discovery (net/tailscale).
 *
 * Tailscale's stun.go framing, as vendored upstream ml_stun.c uses it:
 *   request 40 bytes: header (type 0x0001, length 20, magic cookie
 *   0x2112A442, 12-byte random transaction id) + SOFTWARE "tailnode" +
 *   FINGERPRINT = CRC32-IEEE of the first 32 bytes XOR ASCII "STUN".
 *   response is accepted only when its transaction id equals the one we sent
 *   (anti-spoofing, ml_stun.c:385), and the mapped address comes back
 *   XOR-ed with the magic cookie (XOR-MAPPED-ADDRESS 0x0020) or un-XOR-ed in
 *   the legacy MAPPED_ADDRESS (0x0001).
 *
 * No sockets here - tailscale.c feeds datagrams from cz_udp_recvfrom(). */
#include "ts_priv.h"
#include "cz/crypto.h"      /* cz_random_bytes for the transaction id */
#include <string.h>

#define STUN_HDR_LEN     20
#define STUN_MAGIC       0x2112A442u
#define STUN_REQ_LEN     40
#define STUN_TYPE_REQ    0x0001
#define STUN_TYPE_RESP   0x0101
#define ATTR_MAPPED      0x0001
#define ATTR_XOR_MAPPED  0x0020
#define ATTR_SOFTWARE    0x8022
#define ATTR_FINGERPRINT 0x8028
#define FINGERPRINT_XOR  0x5354554eu       /* ASCII "STUN" */

static u32 be32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static u16 be16(const u8 *p)
{
    return (u16)((p[0] << 8) | p[1]);
}

/* CRC32-IEEE (reflected polynomial, init/polynomial as Go's crc32.ChecksumIEEE). */
static u32 crc32_ieee(const u8 *data, size_t len)
{
    u32 crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
    }
    return crc ^ 0xFFFFFFFFu;
}

size_t ts_stun_build_request(u8 *out, size_t cap, u8 txid[12])
{
    if (cap < STUN_REQ_LEN)
        return 0;
    memset(out, 0, STUN_REQ_LEN);
    out[0] = (u8)(STUN_TYPE_REQ >> 8);
    out[1] = (u8)(STUN_TYPE_REQ & 0xFF);
    /* attribute bytes: SOFTWARE 12 + FINGERPRINT 8 = 20 */
    out[2] = 0x00;
    out[3] = 20;
    u32 cookie = STUN_MAGIC;
    for (int i = 0; i < 4; i++)
        out[4 + i] = (u8)(cookie >> (24 - 8 * i));
    cz_random_bytes(txid, 12);
    memcpy(out + 8, txid, 12);
    /* SOFTWARE (8 bytes, no padding needed) */
    out[20] = (u8)(ATTR_SOFTWARE >> 8); out[21] = (u8)(ATTR_SOFTWARE & 0xFF);
    out[22] = 0x00; out[23] = 0x08;
    memcpy(out + 24, "tailnode", 8);
    /* FINGERPRINT over the first 32 bytes */
    out[32] = (u8)(ATTR_FINGERPRINT >> 8); out[33] = (u8)(ATTR_FINGERPRINT & 0xFF);
    out[34] = 0x00; out[35] = 0x04;
    u32 fp = crc32_ieee(out, 32) ^ FINGERPRINT_XOR;
    for (int i = 0; i < 4; i++)
        out[36 + i] = (u8)(fp >> (24 - 8 * i));
    return STUN_REQ_LEN;
}

static int attr_len_ok(u16 n)
{
    /* RFC 8489 pads attributes to a multiple of four. */
    return n <= 1024;
}

int ts_stun_parse_response(const u8 *pkt, size_t len, const u8 txid[12],
                           u32 *ip_be, u16 *port)
{
    if (len < STUN_HDR_LEN || !txid)
        return -CZ_EINVAL;
    if (be16(pkt) != STUN_TYPE_RESP)
        return -CZ_EINVAL;
    if (be32(pkt + 4) != STUN_MAGIC)
        return -CZ_EINVAL;
    if (memcmp(pkt + 8, txid, 12) != 0)
        return -CZ_EPERM;                  /* not our transaction */
    u16 msg_len = be16(pkt + 2);
    if ((size_t)STUN_HDR_LEN + msg_len > len)
        return -CZ_EINVAL;

    size_t off = STUN_HDR_LEN;
    size_t end = STUN_HDR_LEN + msg_len;
    while (off + 4 <= end) {
        u16 type = be16(pkt + off);
        u16 n = be16(pkt + off + 2);
        off += 4;
        if (!attr_len_ok(n) || off + n > len)
            return -CZ_EINVAL;
        const u8 *val = pkt + off;

        if (type == ATTR_XOR_MAPPED && n >= 8 && val[1] == 0x01) {
            u16 xp = be16(val + 2);
            *port = (u16)(xp ^ (u16)(STUN_MAGIC >> 16));
            u32 xa = be32(val + 4);
            *ip_be = xa ^ STUN_MAGIC;
            return 0;
        }
        if (type == ATTR_MAPPED && n >= 8 && val[1] == 0x01) {
            *port = be16(val + 2);
            /* value layout: reserved, family, 4 address bytes at val+4 */
            *ip_be = be32(val + 4);
            return 0;
        }
        off += (size_t)((n + 3) & ~(u16)3);
    }
    return -CZ_ENOENT;                     /* no v4 mapped address present */
}
