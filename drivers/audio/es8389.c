/* Everest ES8389 codec driver (hardware only, I2C1 @0x10).
 *
 * The register sequences are those of M5Stack's vendor Linux driver
 * (modules/es8389-1.0/es8389_m5stack.c), which is what the Cardputer Zero
 * ships with.  Board facts (cardputerzero-v5-overlay.dts "sound" node):
 *   - the codec is I2S slave (SoC is bit + frame clock master), format I2S;
 *   - no "everest,mclk-src" property -> the vendor driver selects
 *     ES8389_SCLK_PIN as the MCLK source (MASTER_CLK[7:6] = 01: CSM and
 *     filter clocks from SCLK, datasheet reg 0x02) and computes
 *     sysclk = ch*width*rate.  The 12.288 MHz "fixed-clock" in the DT is only
 *     a dummy for the clk API (its clk_prepare_enable is commented out, and
 *     there is no 12288000/44100 row): the PCM block has no MCLK pin.  So the
 *     codec runs from BCLK and we pick the coefficient row for
 *     mclk = fs_ratio * rate: 32 fs (S16_LE on the vendor image) by default.
 *     44.1 kHz therefore needs no 12.288 MHz ratio: BCLK = 1.4112 MHz.
 *   - datasheet (DC characteristics, note 2): enter low power through the
 *     registers first, then stop the input clock -> standby runs with BCLK on.
 *   - DAC outputs HPOL/HPOR drive the headphone jack; the speaker amplifier
 *     (enable GPIO24) is fed from HPOL only.
 *   - LIN1/RIN1 <- the built-in microphone, LIN2/RIN2 <- the headset's (4-pole
 *     jack, through the CTIA / OMTP switch on the IO expander).  The DT picks
 *     "Line 1P/1N" without and "Line 2P/2N" with headphones plugged in. */
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/board.h>
#include <cz/audio_util.h>
#include "es8389.h"
#include "audio_priv.h"

#define ADDR CZ_I2C_ADDR_ES8389

static int seq_err;          /* first error of the running sequence */
static int cur_volume = 50;
static bool cur_mute = true;

static void w(u8 reg, u8 val)
{
    int r = cz_i2c_reg_write8(ADDR, reg, val);
    if (r < 0 && !seq_err)
        seq_err = r;
}

int es8389_read(u8 reg, u8 *val)
{
    return cz_i2c_reg_read8(ADDR, reg, val);
}

int es8389_write(u8 reg, u8 val)
{
    return cz_i2c_reg_write8(ADDR, reg, val);
}

static void upd(u8 reg, u8 mask, u8 val)
{
    u8 v = 0;
    int r = cz_i2c_reg_read8(ADDR, reg, &v);
    if (r < 0) {
        if (!seq_err)
            seq_err = r;
        return;
    }
    u8 nv = (u8)((v & ~mask) | (val & mask));
    if (nv != v)
        w(reg, nv);
}

static int seq_end(const char *what)
{
    int r = seq_err;
    seq_err = 0;
    if (r < 0)
        CZ_LOGE(AUDIO_TAG, "es8389 %s: i2c error %d", what, r);
    return r;
}

int es8389_probe(u8 *id0, u8 *id1)
{
    int r = cz_i2c_reg_read8(ADDR, ES8389_CHIP_ID0, id0);
    if (r == 0)
        r = cz_i2c_reg_read8(ADDR, ES8389_CHIP_ID1, id1);
    return r;
}

