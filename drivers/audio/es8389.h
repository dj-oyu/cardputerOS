/* Everest ES8389 codec (I2C1 @0x10) - private driver interface.
 * Register sequences follow M5Stack's vendor driver
 * tools/cache/ref/m5stack-linux-dtoverlays/modules/es8389-1.0/es8389_m5stack.c
 * (es8389_init, set_bias_level ON/STANDBY, mute_stream, hw_params).       */
#pragma once
#include <cz/types.h>

/* registers (subset of es8389.h) */
#define ES8389_RESET            0x00
#define ES8389_MASTER_MODE      0x01
#define ES8389_MASTER_CLK       0x02
#define ES8389_CLK_OFF1         0x03
#define ES8389_CLK_DIV1         0x04
#define ES8389_CLK_MUL          0x05
#define ES8389_CLK_MUX1         0x06
#define ES8389_CLK_MUX2         0x07
#define ES8389_CLK_CTL1         0x08
#define ES8389_CLK_CTL2         0x09
#define ES8389_CLK_CTL3         0x0A
#define ES8389_SCLK_DIV         0x0B
#define ES8389_LRCK_DIV1        0x0C
#define ES8389_LRCK_DIV2        0x0D
#define ES8389_CLK_OFF2         0x0E
#define ES8389_OSC_CLK          0x0F
#define ES8389_CSM_JUMP         0x10
#define ES8389_CLK_DIV2         0x11
#define ES8389_SYSTEM12         0x12
#define ES8389_SYSTEM13         0x13
#define ES8389_SYSTEM14         0x14
#define ES8389_SYSTEM15         0x15
#define ES8389_SYSTEM16         0x16
#define ES8389_SYSTEM17         0x17
#define ES8389_SYSTEM18         0x18
#define ES8389_SYSTEM19         0x19
#define ES8389_SYSTEM1A         0x1A
#define ES8389_SYSTEM1B         0x1B
#define ES8389_SYSTEM1C         0x1C
#define ES8389_ADC_FORMAT_MUTE  0x20
#define ES8389_ADC_OSR          0x21
#define ES8389_ADC_DSP          0x22
#define ES8389_ADC_MODE         0x23
#define ES8389_ADC_HPF1         0x24
#define ES8389_ADC_HPF2         0x25
#define ES8389_OSR_VOL          0x26
#define ES8389_ADCL_VOL         0x27
#define ES8389_ADCR_VOL         0x28
#define ES8389_ADC_MUTE         0x2F
#define ES8389_SYSTEM30         0x30
#define ES8389_DAC_FORMAT_MUTE  0x40
#define ES8389_DAC_DSM_OSR      0x41
#define ES8389_DAC_DSP_OSR      0x42
#define ES8389_DAC_MISC         0x43
#define ES8389_DAC_MIX          0x44
#define ES8389_DAC_INV          0x45
#define ES8389_DACL_VOL         0x46
#define ES8389_DACR_VOL         0x47
#define ES8389_DAC_RAMP         0x49
#define ES8389_SYSTEM4C         0x4C
#define ES8389_DAC_RESET        0x4D
#define ES8389_VMID             0x60
#define ES8389_ANA_CTL1         0x61
#define ES8389_ANA_VSEL         0x62
#define ES8389_ANA_CTL2         0x63
#define ES8389_ADC_EN           0x64
#define ES8389_HPSW             0x69
#define ES8389_LOW_POWER1       0x6B
#define ES8389_DMIC_EN          0x6D
#define ES8389_PGA_SW           0x6E
#define ES8389_MOD_SW1          0x6F
#define ES8389_MOD_SW2          0x70
#define ES8389_MIC1_GAIN        0x72
#define ES8389_MIC2_GAIN        0x73
#define ES8389_CHIP_MISC        0xF0
#define ES8389_CSM_STATE1       0xF1
#define ES8389_PULL_DOWN        0xF2
#define ES8389_ISO_CTL          0xF3
#define ES8389_CHIP_ID0         0xFD
#define ES8389_CHIP_ID1         0xFE

#define ES8389_STATE_MASK       0x1F    /* CSM_STATE1[4:0]; [7:6] = LRCKCNT_FSEL (0xC0 at 96 kHz) */
#define ES8389_STATE_ON         13      /* CSM state "Normal"  (datasheet reg 0xF1) */
#define ES8389_STATE_STANDBY    7       /* CSM state "Standby" */
#define ES8389_DAC_VOL_0DB      0xBF    /* -95.5 dB + 0.5 dB * reg */
#define ES8389_ADC_VOL_0DB      0xBF    /* the same scale */
/* MIC1/2_GAIN[6:4], the vendor driver's "PGAL / PGAR Select" */
#define ES8389_PGAL_LINE1P      5
#define ES8389_PGAL_LINE2P      6
#define ES8389_PGAR_LINE2N      5
#define ES8389_PGAR_LINE1N      6

int  es8389_probe(u8 *id0, u8 *id1);          /* 0 if the codec ACKs          */
int  es8389_init(void);                       /* vendor init + standby        */
/* Clock/format for `rate` with the codec MCLK taken from SCLK = fs_ratio*rate
 * (fs_ratio = BCLK per frame, 32 or 64; vendor rows: 8k/16k/44.1k/48k at both,
 * 96k at 64 only).  Returns -CZ_EINVAL if there is no row for (fs_ratio, rate). */
int  es8389_hw_params(u32 rate, u32 fs_ratio);
bool es8389_rate_supported(u32 rate, u32 fs_ratio);
int  es8389_power_on(void);                   /* bias ON (needs SCLK running, sleeps 70 ms) */
int  es8389_standby(void);                    /* bias STANDBY (sleeps ~80 ms)  */
int  es8389_mute(bool mute);                  /* DAC soft mute (unmute re-powers CSM if needed) */
int  es8389_set_volume(int percent);          /* 0..100 -> DAC volume, 0 = mute */
/* ADC on: LIN1 / RIN1 (line 1, the built-in microphone) or LIN2 / RIN2 (line 2, the
 * headset's); the signal is on the left channel.  gain: the PGA, 0..42 dB in 3 dB steps.
 * es8389_power_on() has to have run; es8389_mic_off() mutes the ADC again. */
int  es8389_mic_on(int line, int gain_db);
int  es8389_mic_off(void);
int  es8389_shutdown(void);                   /* deep power off (needs es8389_init again) */
int  es8389_read(u8 reg, u8 *val);
int  es8389_write(u8 reg, u8 val);            /* debug (shell `audio reg`) */
