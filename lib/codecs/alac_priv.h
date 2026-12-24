/* Apple Lossless (ALAC) frame decoder (lib/codecs/alac.c).  Containers
 * (MP4, CAF): lib/codecs/m4a.c. */
#pragma once
#include "codec_priv.h"

#define CZC_ALAC_MAX_FRAME 16384        /* samples per channel (encoders write 4096) */

typedef struct {
    u32 frame_len;                      /* samples per channel in a full frame */
    int bits;                           /* 16, 20, 24 or 32 */
    int channels;                       /* 1..8 in the stream */
    u32 rate;
    u8  mb, pb, kb;                     /* start values of the adaptive Golomb coder */
} czc_alac_cfg_t;

typedef struct czc_alac czc_alac_t;

/* The "magic cookie" (ALACSpecificConfig), with or without the QuickTime
 * 'frma' / 'alac' atoms around it.  0 or -CZ_EINVAL / -CZ_ENOSYS. */
int  czc_alac_parse_cookie(const u8 *p, int len, czc_alac_cfg_t *cfg);
czc_alac_t *czc_alac_new(const czc_alac_cfg_t *cfg);
int  czc_alac_out_channels(const czc_alac_t *a);    /* 1 or 2 */
/* The largest packet a stream of this configuration can hold (bytes). */
u32  czc_alac_max_packet(const czc_alac_cfg_t *cfg);
/* Decode one packet to at most frame_len frames of out_channels (S16: the top
 * 16 bits of the samples).  Every packet stands alone.  Returns the frames
 * decoded, or -CZ_EIO for a damaged packet (out is then undefined).
 * data must be readable for 8 bytes past len. */
int  czc_alac_decode(czc_alac_t *a, const u8 *data, int len, i16 *out);
void czc_alac_free(czc_alac_t *a);