/* es8389_init() + DT defaults + set_bias_level(STANDBY) of the vendor probe */
int es8389_init(void)
{
    seq_err = 0;
    w(ES8389_ISO_CTL, 0x00);
    w(ES8389_RESET, 0x7E);
    w(ES8389_ISO_CTL, 0x38);
    w(ES8389_ADC_HPF1, 0x64);
    w(ES8389_ADC_HPF2, 0x04);
    w(ES8389_DAC_INV, 0x03);

    w(ES8389_VMID, 0x2A);
    w(ES8389_ANA_CTL1, 0xC9);
    w(ES8389_ANA_VSEL, 0x4F);
    w(ES8389_ANA_CTL2, 0x06);
    w(ES8389_LOW_POWER1, 0x00);
    w(ES8389_DMIC_EN, 0x16);

    w(ES8389_PGA_SW, 0xAA);
    w(ES8389_MOD_SW1, 0x66);
    w(ES8389_MOD_SW2, 0x99);
    w(ES8389_ADC_MODE, 0x00);                    /* TDM off */
    upd(ES8389_DMIC_EN, 0xC0, 0x00);             /* analog mic */
    upd(ES8389_ADC_MODE, 0x03, 0x00);

    upd(ES8389_MIC1_GAIN, 0x70, 0x10);           /* MIC_DEFAULT */
    upd(ES8389_MIC2_GAIN, 0x70, 0x10);
    w(ES8389_CSM_JUMP, 0xC4);
    w(ES8389_MASTER_MODE, 0x08);                 /* slave */
    w(ES8389_CSM_STATE1, 0x00);
    w(ES8389_SYSTEM12, 0x01);
    w(ES8389_SYSTEM13, 0x01);
    w(ES8389_SYSTEM14, 0x01);
    w(ES8389_SYSTEM15, 0x01);
    w(ES8389_SYSTEM16, 0x35);
    w(ES8389_SYSTEM17, 0x09);
    w(ES8389_SYSTEM18, 0x91);
    w(ES8389_SYSTEM19, 0x28);
    w(ES8389_SYSTEM1A, 0x01);
    w(ES8389_SYSTEM1B, 0x01);
    w(ES8389_SYSTEM1C, 0x11);

    w(ES8389_CHIP_MISC, 0x13);
    w(ES8389_MASTER_CLK, 0x00);
    w(ES8389_CLK_DIV1, 0x00);
    w(ES8389_CLK_MUL, 0x10);
    w(ES8389_CLK_MUX1, 0x00);
    w(ES8389_CLK_MUX2, 0xC0);
    w(ES8389_CLK_CTL1, 0x00);
    w(ES8389_CLK_CTL2, 0xC0);
    w(ES8389_CLK_CTL3, 0x80);
    w(ES8389_SCLK_DIV, 0x04);
    w(ES8389_LRCK_DIV1, 0x01);
    w(ES8389_LRCK_DIV2, 0x00);
    w(ES8389_OSC_CLK, 0x00);
    w(ES8389_ADC_OSR, 0x1F);
    w(ES8389_ADC_DSP, 0x7F);
    w(ES8389_ADC_MUTE, 0xC0);
    w(ES8389_SYSTEM30, 0xF4);
    w(ES8389_DAC_DSM_OSR, 0x7F);
    w(ES8389_DAC_DSP_OSR, 0x7F);
    w(ES8389_DAC_MISC, 0x10);
    w(ES8389_DAC_RAMP, 0x0F);
    w(ES8389_SYSTEM4C, 0xC0);
    w(ES8389_RESET, 0x00);
    w(ES8389_CLK_OFF1, 0xC1);
    w(ES8389_RESET, 0x01);
    w(ES8389_DAC_RESET, 0x02);

    upd(ES8389_ADC_FORMAT_MUTE, 0x03, 0x03);     /* muted */
    upd(ES8389_DAC_FORMAT_MUTE, 0x03, 0x03);
    cur_mute = true;

    /* DT: snd_def-ADCL/ADCR_PGA_Volume = 8 */
    upd(ES8389_MIC1_GAIN, 0x0F, 0x08);
    upd(ES8389_MIC2_GAIN, 0x0F, 0x08);

    /* set_dai_fmt: I2S, codec is clock consumer (MASTER_MODE bit0 stays 0) */
    upd(ES8389_ADC_FORMAT_MUTE, 0x1C, 0x00);
    upd(ES8389_DAC_FORMAT_MUTE, 0x1C, 0x00);
    int r = seq_end("init");
    if (r < 0)
        return r;
    return es8389_standby();
}

/* coefficient rows of the vendor table for mclk = fs * rate (SCLK as MCLK).
 * Order: 04 05 06 07 08 09 0A 0F 11 21 22 26 30 41 42 43 F0 F1 16 18 19 */
