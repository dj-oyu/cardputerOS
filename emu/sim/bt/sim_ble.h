/* Internal to the simulator: the LE keyboard's security manager and GATT server. */
#ifndef SIM_BLE_H
#define SIM_BLE_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void (*send)(void *ctx, uint16_t cid, const uint8_t *p, size_t n);
    void *ctx;
    void (*rnd)(uint8_t *p, size_t n);
    int  (*ec_keygen)(uint8_t priv[32], uint8_t pub[64]);                       /* NULL: legacy only */
    int  (*ec_dh)(const uint8_t priv[32], const uint8_t peer[64], uint8_t x[32]);
    const uint8_t *map;                                     /* report descriptor */
    size_t   map_len;
    uint8_t  io, want_sc;                                   /* IO capability (2 keyboard, 3 none) */
    uint8_t  own[6], peer[6], own_type;                     /* display order */
    uint8_t  irk[16];
    /* bond */
    int      bonded;
    uint8_t  ltk[16], ediv_rand[10];
    uint8_t  notify[2];                                     /* kept with the bond */
    /* link */
    int      smp, enc, sc, use_passkey, have_passkey, confirm_waits, round, have_stk;
    uint32_t passkey;
    size_t   mtu;
    uint8_t  preq[7], pres[7], tk[16], na[16], nb[16], peer_conf[16], stk[16];
    uint8_t  priv[32], pub[64], peer_pub[64], dh[32];
    uint8_t  leds;
} sim_ble_t;

void sim_aes(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void sim_ble_link(sim_ble_t *b);                            /* a new connection */
void sim_ble_rx(sim_ble_t *b, uint16_t cid, const uint8_t *p, size_t n);
void sim_ble_passkey(sim_ble_t *b, uint32_t pk);
int  sim_ble_encrypt(sim_ble_t *b, const uint8_t rnd[8], const uint8_t ediv[2], const uint8_t ltk[16]);  /* HCI status */
void sim_ble_encrypted(sim_ble_t *b);
int  sim_ble_report(sim_ble_t *b, const uint8_t *rep, size_t n);   /* rep[0] = report ID */
#endif
