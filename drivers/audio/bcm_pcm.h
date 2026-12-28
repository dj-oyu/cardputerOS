/* BCM2835 PCM/I2S block as I2S clock master with cyclic TX DMA (private). */
#pragma once
#include <cz/types.h>

/* Default bit clocks per frame: 32 (2 x 16-bit slots) is what the vendor
 * Linux stack runs for S16_LE (bcm2835-i2s frame = 2 * sample width, es8389
 * sysclk = channels * width * rate); 64 (2 x 32-bit slots) also has codec
 * coefficient rows.  Changeable at run time with `audio bclk`. */
#ifndef CZ_AUDIO_BCLK_FS
#define CZ_AUDIO_BCLK_FS 32
#endif
#define PCM_PERIODS       4          /* DMA control blocks in the loop        */
#define PCM_PERIOD_FRAMES 2048       /* 42.7 ms @ 48 kHz                       */

int    pcm_init(void);               /* DMA channel, buffers, IRQ (once)       */
/* clock + PCM + DMA playing silence; fs = bit clocks per frame (32 or 64) */
int    pcm_start(u32 rate, u32 fs);
void   pcm_stop(void);               /* DMA, PCM block and clock off           */
bool   pcm_running(void);
u32    pcm_rate(void);
/* Queue stereo S16 frames (blocking while all periods are full).  If
 * downmix, L and R are replaced by (L+R)/2.  Returns frames or -CZ_E*. */
int    pcm_write(const i16 *frames, size_t n, bool downmix);
size_t pcm_queued(void);             /* frames not yet played                  */
size_t pcm_flush(i16 *save, size_t cap);   /* drop the queue, see bcm_pcm.c */
void   pcm_drain(void);              /* pad the partial period, wait played    */
void   pcm_set_streaming(bool on);   /* underrun accounting only while on      */
u32    pcm_underruns(void);
/* Capture (stereo S16 frames as the codec sends them).  RX has its own DMA ring and runs
 * only between pcm_rx_start() and pcm_rx_stop(); it survives a pcm_stop() / pcm_start()
 * (rate change) with a gap.  The channel is allocated on the first start. */
#define PCM_RX_PERIODS       8
#define PCM_RX_PERIOD_FRAMES 1024
int    pcm_rx_start(void);
void   pcm_rx_stop(void);
int    pcm_rx_read(i16 *left, size_t n, int timeout_ms);   /* the left channel; 0 on timeout */
u32    pcm_rx_overruns(void);
void pcm_rx_quiet(bool on);        /* read silence while the codec restarts */
/* debug snapshot (shell `audio codec`) */
typedef struct { u32 cs, mode, txc, dreq, clk_hz, fs; int dma_ch; bool irq; } pcm_regs_t;
void   pcm_get_regs(pcm_regs_t *r);
