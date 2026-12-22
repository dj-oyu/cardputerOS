/* `audio` shell command: status, volume, test tones. */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/hal.h>
#include <cz/tty.h>
#include <cz/services.h>
#include <cz/audio_util.h>
#include <cz/audio_drv.h>
#include <cz/audio_stream.h>
#include <stdlib.h>
#include <string.h>
#include "audio_priv.h"
#include "bcm_pcm.h"
#include "es8389.h"

static const char *pwr_name(int p)
{
    return p == CZ_AUDIO_PWR_ON ? "on" : p == CZ_AUDIO_PWR_STANDBY ? "standby" : "off";
}

static const char *out_name(int o)
{
    return o == CZ_AUDIO_OUT_HEADPHONES ? "headphones" : o == CZ_AUDIO_OUT_SPEAKER ? "speaker" : "none";
}

static int audio_print_status(cz_tty_t *tty)
{
    cz_audio_status_t st;
    if (cz_audio_status(&st) < 0) {
        cz_tty_printf(tty, "audio: no backend\n");
        return 1;
    }
    cz_tty_printf(tty, "backend  %s\n", st.backend);
    cz_audio_stream_info_t v[8];
    int ns = cz_audio_stream_list(v, 8);
    for (int i = 0; i < ns && i < 8; i++) {
        const cz_audio_stream_info_t *s = &v[i];
        cz_tty_printf(tty, "stream   open %u Hz %dch -> %u Hz %dch%s%s  %s", (unsigned)s->rate, s->channels,
                      (unsigned)st.out_rate, st.out_channels, s->resampling ? " (resampling)" : "",
                      s->paused ? " paused" : !st.out_rate ? " (output suspended)" : s->playing ? " playing" : " idle",
                      s->name);
        cz_tty_printf(tty, ", queued %u ms, volume %d%%%s", (unsigned)((u64)s->queued * 1000 / s->rate), s->volume,
                      s->flags & CZ_AUDIO_STREAM_DUCK ? ", ducks others" : "");
        if (s->late)
            cz_tty_printf(tty, ", late %u", (unsigned)s->late);
        cz_tty_printf(tty, "\n");
    }
    if (!ns)
        cz_tty_printf(tty, "stream   %s\n", st.out_rate ? "internal (beep)" : "idle");
    cz_tty_printf(tty, "volume   %d%%\n", st.volume);
    cz_tty_printf(tty, "output   %s%s\n", out_name(st.output), st.beeping ? " (beeping)" : "");
    cz_tty_printf(tty, "power    %s\n", pwr_name(st.power));
    u32 rate = st.out_rate ? st.out_rate : 48000;
    cz_tty_printf(tty, "queued   %u frames (%u ms), buffer %u frames\n", (unsigned)st.queued,
                  (unsigned)((u64)st.queued * 1000 / rate), (unsigned)st.buffer_frames);
    cz_tty_printf(tty, "written  %llu frames, underruns %u\n", (unsigned long long)st.frames_written,
                  (unsigned)st.underruns);
    if (audio_core_forced_rate())
        cz_tty_printf(tty, "debug    backend rate forced to %u Hz\n", (unsigned)audio_core_forced_rate());
    return 0;
}

/* `audio codec`: what to look at first on a real board (docs/modules/audio.md
 * "Hardware bring-up checklist"). */
