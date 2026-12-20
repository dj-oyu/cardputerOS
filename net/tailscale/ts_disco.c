/* DISCO endpoint discovery packets (net/tailscale).
 *
 * Wire format copied from upstream ml_wg_mgr.c (offset table in
 * docs/modules/tailscale.md):
 *   outer: magic "TS\xF0\x9F\x92\xAC" (6) | sender disco public key (32) |
 *          nonce (24) | crypto_box output = MAC(16) || ciphertext
 *   plain: type (1) | version 0 (1) | txid (12) | per-type payload
 * The transaction id lives inside the encrypted part, so classification
 * happens only after the MAC verifies - a fixture must encrypt, exactly like
 * the real receive path (upstream process_disco_packet at ml_wg_mgr.c:1921).
 *
 * PING appends our WireGuard node key (so the responder finds us by node
 * key); PONG echoes the txid and appends the observed source as IPv6-mapped
 * IPv4 (::ffff:a.b.c.d) with the port big-endian; CALL ME MAYBE appends
 * N x (16 address bytes + 2 port bytes).
 *
 * Pure crypto/parsing: tests/host/tailscale builds and rejects packets with
 * no network involved. */
#include "ts_priv.h"
#include "nacl_box.h"
#include <string.h>

static const u8 DISCO_MAGIC[6] = { 'T', 'S', 0xF0, 0x9F, 0x92, 0xAC };
#define DISCO_HDR      (6 + 32 + 24)     /* magic | sender key | nonce */
#define DISCO_TXID_OFF 2                  /* inside the plaintext */

static size_t disco_seal(u8 *out, size_t cap, const u8 our_pub[32],
                         const u8 peer_pub[32], const u8 our_priv[32],
                         const u8 nonce[24], const u8 *plain, size_t plain_len)
{
    if (cap < DISCO_HDR + plain_len + NACL_BOX_MACBYTES)
        return 0;
    memcpy(out, DISCO_MAGIC, sizeof(DISCO_MAGIC));
    memcpy(out + 6, our_pub, 32);
    memcpy(out + 6 + 32, nonce, 24);
    /* crypto_box: MAC first, then XSalsa20-Poly1305 ciphertext. */
    if (nacl_box(out + DISCO_HDR, plain, plain_len, nonce, peer_pub,
                 our_priv) != 0)
        return 0;
    return DISCO_HDR + plain_len + NACL_BOX_MACBYTES;
}

size_t ts_disco_build_ping(u8 *out, size_t cap, const u8 our_disco_pub[32],
                           const u8 peer_disco_pub[32], const u8 our_disco_priv[32],
                           const u8 wg_node_pub[32], const u8 txid[12],
                           const u8 nonce[24])
{
    u8 plain[46];                          /* 2 + 12 + 32 */
    plain[0] = 0x01;                       /* PING */
    plain[1] = 0x00;                       /* protocol version */
    memcpy(plain + DISCO_TXID_OFF, txid, 12);
    memcpy(plain + 14, wg_node_pub, 32);   /* node key, not the disco key */
    return disco_seal(out, cap, our_disco_pub, peer_disco_pub, our_disco_priv,
                      nonce, plain, sizeof(plain));
}

static void map_v4(u8 *at, u32 ip)
{
    memset(at, 0, 10);
    at[10] = 0xFF;
    at[11] = 0xFF;
    for (int i = 0; i < 4; i++)
        at[12 + i] = (u8)(ip >> (24 - 8 * i));
}

size_t ts_disco_build_pong(u8 *out, size_t cap, const u8 our_disco_pub[32],
                           const u8 peer_disco_pub[32], const u8 our_disco_priv[32],
                           const u8 nonce[24], const u8 txid[12],
                           u32 src_ip, u16 src_port)
{
    u8 plain[32];                          /* 2 + 12 + 18 address+port */
    plain[0] = 0x02;                       /* PONG */
    plain[1] = 0x00;
    memcpy(plain + DISCO_TXID_OFF, txid, 12);
    map_v4(plain + 14, src_ip);
    plain[30] = (u8)(src_port >> 8);       /* observed port, big-endian */
    plain[31] = (u8)(src_port & 0xFF);
    return disco_seal(out, cap, our_disco_pub, peer_disco_pub, our_disco_priv,
                      nonce, plain, sizeof(plain));
}

