/* SBC encoder (sbc_enc.c), internal to drivers/bt. */
#pragma once
#include <cz/types.h>

enum { SBC_FREQ_16K = 0, SBC_FREQ_32K = 1, SBC_FREQ_44K1 = 2, SBC_FREQ_48K = 3 };
enum { SBC_MODE_MONO = 0, SBC_MODE_DUAL = 1, SBC_MODE_STEREO = 2, SBC_MODE_JOINT = 3 };
enum { SBC_ALLOC_LOUDNESS = 0, SBC_ALLOC_SNR = 1 };

typedef struct {
    int   freq, mode, blocks, alloc, bitpool;   /* subbands: always 8 */
    float x[2][80];                             /* analysis history */
    float m[8][16];                             /* cosine matrix */
} bt_sbc_t;

void   bt_sbc_init(bt_sbc_t *s, int freq, int mode, int blocks, int alloc, int bitpool);
size_t bt_sbc_frame_len(const bt_sbc_t *s);
u32    bt_sbc_rate(const bt_sbc_t *s);
int    bt_sbc_channels(const bt_sbc_t *s);
/* pcm: blocks*8 interleaved frames (bt_sbc_channels() channels). */
int    bt_sbc_encode(bt_sbc_t *s, const i16 *pcm, u8 *out);
