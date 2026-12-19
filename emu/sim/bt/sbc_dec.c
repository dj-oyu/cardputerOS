/* Minimal SBC decoder (A2DP spec 12.6) for the simulated headphones: verifies
 * the guest's SBC stream (sync word, CRC) and turns it back into PCM so the
 * bridge can play Bluetooth audio on the host.  8 subbands only (what every
 * A2DP source uses); 4-subband frames are reported as errors.  Plain C99,
 * no libm (cosines of multiples of pi/16 come from a table). */
#include <stdint.h>
#include <stddef.h>
#include <string.h>

static const double proto8[80] = {
     0.00000000E+00,  1.56575398E-04,  3.43256425E-04,  5.54620202E-04,
     8.23919506E-04,  1.13992507E-03,  1.47640169E-03,  1.78371725E-03,
     2.01182542E-03,  2.10371989E-03,  1.99454554E-03,  1.61656283E-03,
     9.02154502E-04, -1.78805361E-04, -1.64973098E-03, -3.49717454E-03,
     5.65949473E-03,  8.02941163E-03,  1.04584443E-02,  1.27472335E-02,
     1.46525263E-02,  1.59045603E-02,  1.62208471E-02,  1.53184106E-02,
     1.29371806E-02,  8.85757540E-03,  2.92408442E-03, -4.91578024E-03,
    -1.46404076E-02, -2.61098752E-02, -3.90751381E-02, -5.31873032E-02,
     6.79989431E-02,  8.29847578E-02,  9.75753918E-02,  1.11196689E-01,
     1.23264548E-01,  1.33264415E-01,  1.40753505E-01,  1.45389847E-01,
     1.46955068E-01,  1.45389847E-01,  1.40753505E-01,  1.33264415E-01,
     1.23264548E-01,  1.11196689E-01,  9.75753918E-02,  8.29847578E-02,
    -6.79989431E-02, -5.31873032E-02, -3.90751381E-02, -2.61098752E-02,
    -1.46404076E-02, -4.91578024E-03,  2.92408442E-03,  8.85757540E-03,
     1.29371806E-02,  1.53184106E-02,  1.62208471E-02,  1.59045603E-02,
     1.46525263E-02,  1.27472335E-02,  1.04584443E-02,  8.02941163E-03,
    -5.65949473E-03, -3.49717454E-03, -1.64973098E-03, -1.78805361E-04,
     9.02154502E-04,  1.61656283E-03,  1.99454554E-03,  2.10371989E-03,
     2.01182542E-03,  1.78371725E-03,  1.47640169E-03,  1.13992507E-03,
     8.23919506E-04,  5.54620202E-04,  3.43256425E-04,  1.56575398E-04,
};

static const int offset8[4][8] = {
    { -2, 0, 0, 0, 0, 0, 0, 1 }, { -3, 0, 0, 0, 0, 0, 1, 2 },
    { -4, 0, 0, 0, 0, 0, 1, 2 }, { -4, 0, 0, 0, 0, 0, 1, 2 },
};

/* cos(n * pi / 16) */
static double cos16(int n)
{
    static const double q[9] = { 1.0, 0.98078528040323043, 0.92387953251128674, 0.83146961230254524,
                                 0.70710678118654757, 0.55557023301960218, 0.38268343236508984,
                                 0.19509032201612833, 0.0 };
    n %= 32;
    if (n < 0)
        n += 32;
    if (n <= 8) return q[n];
    if (n <= 16) return -q[16 - n];
    if (n <= 24) return -q[n - 16];
    return q[32 - n];
}

static uint8_t crc8(const uint8_t *data, size_t bits)
{
    uint8_t crc = 0x0F;
    for (size_t i = 0; i < bits; i++) {
        int bit = (data[i / 8] >> (7 - i % 8)) & 1;
        int top = (crc >> 7) & 1;
        crc = (uint8_t)(crc << 1);
        if (top ^ bit)
            crc ^= 0x1D;
    }
    return crc;
}

typedef struct { const uint8_t *p; size_t len, bit; int err; } br_t;
static unsigned getbits(br_t *b, int n)
{
    unsigned v = 0;
    for (int i = 0; i < n; i++) {
        if (b->bit / 8 >= b->len) {
            b->err = 1;
            return 0;
        }
        v = (v << 1) | ((b->p[b->bit / 8] >> (7 - b->bit % 8)) & 1u);
        b->bit++;
    }
    return v;
}

static double V[2][160];

