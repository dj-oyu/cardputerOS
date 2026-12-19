/* SBC encoder (A2DP spec 1.3, section 12): 8 subbands, 4..16 blocks, mono /
 * dual / stereo / joint stereo, loudness or SNR allocation.  Float analysis
 * filterbank (the A53 has an FPU; ~2.5 MMAC/s for 44.1 kHz stereo).
 * Portable: also built by tests/host/bt.  No libm (cosines of k*pi/16 from a table). */
#include <string.h>
#include "bt_internal.h"
#include "sbc.h"

static const float proto8[80] = {
     0.00000000E+00f,  1.56575398E-04f,  3.43256425E-04f,  5.54620202E-04f,
     8.23919506E-04f,  1.13992507E-03f,  1.47640169E-03f,  1.78371725E-03f,
     2.01182542E-03f,  2.10371989E-03f,  1.99454554E-03f,  1.61656283E-03f,
     9.02154502E-04f, -1.78805361E-04f, -1.64973098E-03f, -3.49717454E-03f,
     5.65949473E-03f,  8.02941163E-03f,  1.04584443E-02f,  1.27472335E-02f,
     1.46525263E-02f,  1.59045603E-02f,  1.62208471E-02f,  1.53184106E-02f,
     1.29371806E-02f,  8.85757540E-03f,  2.92408442E-03f, -4.91578024E-03f,
    -1.46404076E-02f, -2.61098752E-02f, -3.90751381E-02f, -5.31873032E-02f,
     6.79989431E-02f,  8.29847578E-02f,  9.75753918E-02f,  1.11196689E-01f,
     1.23264548E-01f,  1.33264415E-01f,  1.40753505E-01f,  1.45389847E-01f,
     1.46955068E-01f,  1.45389847E-01f,  1.40753505E-01f,  1.33264415E-01f,
     1.23264548E-01f,  1.11196689E-01f,  9.75753918E-02f,  8.29847578E-02f,
    -6.79989431E-02f, -5.31873032E-02f, -3.90751381E-02f, -2.61098752E-02f,
    -1.46404076E-02f, -4.91578024E-03f,  2.92408442E-03f,  8.85757540E-03f,
     1.29371806E-02f,  1.53184106E-02f,  1.62208471E-02f,  1.59045603E-02f,
     1.46525263E-02f,  1.27472335E-02f,  1.04584443E-02f,  8.02941163E-03f,
    -5.65949473E-03f, -3.49717454E-03f, -1.64973098E-03f, -1.78805361E-04f,
     9.02154502E-04f,  1.61656283E-03f,  1.99454554E-03f,  2.10371989E-03f,
     2.01182542E-03f,  1.78371725E-03f,  1.47640169E-03f,  1.13992507E-03f,
     8.23919506E-04f,  5.54620202E-04f,  3.43256425E-04f,  1.56575398E-04f,
};

static const int offset8[4][8] = {
    { -2, 0, 0, 0, 0, 0, 0, 1 }, { -3, 0, 0, 0, 0, 0, 1, 2 },
    { -4, 0, 0, 0, 0, 0, 1, 2 }, { -4, 0, 0, 0, 0, 0, 1, 2 },
};

static float cos16(int n)          /* cos(n * pi / 16) */
{
    static const float q[9] = { 1.0f, 0.98078528f, 0.92387953f, 0.83146961f, 0.70710678f,
                                0.55557023f, 0.38268343f, 0.19509032f, 0.0f };
    n %= 32;
    if (n < 0)
        n += 32;
    if (n <= 8) return q[n];
    if (n <= 16) return -q[16 - n];
    if (n <= 24) return -q[n - 16];
    return q[32 - n];
}

static const u32 rates[4] = { 16000, 32000, 44100, 48000 };

u32 bt_sbc_rate(const bt_sbc_t *s) { return rates[s->freq & 3]; }
int bt_sbc_channels(const bt_sbc_t *s) { return s->mode == SBC_MODE_MONO ? 1 : 2; }

size_t bt_sbc_frame_len(const bt_sbc_t *s)
{
    int nch = bt_sbc_channels(s);
    size_t len = 4 + (size_t)(4 * 8 * nch) / 8;
    if (s->mode == SBC_MODE_MONO || s->mode == SBC_MODE_DUAL)
        len += ((size_t)s->blocks * nch * s->bitpool + 7) / 8;
    else if (s->mode == SBC_MODE_STEREO)
        len += ((size_t)s->blocks * s->bitpool + 7) / 8;
    else
        len += (8u + (size_t)s->blocks * s->bitpool + 7) / 8;
    return len;
}