static int audio_print_codec(cz_tty_t *tty)
{
    if (!audio_hw_present()) {
        cz_tty_printf(tty, "no es8389 codec (not probed on i2c 0x%02x)\n", CZ_I2C_ADDR_ES8389);
        return 1;
    }
    audio_hw_info_t in;
    audio_hw_get_info(&in);
    pcm_regs_t pr;
    pcm_get_regs(&pr);
    static const char *const st[] = { "off", "standby", "on" };
    cz_tty_printf(tty, "driver   %s, init %s, bclk %u fs, amp (gpio%d) %s\n",
                  st[in.state < 3 ? in.state : 0], in.codec_ok ? "ok" : "FAILED", (unsigned)in.bclk_fs,
                  CZ_GPIO_SPK_EN, in.amp ? "on" : "off");
    cz_tty_printf(tty, "hp det   gpio%d = %d -> %s (%s)\n", CZ_GPIO_HP_DET, in.hp_raw,
                  in.hp ? "headphones" : "speaker", in.hp_irq ? "irq" : "polled");
    cz_tty_printf(tty, "pcm      cs %08x mode %08x txc %08x dreq %08x\n", (unsigned)pr.cs,
                  (unsigned)pr.mode, (unsigned)pr.txc, (unsigned)pr.dreq);
    cz_tty_printf(tty, "         clock %u Hz (%u fs), dma ch %d %s\n", (unsigned)pr.clk_hz, (unsigned)pr.fs,
                  pr.dma_ch, pr.irq ? "irq" : "polled");
    u8 v = 0;
    if (audio_hw_codec_reg(ES8389_CSM_STATE1, -1, &v) < 0) {
        cz_tty_printf(tty, "codec    i2c read failed\n");
        return 1;
    }
    unsigned cs = v & ES8389_STATE_MASK;
    cz_tty_printf(tty, "csm      0x%02x: %s\n", v, cs == ES8389_STATE_ON ? "normal (playing)" :
                  cs == ES8389_STATE_STANDBY ? "standby" : cs == 0 ? "power down" : "transition/other");
    static const u8 ranges[][2] = { { 0x00, 0x11 }, { 0x20, 0x26 }, { 0x40, 0x4D }, { 0x60, 0x73 },
                                    { 0xF0, 0xF3 }, { 0xFD, 0xFE } };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(ranges); i++) {
        for (unsigned r = ranges[i][0]; r <= ranges[i][1]; r++) {
            if ((r - ranges[i][0]) % 8 == 0)
                cz_tty_printf(tty, "%s%02x:", r == ranges[i][0] && i == 0 ? "" : "\n", r);
            if (audio_hw_codec_reg((u8)r, -1, &v) == 0)
                cz_tty_printf(tty, " %02x", v);
            else
                cz_tty_printf(tty, " --");
        }
    }
    cz_tty_printf(tty, "\n");
    return 0;
}

struct tone_bg { u32 hz, ms; int amp, vol; u32 flags; };

static void tone_thread(void *arg)
{
    struct tone_bg t = *(struct tone_bg *)arg;
    audio_core_tone(t.hz, t.ms, t.amp, t.vol, t.flags);
}