/* Decode one frame. pcm gets blocks*8 interleaved frames. Returns 0 or -1. */
int sim_sbc_decode(const uint8_t *f, size_t len, int16_t *pcm, int *frames, int *rate, int *channels,
                   int *bitpool_out, size_t *consumed)
{
    static const int rates[4] = { 16000, 32000, 44100, 48000 };
    if (len < 4 || f[0] != 0x9C)
        return -1;
    int fs = f[1] >> 6, blocks = 4 * (((f[1] >> 4) & 3) + 1), mode = (f[1] >> 2) & 3;
    int snr = (f[1] >> 1) & 1, nsb = (f[1] & 1) ? 8 : 4, bitpool = f[2];
    int nch = mode == 0 ? 1 : 2;
    if (nsb != 8)
        return -1;
    size_t flen = 4 + (size_t)(4 * nsb * nch) / 8;
    if (mode == 0 || mode == 1)
        flen += ((size_t)blocks * nch * bitpool + 7) / 8;
    else if (mode == 2)
        flen += ((size_t)blocks * bitpool + 7) / 8;
    else
        flen += ((size_t)nsb + (size_t)blocks * bitpool + 7) / 8;
    if (flen > len)
        return -1;
    br_t b = { f, flen, 32, 0 };
    int join[8] = { 0 }, sf[2][8], bits[2][8];
    if (mode == 3)
        for (int sb = 0; sb < nsb; sb++)
            join[sb] = (int)getbits(&b, 1);
    for (int ch = 0; ch < nch; ch++)
        for (int sb = 0; sb < nsb; sb++)
            sf[ch][sb] = (int)getbits(&b, 4);
    /* CRC over header bytes 1..2 + join + scale factors */
    {
        uint8_t tmp[40];
        size_t nbits = 16 + (mode == 3 ? (size_t)nsb : 0) + (size_t)(4 * nsb * nch);
        tmp[0] = f[1];
        tmp[1] = f[2];
        memcpy(tmp + 2, f + 4, (nbits - 16 + 7) / 8);
        if (crc8(tmp, nbits) != f[3])
            return -1;
    }
    /* bit allocation */
    int bitneed[2][8];
    for (int ch = 0; ch < nch; ch++)
        for (int sb = 0; sb < nsb; sb++) {
            if (snr)
                bitneed[ch][sb] = sf[ch][sb];
            else if (sf[ch][sb] == 0)
                bitneed[ch][sb] = -5;
            else {
                int loud = sf[ch][sb] - offset8[fs][sb];
                bitneed[ch][sb] = loud > 0 ? loud / 2 : loud;
            }
        }
    int groups = (mode == 2 || mode == 3) ? 1 : nch;
    for (int g = 0; g < groups; g++) {
        int c0 = groups == 1 ? 0 : g, c1 = groups == 1 ? nch - 1 : g;
        int maxneed = 0;
        for (int ch = c0; ch <= c1; ch++)
            for (int sb = 0; sb < nsb; sb++)
                if (bitneed[ch][sb] > maxneed)
                    maxneed = bitneed[ch][sb];
        int bitcount = 0, slicecount = 0, bitslice = maxneed + 1;
        do {
            bitslice--;
            bitcount += slicecount;
            slicecount = 0;
            for (int ch = c0; ch <= c1; ch++)
                for (int sb = 0; sb < nsb; sb++) {
                    if (bitneed[ch][sb] > bitslice + 1 && bitneed[ch][sb] < bitslice + 16)
                        slicecount++;
                    else if (bitneed[ch][sb] == bitslice + 1)
                        slicecount += 2;
                }
        } while (bitcount + slicecount < bitpool);
        if (bitcount + slicecount == bitpool) {
            bitcount += slicecount;
            bitslice--;
        }
        for (int ch = c0; ch <= c1; ch++)
            for (int sb = 0; sb < nsb; sb++) {
                if (bitneed[ch][sb] < bitslice + 2)
                    bits[ch][sb] = 0;
                else {
                    bits[ch][sb] = bitneed[ch][sb] - bitslice;
                    if (bits[ch][sb] > 16)
                        bits[ch][sb] = 16;
                }
            }
        int ch = c0, sb = 0;
        while (bitcount < bitpool && sb < nsb) {
            if (bits[ch][sb] >= 2 && bits[ch][sb] < 16) {
                bits[ch][sb]++;
                bitcount++;
            } else if (bitneed[ch][sb] == bitslice + 1 && bitpool > bitcount + 1) {
                bits[ch][sb] = 2;
                bitcount += 2;
            }
            if (ch == c1) { ch = c0; sb++; } else ch++;
        }
        ch = c0; sb = 0;
        while (bitcount < bitpool && sb < nsb) {
            if (bits[ch][sb] < 16) {
                bits[ch][sb]++;
                bitcount++;
            }
            if (ch == c1) { ch = c0; sb++; } else ch++;
        }
    }
    /* samples */
    double s[16][2][8];
    for (int blk = 0; blk < blocks; blk++)
        for (int ch = 0; ch < nch; ch++)
            for (int sb = 0; sb < nsb; sb++) {
                if (!bits[ch][sb]) {
                    s[blk][ch][sb] = 0;
                    continue;
                }
                unsigned q = getbits(&b, bits[ch][sb]);
                double levels = (double)((1u << bits[ch][sb]) - 1);
                double scale = (double)(1u << (sf[ch][sb] + 1));
                s[blk][ch][sb] = scale * ((q * 2.0 + 1.0) / levels - 1.0);
            }
    if (b.err)
        return -1;
    if (mode == 3)
        for (int blk = 0; blk < blocks; blk++)
            for (int sb = 0; sb < nsb; sb++)
                if (join[sb]) {
                    double m = s[blk][0][sb], d = s[blk][1][sb];
                    s[blk][0][sb] = m + d;
                    s[blk][1][sb] = m - d;
                }
    /* synthesis filterbank */
    for (int blk = 0; blk < blocks; blk++)
        for (int ch = 0; ch < nch; ch++) {
            double *v = V[ch];
            memmove(v + 16, v, 144 * sizeof(double));
            for (int k = 0; k < 16; k++) {
                double acc = 0;
                for (int i = 0; i < 8; i++)
                    acc += cos16((2 * i + 1) * (k + 4)) * s[blk][ch][i];
                v[k] = acc;
            }
            for (int j = 0; j < 8; j++) {
                double acc = 0;
                for (int i = 0; i < 5; i++) {
                    acc += v[i * 32 + j] * proto8[i * 16 + j] * -8.0;
                    acc += v[i * 32 + j + 24] * proto8[i * 16 + j + 8] * -8.0;
                }
                long x = (long)(acc >= 0 ? acc + 0.5 : acc - 0.5);
                if (x > 32767) x = 32767;
                if (x < -32768) x = -32768;
                pcm[(blk * 8 + j) * nch + ch] = (int16_t)x;
            }
        }
    *frames = blocks * 8;
    *rate = rates[fs];
    *channels = nch;
    *bitpool_out = bitpool;
    *consumed = flen;
    return 0;
}
