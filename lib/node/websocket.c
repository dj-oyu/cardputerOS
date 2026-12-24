#ifdef CZ_OXIDE_SHELL
#include "io.h"
#include <cz/crypto.h>
#include <string.h>

/* RFC 6455 upgrade only. Do not enable SHA-1 in the TLS configuration. */
#define PPP_SUPPORT 1
#define LWIP_INCLUDED_POLARSSL_SHA1 1
#include "../../third_party/lwip/src/netif/ppp/polarssl/sha1.c"

extern size_t node_ws_header(u8 *header, u8 opcode, size_t len, u32 key);
extern void node_ws_mask(u8 *data, size_t len, u32 key);
extern int node_ws_decode(const u8 *header, size_t got);

void node_ws_accept(const char *key, char *result)
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    u8 challenge[24 + sizeof(guid)-1], digest[20];
    memcpy(challenge, key, 24);
    memcpy(challenge + 24, guid, sizeof(guid)-1);
    sha1(challenge, sizeof(challenge), digest);
    cz_base64_encode(result, 29, digest, sizeof(digest));
}

#endif
