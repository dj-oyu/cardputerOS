/* A model of an SD card behind a host controller, for sd_card.c.  The card
 * holds an image in memory and checks the protocol: a card that was out has
 * no RCA and answers only the identification commands. */
#pragma once
#include <cz/types.h>

typedef struct {
    u8  *mem;
    u64  blocks;                /* multiple of 1024 */
    u32  serial;                /* goes into the CID */
    int  state;                 /* 0 idle, 1 ready, 2 ident, 3 stby, 4 tran, -1 dead until power-up */
    u32  rca;
    bool acmd;
    u32  writes;                /* sectors written, ever */
} fake_card_t;

int  fake_card_load(fake_card_t *c, const char *img, u32 serial);
void fake_card_free(fake_card_t *c);

extern fake_card_t *fake_slot;      /* the card in the slot, NULL = empty */
extern int fake_pull_in;            /* > 0: the card is pulled during the n-th data command from now */
extern int fake_errors;             /* the next n data commands fail with a CRC error */
extern u32 fake_cmds, fake_unknown; /* commands so far; bad ones */
extern int fake_partial;            /* of a pulled multi-block write, this many sectors arrive */
void fake_insert(fake_card_t *c);   /* NULL = pull it out */