static const struct {
    u16 fs;
    u32 rate;
    u8  r[21];
} coeffs[] = {
    {  32,   8000, { 0x00, 0x57, 0x84, 0xD0, 0x03, 0xC1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07 } },
    {  64,   8000, { 0x00, 0x4D, 0x24, 0xC0, 0x03, 0xD1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07 } },
    {  32,  16000, { 0x00, 0x55, 0x84, 0xD0, 0x01, 0xC1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E } },
    {  64,  16000, { 0x00, 0x45, 0x24, 0xC0, 0x01, 0xD1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E } },
    {  32,  44100, { 0x00, 0x45, 0xA4, 0xD0, 0x10, 0xD1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28 } },
    {  64,  44100, { 0x00, 0x51, 0x00, 0xC0, 0x10, 0xC1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28 } },
    {  32,  48000, { 0x00, 0x45, 0xA4, 0xD0, 0x10, 0xD1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28 } },
    {  64,  48000, { 0x00, 0x51, 0x04, 0xC0, 0x10, 0xC1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28 } },
    {  64,  96000, { 0x00, 0x41, 0x00, 0xD0, 0x10, 0xD1, 0x80, 0x00, 0x00, 0x9F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x80, 0x12, 0xC0, 0x35, 0x91, 0x28 } },
};

static int find_coeff(u32 rate, u32 fs)
{
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(coeffs); i++)
        if (coeffs[i].rate == rate && coeffs[i].fs == fs)
            return (int)i;
    return -1;
}

bool es8389_rate_supported(u32 rate, u32 fs_ratio) { return find_coeff(rate, fs_ratio) >= 0; }

int es8389_hw_params(u32 rate, u32 fs_ratio)
{
    int i = find_coeff(rate, fs_ratio);
    if (i < 0)
        return -CZ_EINVAL;
    const u8 *c = coeffs[i].r;
    seq_err = 0;
    upd(ES8389_ADC_FORMAT_MUTE, 0xE0, 3 << 5);   /* S16_LE */
    upd(ES8389_DAC_FORMAT_MUTE, 0xE0, 3 << 5);
    upd(ES8389_MASTER_CLK, 0x40, 0x40);          /* MCLK from the SCLK pin */
    w(ES8389_CLK_DIV1, c[0]);
    w(ES8389_CLK_MUL, c[1]);
    w(ES8389_CLK_MUX1, c[2]);
    w(ES8389_CLK_MUX2, c[3]);
    w(ES8389_CLK_CTL1, c[4]);
    w(ES8389_CLK_CTL2, c[5]);
    w(ES8389_CLK_CTL3, c[6]);
    upd(ES8389_OSC_CLK, 0xC0, c[7]);
    w(ES8389_CLK_DIV2, c[8]);
    w(ES8389_ADC_OSR, c[9]);
    w(ES8389_ADC_DSP, c[10]);
    w(ES8389_OSR_VOL, c[11]);
    upd(ES8389_SYSTEM30, 0xC0, c[12]);
    w(ES8389_DAC_DSM_OSR, c[13]);
    w(ES8389_DAC_DSP_OSR, c[14]);
    upd(ES8389_DAC_MISC, 0x81, c[15]);
    upd(ES8389_CHIP_MISC, 0x72, c[16]);
    w(ES8389_CSM_STATE1, c[17]);
    w(ES8389_SYSTEM16, c[18]);
    w(ES8389_SYSTEM18, c[19]);
    w(ES8389_SYSTEM19, c[20]);
    return seq_end("hw_params");
}

static void power_on_writes(void)
{
    upd(ES8389_HPSW, 0x20, 0x20);
    w(ES8389_ANA_CTL1, 0xD9);
    w(ES8389_ADC_EN, 0x8F);
    w(ES8389_CSM_JUMP, 0xE4);
    w(ES8389_RESET, 0x01);
    w(ES8389_CLK_OFF1, 0xC3);
}