void bt_sbc_init(bt_sbc_t *s, int freq, int mode, int blocks, int alloc, int bitpool)
{
    memset(s, 0, sizeof(*s));
    s->freq = freq & 3;
    s->mode = mode & 3;
    s->blocks = blocks == 4 || blocks == 8 || blocks == 12 ? blocks : 16;
    s->alloc = alloc;
    s->bitpool = CZ_CLAMP(bitpool, 2, 250);
    for (int i = 0; i < 8; i++)
        for (int k = 0; k < 16; k++)
            s->m[i][k] = cos16((2 * i + 1) * (k - 4));
}

/* ---- bit allocation (spec 12.6.3) --------------------------------------------- */
static void allocate(const bt_sbc_t *s, int nch, int sf[2][8], int bits[2][8])
{
    int bitneed[2][8];
    for (int ch = 0; ch < nch; ch++)
        for (int sb = 0; sb < 8; sb++) {
            if (s->alloc == SBC_ALLOC_SNR)
                bitneed[ch][sb] = sf[ch][sb];
            else if (sf[ch][sb] == 0)
                bitneed[ch][sb] = -5;
            else {
                int loud = sf[ch][sb] - offset8[s->freq][sb];
                bitneed[ch][sb] = loud > 0 ? loud / 2 : loud;
            }
        }
    int groups = (s->mode == SBC_MODE_STEREO || s->mode == SBC_MODE_JOINT) ? 1 : nch;
    for (int g = 0; g < groups; g++) {
        int c0 = groups == 1 ? 0 : g, c1 = groups == 1 ? nch - 1 : g;
        int maxneed = 0;
        for (int ch = c0; ch <= c1; ch++)
            for (int sb = 0; sb < 8; sb++)
                if (bitneed[ch][sb] > maxneed)
                    maxneed = bitneed[ch][sb];
        int bitcount = 0, slicecount = 0, bitslice = maxneed + 1;
        do {
            bitslice--;
            bitcount += slicecount;
            slicecount = 0;
            for (int ch = c0; ch <= c1; ch++)
                for (int sb = 0; sb < 8; sb++) {
                    if (bitneed[ch][sb] > bitslice + 1 && bitneed[ch][sb] < bitslice + 16)
                        slicecount++;
                    else if (bitneed[ch][sb] == bitslice + 1)
                        slicecount += 2;
                }
        } while (bitcount + slicecount < s->bitpool);
        if (bitcount + slicecount == s->bitpool) {
            bitcount += slicecount;
            bitslice--;
        }
        for (int ch = c0; ch <= c1; ch++)
            for (int sb = 0; sb < 8; sb++) {
                if (bitneed[ch][sb] < bitslice + 2)
                    bits[ch][sb] = 0;
                else
                    bits[ch][sb] = CZ_MIN(bitneed[ch][sb] - bitslice, 16);
            }
        int ch = c0, sb = 0;
        while (bitcount < s->bitpool && sb < 8) {
            if (bits[ch][sb] >= 2 && bits[ch][sb] < 16) {
                bits[ch][sb]++;
                bitcount++;
            } else if (bitneed[ch][sb] == bitslice + 1 && s->bitpool > bitcount + 1) {
                bits[ch][sb] = 2;
                bitcount += 2;
            }
            if (ch == c1) { ch = c0; sb++; } else ch++;
        }
        ch = c0; sb = 0;
        while (bitcount < s->bitpool && sb < 8) {
            if (bits[ch][sb] < 16) {
                bits[ch][sb]++;
                bitcount++;
            }
            if (ch == c1) { ch = c0; sb++; } else ch++;
        }
    }
}

/* ---- bit writer + CRC ------------------------------------------------------------- */
typedef struct { u8 *p; size_t bit; } bw_t;
static void putbits(bw_t *w, u32 v, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        u8 *b = w->p + w->bit / 8;
        int sh = 7 - (int)(w->bit % 8);
        if (sh == 7)
            *b = 0;
        *b |= (u8)(((v >> i) & 1u) << sh);
        w->bit++;
    }
}

static u8 crc8_bits(const u8 *data, size_t bits, u8 crc)
{
    for (size_t i = 0; i < bits; i++) {
        int bit = (data[i / 8] >> (7 - i % 8)) & 1;
        int top = (crc >> 7) & 1;
        crc = (u8)(crc << 1);
        if (top ^ bit)
            crc ^= 0x1D;
    }
    return crc;
}

