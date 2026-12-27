/* Microphone core (cz/audio_in.h): picks the source, converts the rate.
 * The backends (hw_audio.c, pv_audio.c, Bluetooth) deliver mono S16 at a rate
 * they choose, which may change while they run (a player opened a track). */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/audio_in.h>
#include <cz/audio_util.h>
#include <cz/services.h>
#include <stdlib.h>
#include <string.h>
#include "audio_priv.h"

#define CHUNK 512

static const audio_mic_t *local;           /* the codec's microphones */
static const cz_mic_ops_t *bt;

static struct {
    cz_mutex_t lock;
    bool inited, open;
    int  source;
    u32  rate, hw_rate;
    cz_resampler_t *rs;
    i16  in[CHUNK];
    size_t in_pos, in_len;
    u64  samples;
    int  peak;
} m;

void audio_mic_register(const audio_mic_t *be) { local = be; }
void cz_mic_set_bluetooth(const cz_mic_ops_t *ops) { bt = ops; }

const char *cz_mic_source_name(int s)
{
    return s == CZ_MIC_BUILTIN ? "built-in" : s == CZ_MIC_HEADSET ? "headset"
         : s == CZ_MIC_BLUETOOTH ? "bluetooth" : "auto";
}

static bool have(int s)
{
    if (s == CZ_MIC_BLUETOOTH)
        return bt && bt->available();
    return local && local->available(s);
}

static int resolve(int s)
{
    if (s != CZ_MIC_AUTO)
        return s;
    return have(CZ_MIC_HEADSET) ? CZ_MIC_HEADSET : have(CZ_MIC_BLUETOOTH) ? CZ_MIC_BLUETOOTH : CZ_MIC_BUILTIN;
}

bool cz_mic_available(int s) { return have(resolve(s)); }

static const char *gain_key(int s) { return s == CZ_MIC_HEADSET ? "audio.headset_gain" : "audio.mic_gain"; }

int cz_mic_get_gain(int s)
{
    s = resolve(s);
    return CZ_CLAMP((int)cz_setting_get_int(gain_key(s), 24), 0, 42) / 3 * 3;
}

int cz_mic_set_gain(int s, int db)
{
    s = resolve(s);
    if (db < 0 || db > 42 || s == CZ_MIC_BLUETOOTH)
        return -CZ_EINVAL;
    db = db / 3 * 3;
    cz_setting_set_int(gain_key(s), db);
    if (m.open && m.source == s && local && local->set_gain)
        local->set_gain(db);
    return 0;
}

static int set_rate(u32 hw)
{
    cz_resampler_destroy(m.rs);
    m.rs = NULL;
    m.hw_rate = hw;
    m.in_pos = m.in_len = 0;
    if (hw != m.rate) {
        m.rs = cz_resampler_create(hw, m.rate, 1, CZ_RESAMPLE_SINC);
        if (!m.rs)
            return -CZ_ENOMEM;
    }
    return 0;
}

int cz_mic_open(u32 rate, int source)
{
    if (rate < 8000 || rate > 48000 || source < CZ_MIC_AUTO || source > CZ_MIC_BLUETOOTH)
        return -CZ_EINVAL;
    if (!m.inited)
        return -CZ_ENODEV;
    cz_mutex_lock(&m.lock);
    int r;
    if (m.open) {
        r = -CZ_EBUSY;
        goto out;
    }
    source = resolve(source);
    if (!have(source)) {
        r = -CZ_ENODEV;
        goto out;
    }
    r = source == CZ_MIC_BLUETOOTH ? bt->start() : local->start(source, rate, cz_mic_get_gain(source));
    if (r < 0)
        goto out;
    m.source = source;
    m.rate = rate;
    m.samples = 0;
    m.peak = 0;
    r = set_rate((u32)r);
    if (r < 0) {
        source == CZ_MIC_BLUETOOTH ? bt->stop() : local->stop();
        goto out;
    }
    m.open = true;
    cz_pm_hold(CZ_PM_HOLD_CPU);
    CZ_LOGI(AUDIO_TAG, "microphone on: %s, %u Hz -> %u Hz", cz_mic_source_name(source), (unsigned)m.hw_rate,
            (unsigned)rate);
out:
    cz_mutex_unlock(&m.lock);
    return r;
}

int cz_mic_read(i16 *buf, size_t n, int timeout_ms)
{
    cz_mutex_lock(&m.lock);
    if (!m.open) {
        cz_mutex_unlock(&m.lock);
        return -CZ_EINVAL;
    }
    size_t got = 0;
    int r = 0;
    u64 end = cz_time_ms() + (u64)CZ_MAX(timeout_ms, 0);
    while (got < n) {
        if (m.in_pos == m.in_len) {
            u64 now = cz_time_ms();
            int left = timeout_ms < 0 ? -1 : now < end ? (int)(end - now) : 0;
            if (m.source == CZ_MIC_BLUETOOTH) {
                r = bt->read(m.in, CHUNK, left);
            } else {
                u32 hw = local->rate();
                if (hw && hw != m.hw_rate && (r = set_rate(hw)) < 0)
                    break;
                r = local->read(m.in, CHUNK, left);
            }
            if (r <= 0)
                break;
            m.in_pos = 0;
            m.in_len = (size_t)r;
        }
        size_t used = m.in_len - m.in_pos;
        if (m.rs) {
            got += cz_resampler_process(m.rs, m.in + m.in_pos, &used, buf + got, n - got);
        } else {
            used = CZ_MIN(used, n - got);
            memcpy(buf + got, m.in + m.in_pos, used * sizeof(i16));
            got += used;
        }
        m.in_pos += used;
    }
    int peak = 0;
    for (size_t i = 0; i < got; i++)
        peak = CZ_MAX(peak, buf[i] < 0 ? -(int)buf[i] : (int)buf[i]);
    if (got)
        m.peak = CZ_MIN(peak, 32767);
    m.samples += got;
    cz_mutex_unlock(&m.lock);
    return got ? (int)got : r;
}

void cz_mic_close(void)
{
    if (!m.inited)
        return;
    cz_mutex_lock(&m.lock);
    if (m.open) {
        m.source == CZ_MIC_BLUETOOTH ? bt->stop() : local->stop();
        cz_resampler_destroy(m.rs);
        m.rs = NULL;
        m.open = false;
        cz_pm_release(CZ_PM_HOLD_CPU);
        CZ_LOGI(AUDIO_TAG, "microphone off (%llu samples)", (unsigned long long)m.samples);
    }
    cz_mutex_unlock(&m.lock);
}

void cz_mic_status(cz_mic_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->open = m.open;
    st->source = m.open ? m.source : resolve(CZ_MIC_AUTO);
    if (!m.open)
        return;
    st->rate = m.rate;
    st->hw_rate = m.hw_rate;
    st->samples = m.samples;
    st->peak = m.peak;
    st->overruns = m.source != CZ_MIC_BLUETOOTH && local->overruns ? local->overruns() : 0;
}

static int mic_init(void)
{
    cz_mutex_init(&m.lock);
    m.inited = true;
    return 0;
}
CZ_INIT(mic_init, CZ_INIT_DRIVER);