size_t ts_disco_build_call_me_maybe(u8 *out, size_t cap, const u8 our_disco_pub[32],
                                    const u8 peer_disco_pub[32],
                                    const u8 our_disco_priv[32], const u8 nonce[24],
                                    const u8 txid[12],
                                    const ts_endpoint_t *eps, int n_eps)
{
    if (n_eps < 0 || n_eps > 3)
        return 0;                          /* upstream caps the list at 3 */
    u8 plain[2 + 12 + 3 * 18];
    plain[0] = 0x03;                       /* CALL ME MAYBE */
    plain[1] = 0x00;
    memcpy(plain + DISCO_TXID_OFF, txid, 12);
    size_t plen = 2 + 12;
    for (int i = 0; i < n_eps; i++) {
        map_v4(plain + plen, eps[i].ip);
        plain[plen + 16] = (u8)(eps[i].port >> 8);
        plain[plen + 17] = (u8)(eps[i].port & 0xFF);
        plen += 18;
    }
    return disco_seal(out, cap, our_disco_pub, peer_disco_pub, our_disco_priv,
                      nonce, plain, plen);
}

ts_disco_type_t ts_disco_parse(const u8 *pkt, size_t len, const u8 peer_disco_pub[32],
                               const u8 our_disco_priv[32], const u8 expect_txid[12],
                               const u8 **sender_key_out, u8 *plain_out,
                               size_t plain_cap, size_t *plain_len)
{
    /* Upstream classification happens before any crypto work so an unknown
     * peer costs nothing: length >= 62 and the magic must match. */
    if (len < DISCO_HDR + NACL_BOX_MACBYTES ||
        memcmp(pkt, DISCO_MAGIC, sizeof(DISCO_MAGIC)) != 0)
        return TS_DISCO_NONE;

    const u8 *sender = pkt + 6;
    const u8 *nonce = pkt + 38;
    const u8 *ct = pkt + DISCO_HDR;
    size_t ct_len = len - DISCO_HDR;

    /* The sender key is the peer we are talking to (upstream rejects unknown
     * disco keys with no X25519 done at all, ml_wg_mgr.c:1947). */
    if (memcmp(sender, peer_disco_pub, 32) != 0)
        return TS_DISCO_NONE;

    if (ct_len < NACL_BOX_MACBYTES || ct_len - NACL_BOX_MACBYTES > plain_cap)
        return TS_DISCO_NONE;
    if (nacl_box_open(plain_out, ct, ct_len, nonce, peer_disco_pub,
                      our_disco_priv) != 0)
        return TS_DISCO_NONE;              /* MAC failure: drop silently */

    size_t plen = ct_len - NACL_BOX_MACBYTES;
    if (plen < 2)
        return TS_DISCO_NONE;
    if (plain_out[1] != 0x00)              /* version must be 0 */
        return TS_DISCO_NONE;
    if (expect_txid && memcmp(plain_out + DISCO_TXID_OFF, expect_txid, 12) != 0)
        return TS_DISCO_NONE;              /* reply to a request we did not send */

    if (sender_key_out)
        *sender_key_out = sender;
    if (plain_len)
        *plain_len = plen;
    switch (plain_out[0]) {
    case 0x01: return TS_DISCO_PING;
    case 0x02: return TS_DISCO_PONG;
    case 0x03: return TS_DISCO_CALL_ME_MAYBE;
    default:   return TS_DISCO_NONE;
    }
}

/* Read the source address a pong reported (::ffff:a.b.c.d + BE port). */
bool ts_disco_pong_source(const u8 *plain, size_t plain_len, u32 *ip_be, u16 *port)
{
    if (plain_len < 32)
        return false;
    for (int i = 0; i < 10; i++)
        if (plain[14 + i] != 0)
            return false;
    if (plain[24] != 0xFF || plain[25] != 0xFF)
        return false;                      /* a real IPv6 source is not v4 */
    *ip_be = ((u32)plain[26] << 24) | ((u32)plain[27] << 16) |
             ((u32)plain[28] << 8) | plain[29];
    *port = (u16)((plain[30] << 8) | plain[31]);
    return true;
}
