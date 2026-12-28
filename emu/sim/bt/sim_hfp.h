/* Internal to the simulator: the headphones' hands-free unit (RFCOMM + AT). */
#ifndef SIM_HFP_H
#define SIM_HFP_H
#include <stddef.h>
#include <stdint.h>
typedef struct {
    void (*send)(void *ctx, const uint8_t *p, size_t n);    /* on the RFCOMM L2CAP channel */
    void *ctx;
    int  init;                                              /* they opened the multiplexer */
    int  dlci, step, credits, given, call, errors;
    char line[128];
    int  ll;
} sim_hfp_t;
#define SIM_HFP_CHANNEL 7
void sim_hfp_open(sim_hfp_t *f);
void sim_hfp_start(sim_hfp_t *f);                           /* after sim_hfp_open: connect to the gateway */
void sim_hfp_rx(sim_hfp_t *f, const uint8_t *p, size_t n);
#endif
