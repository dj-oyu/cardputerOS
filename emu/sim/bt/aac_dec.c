/* The simulated headphones' AAC decoder: lib/codecs/aac.c.  Linked where the
 * music codecs are at hand (host tests, czhelper); the simulator itself does
 * not need it (bt_sim_set_aac). */
#include "aac_dec.h"
#include "../../../lib/codecs/aac_priv.h"

static czc_aac_t *d;

static int decode(const uint8_t *raw, int len, int16_t *pcm)
{
    static const czc_aac_cfg_t cfg = { 2, 4, 44100, 2, 2, false };
    if (!d)
        d = czc_aac_new(&cfg);
    return d ? czc_aac_decode(d, raw, len, pcm) : -1;
}

bt_sim_aac_t sim_aac_decoder(void) { return decode; }