static int scale_factor(float maxabs)
{
    int sf = 0;
    while (sf < 15 && maxabs >= (float)(2u << sf))
        sf++;
    return sf;
}

/* Encode one frame from blocks*8 interleaved frames. Returns bytes written. */
int bt_sbc_encode(bt_sbc_t *s, const i16 *pcm, u8 *out)
{
    int nch = bt_sbc_channels(s), nb = s->blocks;
    float sb[16][2][8];
    /* analysis filterbank */
    for (int blk = 0; blk < nb; blk++)
        for (int ch = 0; ch < nch; ch++) {
            float *x = s->x[ch];
            memmove(x + 8, x, 72 * sizeof(float));
            for (int i = 7; i >= 0; i--)
                x[i] = (float)pcm[(blk * 8 + (7 - i)) * nch + ch];
            float y[16];
            for (int i = 0; i < 16; i++) {
                float acc = 0;
                for (int k = 0; k < 5; k++)
                    acc += proto8[i + 16 * k] * x[i + 16 * k];
                y[i] = acc;
            }
            for (int i = 0; i < 8; i++) {
                float acc = 0;
                for (int k = 0; k < 16; k++)
                    acc += s->m[i][k] * y[k];
                sb[blk][ch][i] = acc;
            }
        }
    /* scale factors (+ joint stereo decision) */
    int sf[2][8], join[8] = { 0 };
    for (int ch = 0; ch < nch; ch++)
        for (int i = 0; i < 8; i++) {
            float m = 0;
            for (int blk = 0; blk < nb; blk++) {
                float v = sb[blk][ch][i] < 0 ? -sb[blk][ch][i] : sb[blk][ch][i];
                if (v > m)
                    m = v;
            }
            sf[ch][i] = scale_factor(m);
        }
    if (s->mode == SBC_MODE_JOINT) {
        for (int i = 0; i < 7; i++) {
            float mm = 0, ms = 0;
            for (int blk = 0; blk < nb; blk++) {
                float a = (sb[blk][0][i] + sb[blk][1][i]) * 0.5f;
                float d = (sb[blk][0][i] - sb[blk][1][i]) * 0.5f;
                if (a < 0) a = -a;
                if (d < 0) d = -d;
                if (a > mm) mm = a;
                if (d > ms) ms = d;
            }
            int sfm = scale_factor(mm), sfs = scale_factor(ms);
            if (sfm + sfs < sf[0][i] + sf[1][i]) {
                join[i] = 1;
                sf[0][i] = sfm;
                sf[1][i] = sfs;
                for (int blk = 0; blk < nb; blk++) {
                    float l = sb[blk][0][i], r = sb[blk][1][i];
                    sb[blk][0][i] = (l + r) * 0.5f;
                    sb[blk][1][i] = (l - r) * 0.5f;
                }
            }
        }
    }
    int bits[2][8];
    allocate(s, nch, sf, bits);
    /* pack */
    out[0] = 0x9C;
    out[1] = (u8)(s->freq << 6 | ((nb / 4 - 1) << 4) | s->mode << 2 | (s->alloc ? 2 : 0) | 1);
    out[2] = (u8)s->bitpool;
    out[3] = 0;
    bw_t w = { out, 32 };
    if (s->mode == SBC_MODE_JOINT)
        for (int i = 0; i < 8; i++)
            putbits(&w, (u32)join[i], 1);
    for (int ch = 0; ch < nch; ch++)
        for (int i = 0; i < 8; i++)
            putbits(&w, (u32)sf[ch][i], 4);
    size_t crc_bits = w.bit - 32;
    u8 crc = crc8_bits(out + 1, 16, 0x0F);
    out[3] = crc8_bits(out + 4, crc_bits, crc);
    for (int blk = 0; blk < nb; blk++)
        for (int ch = 0; ch < nch; ch++)
            for (int i = 0; i < 8; i++) {
                if (!bits[ch][i])
                    continue;
                u32 levels = (1u << bits[ch][i]) - 1;
                float scale = (float)(2u << sf[ch][i]);
                float v = (sb[blk][ch][i] / scale + 1.0f) * (float)levels * 0.5f;
                int q = (int)v;
                if (q < 0) q = 0;
                if ((u32)q >= levels) q = (int)levels - 1 > 0 ? (int)levels - 1 : 0;
                putbits(&w, (u32)q, bits[ch][i]);
            }
    size_t len = bt_sbc_frame_len(s);
    while (w.bit < len * 8)
        putbits(&w, 0, 1);
    return (int)len;
}
