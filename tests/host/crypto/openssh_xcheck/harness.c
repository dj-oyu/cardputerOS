/* Compare lib/crypto cz_chachapoly_* with OpenSSH's real cipher-chachapoly.c (V_9_9_P1),
 * fetched by run.sh --openssh into build/crypto/openssh. Stubs in stub/ replace
 * the OpenSSH headers it needs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cipher-chachapoly.h"
#include <cz/crypto.h>
int main(void)
{
    int bad = 0, n = 0;
    srand(1);
    static unsigned char key[64], pkt[40000], a[40100], b[40100];
    for (int t = 0; t < 3000; t++) {
        for (int i = 0; i < 64; i++) key[i] = rand();
        unsigned len = 4 + (t < 1000 ? t : rand() % 35000);
        unsigned seq = t < 5 ? 0xFFFFFFFFu - t : (unsigned)rand() * 2654435761u;
        for (unsigned i = 0; i < len; i++) pkt[i] = rand(); pkt[0] = (len - 4) >> 24; pkt[1] = (len - 4) >> 16; pkt[2] = (len - 4) >> 8; pkt[3] = len - 4;
        struct chachapoly_ctx *oc = chachapoly_new(key, 64);
        chachapoly_crypt(oc, seq, a, pkt, len - 4, 4, 16, 1);
        cz_chachapoly_ctx cc; cz_chachapoly_init(&cc, key);
        cz_chachapoly_encrypt(&cc, seq, b, pkt, len);
        if (memcmp(a, b, len + 16)) { bad++; printf("encrypt mismatch len %u seq %u\n", len, seq); }
        unsigned ol = 0; uint32_t cl = 0;
        chachapoly_get_length(oc, &ol, seq, b, 4);
        cz_chachapoly_get_length(&cc, seq, a, &cl);
        if (ol != cl || cl != len - 4) { bad++; printf("length mismatch\n"); }
        if (chachapoly_crypt(oc, seq, a, b, len - 4, 4, 16, 0) != 0 || memcmp(a, pkt, len)) { bad++; printf("openssh decrypt of ours failed\n"); }
        chachapoly_free(oc);
        n++;
    }
    printf("openssh cipher-chachapoly.c vs lib/crypto: %d packets, %d mismatches\n", n, bad);
    return bad != 0;
}
