/* AAC-LC encoder (lib/codecs/aac_enc.c), for Bluetooth headphones.
 *
 * Portable C with floats, no globals but constant tables; one encoder belongs
 * to one thread at a time.  Output: raw_data_block()s (ISO/IEC 14496-3), no
 * ADTS; the tools used are also allowed in MPEG-2 AAC LC.                    */
#pragma once
#include <cz/types.h>

#define CZ_AAC_ENC_FRAME 1024           /* samples per channel per frame */
#define CZ_AAC_ENC_DELAY 2048           /* a sample leaves the decoder this many samples later */

typedef struct cz_aac_enc cz_aac_enc_t;

/* rate 32000, 44100 or 48000; 1 or 2 channels; no frame gets longer than
 * max_bytes (64..1536 per frame; simple passages take less).  NULL: bad arguments, no memory. */
cz_aac_enc_t *cz_aac_enc_new(u32 rate, int channels, int max_bytes);
/* 1024 interleaved frames in, one block out (always; the first ones carry silence).
 * Returns its length, or -CZ_EINVAL when `cap` is smaller than max_bytes. */
int  cz_aac_enc_frame(cz_aac_enc_t *e, const i16 *pcm, u8 *out, size_t cap);
void cz_aac_enc_reset(cz_aac_enc_t *e);
void cz_aac_enc_free(cz_aac_enc_t *e);