static int cmd_audio(cz_tty_t *tty, int argc, char **argv)
{
    if (argc < 2 || !strcmp(argv[1], "status"))
        return audio_print_status(tty);
    if (!strcmp(argv[1], "vol") || !strcmp(argv[1], "volume")) {
        if (argc < 3) {
            cz_tty_printf(tty, "volume %d%%\n", cz_audio_get_volume());
            return 0;
        }
        int v = atoi(argv[2]);
        if (v < 0 || v > 100) {
            cz_tty_printf(tty, "volume must be 0-100\n");
            return 1;
        }
        cz_audio_set_volume(v);
        cz_setting_set_int("audio.volume", v);
        cz_tty_printf(tty, "volume %d%%\n", cz_audio_get_volume());
        return 0;
    }
    if (!strcmp(argv[1], "tone")) {
        if (argc < 4) {
            cz_tty_printf(tty, "usage: audio tone <hz> <ms> [amp%%] [volume%%] [duck] [bg]\n");
            return 1;
        }
        u32 hz = (u32)atoi(argv[2]), ms = (u32)atoi(argv[3]);
        int amp = argc > 4 ? atoi(argv[4]) : 50;
        static struct tone_bg bg;
        bool in_bg = false;
        struct tone_bg t = { hz, ms, amp, 100, 0 };
        for (int i = 5; i < argc; i++) {
            if (!strcmp(argv[i], "duck"))
                t.flags = CZ_AUDIO_STREAM_DUCK;
            else if (!strcmp(argv[i], "bg"))
                in_bg = true;
            else
                t.vol = atoi(argv[i]);
        }
        if (in_bg) {
            bg = t;                            /* read before the next command can run */
            cz_thread_t *th = cz_thread_create("tone", tone_thread, &bg, 0, CZ_PRIO_NORMAL);
            cz_sleep_ms(1);
            return th ? 0 : 1;
        }
        int r = audio_core_tone(hz, ms, amp, t.vol, t.flags);
        if (r < 0) {
            cz_tty_printf(tty, "audio tone failed: %d\n", r);
            return 1;
        }
        cz_tty_printf(tty, "tone %u Hz %u ms done\n", (unsigned)hz, (unsigned)ms);
        return 0;
    }
    if (!strcmp(argv[1], "beep")) {
        u32 hz = argc > 2 ? (u32)atoi(argv[2]) : 2000, ms = argc > 3 ? (u32)atoi(argv[3]) : 60;
        int r = cz_audio_beep(hz, ms);
        if (r < 0)
            cz_tty_printf(tty, "audio beep failed: %d\n", r);
        return r < 0;
    }
    if (!strcmp(argv[1], "force")) {
        u32 rate = argc > 2 ? (u32)atoi(argv[2]) : 0;
        if (rate && (rate < 8000 || rate > 96000)) {
            cz_tty_printf(tty, "rate must be 8000-96000 or 0\n");
            return 1;
        }
        audio_core_force_rate(rate);
        cz_tty_printf(tty, "backend rate %s%u\n", rate ? "forced to " : "auto ", (unsigned)rate);
        return 0;
    }
    if (!strcmp(argv[1], "codec"))
        return audio_print_codec(tty);
    if (!strcmp(argv[1], "reg") && argc >= 3) {
        long reg = strtol(argv[2], NULL, 0), val = argc > 3 ? strtol(argv[3], NULL, 0) : -1;
        u8 v = 0;
        if (reg < 0 || reg > 0xFF || val > 0xFF) {
            cz_tty_printf(tty, "usage: audio reg <0x00-0xff> [value]\n");
            return 1;
        }
        int r = audio_hw_codec_reg((u8)reg, (int)val, &v);
        if (r < 0)
            cz_tty_printf(tty, "codec reg 0x%02lx: error %d\n", reg, r);
        else
            cz_tty_printf(tty, "codec reg 0x%02lx = 0x%02x\n", reg, v);
        return r < 0;
    }
    if (!strcmp(argv[1], "bclk")) {
        audio_hw_info_t in;
        if (argc > 2) {
            int r = audio_hw_set_bclk_fs((u32)atoi(argv[2]));
            if (r < 0) {
                cz_tty_printf(tty, "audio bclk: %s\n", r == -CZ_EBUSY ? "codec on, retry after power down"
                                                    : r == -CZ_ENODEV ? "no es8389 codec" : "use 32 or 64");
                return 1;
            }
        }
        if (!audio_hw_present()) {
            cz_tty_printf(tty, "no es8389 codec\n");
            return 1;
        }
        audio_hw_get_info(&in);
        cz_tty_printf(tty, "bclk %u fs (next power up)\n", (unsigned)in.bclk_fs);
        return 0;
    }
    cz_tty_printf(tty, "usage: audio [status] | vol <0-100> | tone <hz> <ms> [amp%%] [vol%%] [duck] [bg]\n       | beep [hz] [ms] | force <rate|0>\n"
                       "       | codec | reg <r> [v] | bclk [32|64]   (es8389 bring-up)\n");
    return 1;
}
CZ_SHELL_CMD(audio, "audio [vol <0-100>|tone <hz> <ms>|beep [hz] [ms]] - sound status and test", cmd_audio);
