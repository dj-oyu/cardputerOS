# Requests from the audio hardware review (Dec 2026)

## soc: verify the PLLD_PER rate the clock manager assumes (low priority, no change needed in QEMU)
`drivers/soc/soc_priv.h:40` hard-codes `SOC_PLLD_HZ 500000000u`, and `cz_clk_set(CZ_CM_PCM, ...)` relies on it.
The audio bit clock is 32 x rate (1.536 MHz at 48 kHz, PLLD/325.52, MASH-1) and is also the ES8389's MCLK.
If the CM0 firmware ever runs PLLD_PER at another rate, every sample rate moves by the same ratio. The pitch
would be wrong, and the codec could fail to reach its normal state because its coefficient row no longer fits.
500 MHz is the BCM2837 firmware default (Linux `plld_per`). Please confirm it once on the device, for example by
reading `A2W_PLLD_PER` and `CM_PLLD` and logging the derived rate at boot. Another way is to measure GPIO18 during
`audio tone 440 3000`; it must be 1.536 MHz.

Reviewed and found correct for audio: CM_PCMCTL/DIV offsets 0x98/0x9C, password, ENAB sequencing, PLLD src 6,
MASH-1 with DIVI >= 2, the PLLD-over-OSC tie break (less jitter than OSC/12.5), DREQ 2 = PCM TX,
`CZ_PERIPH_BUS(0x203004)` = 0x7E203004, the DMA pool mapped Normal-NC with the 0xC0000000 bus alias, and
cyclic CBs with INTEN acked without stopping the channel.

## soc (repeat of docs/requests/audio.md)
`u32 cz_dma_remaining(int ch)` (TXFR_LEN of the current CB), so `bcm_pcm.c` stops reading the DMA
registers directly.