int es8389_power_on(void)
{
    seq_err = 0;
    power_on_writes();
    upd(ES8389_ADC_HPF1, 0x0F, 0x0A);
    upd(ES8389_ADC_HPF2, 0x0F, 0x0A);
    cz_sleep_ms(71);
    w(ES8389_DAC_RESET, 0x00);
    return seq_end("power on");
}

int es8389_standby(void)
{
    seq_err = 0;
    upd(ES8389_ADC_HPF1, 0x0F, 0x04);
    upd(ES8389_ADC_HPF2, 0x0F, 0x04);
    w(ES8389_CSM_JUMP, 0xD4);
    cz_sleep_ms(71);
    w(ES8389_ANA_CTL1, 0x59);
    w(ES8389_ADC_EN, 0x00);
    w(ES8389_CLK_OFF1, 0x00);
    w(ES8389_RESET, 0x3E);
    upd(ES8389_DAC_INV, 0x80, 0x80);
    cz_sleep_ms(9);
    upd(ES8389_DAC_INV, 0x80, 0x00);
    return seq_end("standby");
}

static void apply_mute(void)
{
    bool m = cur_mute || cur_volume == 0;
    upd(ES8389_DAC_FORMAT_MUTE, 0x03, m ? 0x03 : 0x00);
}

int es8389_mute(bool mute)
{
    seq_err = 0;
    if (!mute) {
        u8 st = 0;
        /* vendor compares the whole register with 13; bits 7:6 are the state
         * time unit (hw_params writes 0xC0 at 96 kHz), so look at 4:0 only */
        if (es8389_read(ES8389_CSM_STATE1, &st) == 0 && (st & ES8389_STATE_MASK) != ES8389_STATE_ON) {
            CZ_LOGD(AUDIO_TAG, "es8389: CSM state %u, re-powering", st);
            power_on_writes();
        }
    }
    cur_mute = mute;
    apply_mute();
    return seq_end("mute");
}

int es8389_set_volume(int percent)
{
    cur_volume = CZ_CLAMP(percent, 0, 100);
    int db2 = cz_audio_volume_db_x2(cur_volume);
    u8 reg = cur_volume ? (u8)(ES8389_DAC_VOL_0DB + db2) : 0;
    seq_err = 0;
    w(ES8389_DACL_VOL, reg);
    w(ES8389_DACR_VOL, reg);
    apply_mute();
    return seq_end("volume");
}

int es8389_mic_on(int line, int gain_db)
{
    u8 g = (u8)CZ_CLAMP(gain_db / 3, 0, 14);
    seq_err = 0;
    w(ES8389_MIC1_GAIN, (u8)((line == 2 ? ES8389_PGAL_LINE2P : ES8389_PGAL_LINE1P) << 4 | g));
    w(ES8389_MIC2_GAIN, (u8)((line == 2 ? ES8389_PGAR_LINE2N : ES8389_PGAR_LINE1N) << 4 | g));
    w(ES8389_ADCL_VOL, ES8389_ADC_VOL_0DB);
    w(ES8389_ADCR_VOL, ES8389_ADC_VOL_0DB);
    upd(ES8389_ADC_FORMAT_MUTE, 0x03, 0x00);
    return seq_end("microphone on");
}

int es8389_mic_off(void)
{
    seq_err = 0;
    upd(ES8389_ADC_FORMAT_MUTE, 0x03, 0x03);
    return seq_end("microphone off");
}

/* vendor remove()/shutdown(): everything off incl. VMID (pops on headphones) */
int es8389_shutdown(void)
{
    seq_err = 0;
    w(ES8389_MASTER_MODE, 0x28);
    w(ES8389_HPSW, 0x00);
    w(ES8389_VMID, 0x00);
    w(ES8389_RESET, 0x00);
    w(ES8389_CSM_JUMP, 0xCC);
    cz_sleep_ms(500);
    w(ES8389_CSM_JUMP, 0x00);
    w(ES8389_ANA_CTL1, 0x08);
    w(ES8389_ISO_CTL, 0xC1);
    w(ES8389_PULL_DOWN, 0x00);
    return seq_end("shutdown");
}
