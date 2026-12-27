/* lib/nn/speak.c: say text aloud in the background (cz/speak.h), and the queue in front of the speaker. */
#include <stdlib.h>
#include <string.h>

#include <cz/audio_stream.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/speak.h>
#include <cz/tts.h>
#include <cz/vfs.h>
#include <cz/yomi.h>

#include "voice_out.h"

/* ---- the queue: one thread writes, one plays ---- */
#define QUEUED (8 * CZ_TTS_RATE)
#define PIECE  (CZ_TTS_RATE / 10)

struct voice_out {
    cz_audio_stream_t *stream;
    cz_waitq_t wq;
    size_t in, played; /* samples since the start */
    int late;
    bool ending, abort, done;
    i16 pcm[QUEUED];
};

static void player(void *arg)
{
    voice_out *o = arg;
    for (;;) {
        if (o->in == o->played && !o->ending && !o->abort) {
            o->late += o->played > 0;
            cz_wait_event(&o->wq, o->in != o->played || o->ending || o->abort, -1);
        }
        if (o->abort || o->in == o->played)
            break;
        size_t at = o->played % QUEUED, n = CZ_MIN(o->in - o->played, (size_t)PIECE);
        n = CZ_MIN(n, QUEUED - at);
        if (cz_audio_stream_write(o->stream, o->pcm + at, n) != (int)n)
            o->abort = true;
        o->played += n;
        cz_waitq_wake_all(&o->wq);
    }
    if (o->abort)
        cz_audio_stream_flush(o->stream);
    cz_audio_stream_close(o->stream); /* plays the rest */
    o->done = true;
    cz_waitq_wake_all(&o->wq);
}

int voice_open(voice_out **out, const char *name)
{
    voice_out *o = malloc(sizeof(*o));
    if (!o)
        return -CZ_ENOMEM;
    memset(o, 0, offsetof(voice_out, pcm));
    cz_waitq_init(&o->wq);
    int r = cz_audio_stream_open(&o->stream, name, CZ_TTS_RATE, 1, CZ_AUDIO_STREAM_DUCK);
    if (!r && !cz_thread_create("voice", player, o, 0, CZ_PRIO_HIGH)) {
        cz_audio_stream_close(o->stream);
        r = -CZ_ENOMEM;
    }
    if (r)
        free(o);
    else
        *out = o;
    return r;
}

int voice_write(voice_out *o, const i16 *pcm, int n)
{
    for (int done = 0; done < n;) {
        cz_wait_event(&o->wq, o->abort || o->in - o->played < QUEUED, -1);
        if (o->abort)
            return -CZ_ECLOSED;
        size_t at = o->in % QUEUED, m = CZ_MIN((size_t)(n - done), QUEUED - (o->in - o->played));
        m = CZ_MIN(m, QUEUED - at);
        memcpy(o->pcm + at, pcm + done, m * sizeof(*pcm));
        o->in += m;
        done += (int)m;
        cz_waitq_wake_all(&o->wq);
    }
    return n;
}

void voice_abort(voice_out *o)
{
    o->abort = true;
    cz_waitq_wake_all(&o->wq);
}

int voice_close(voice_out *o, bool (*stop)(void))
{
    o->ending = true;
    cz_waitq_wake_all(&o->wq);
    while (!o->done) {
        cz_wait_event(&o->wq, o->done, stop ? 250 : -1);
        if (stop && stop())
            voice_abort(o);
    }
    int late = o->late;
    free(o);
    return late;
}

int voice_find(const cz_tts *t, const char *name)
{
    const char *names[] = {name, cz_setting_get("tts.voice", "")};
    for (int k = 0; k < 2; k++)
        for (int i = 0; names[k] && i < cz_tts_voices(t); i++)
            if (!strcmp(cz_tts_voice(t, i), names[k]))
                return i;
    return 0;
}

/* ---- the background voice ---- */
/* No lock: threads of the kernel change only when they wait. */
static struct {
    char *text;          /* to be said next */
    char voice[32];
    bool running, hold;  /* the thread exists; text will follow */
    int cancel;          /* what is being computed is no longer wanted */
    voice_out *out;      /* while it speaks */
    cz_waitq_t wq;
} g;

static int say_text(const cz_yomi *y, const cz_tts *t, const char *text, int voice)
{
    enum { AT_ONCE = CZ_NN_CORES };
    cz_yomi_job read = {0};
    cz_yomi_kernel_env(&read.env);
    read.env.cancel = &g.cancel;
    cz_tts_job job = {.env = read.env, .voice = voice};
    cz_yomi_sentence *s = malloc(sizeof(*s));
    i16 *pcm = malloc(AT_ONCE * CZ_TTS_BLOCK * sizeof(*pcm));
    int r = s && pcm ? 1 : -CZ_ENOMEM, count = 0, late = 0;
    u64 start = cz_time_us(), first = 0;
    while (r > 0 && !g.cancel) {
        cz_pm_request_boost(3000);
        r = cz_yomi_read(y, &read, &text, s);
        if (r <= 0)
            break;
        cz_tts_speech *sp;
        int e = cz_tts_begin(t, &job, s->symbols, s->pitch, s->n_symbols, &sp);
        job.seed++;
        if (e == CZ_TTS_E2BIG)
            continue; /* leave it out */
        if (e) {
            r = e;
            break;
        }
        for (int b = 0; r > 0 && b < cz_tts_blocks(sp); b += AT_ONCE) {
            int n = cz_tts_render(sp, &job.env, b, AT_ONCE, pcm);
            if (n > 0 && !g.out) {
                voice_out *o;
                e = voice_open(&o, "speak"); /* only now: other sound goes down while this one is open */
                if (e)
                    n = e;
                else
                    g.out = o, first = cz_time_us() - start;
            }
            if (g.cancel)
                n = CZ_TTS_ECANCELED;
            r = n > 0 ? voice_write(g.out, pcm, n) : n;
        }
        cz_tts_end(sp);
        count += r > 0;
    }
    free(pcm);
    free(s);
    if (g.out) {
        if (g.cancel)
            voice_abort(g.out);
        late = voice_close(g.out, NULL);
        g.out = NULL;
    }
    CZ_LOGI("speak", "%s: %d sentences, first sound after %u ms, waited %d times, %u ms in all", g.cancel ? "stopped" : "said",
            count, (unsigned)(first / 1000), late, (unsigned)((cz_time_us() - start) / 1000));
    return g.cancel ? 0 : r;
}

static void speaker(void *unused)
{
    while (g.text || g.hold) {
        const cz_yomi *y;
        const cz_tts *t;
        int r = cz_yomi_acquire(&y);
        if (!r && (r = cz_tts_acquire(&t)))
            cz_yomi_release();
        if (r) {
            CZ_LOGW("speak", "no %s model (%d)", r == -CZ_ENOENT ? "reading or voice" : "usable", r);
            cz_speak_stop();
            break;
        }
        for (;;) {
            cz_wait_event(&g.wq, g.text || !g.hold, -1);
            char *text = g.text;
            if (!text)
                break;
            g.text = NULL;
            g.cancel = 0;
            r = say_text(y, t, text, voice_find(t, g.voice));
            if (r < 0)
                CZ_LOGW("speak", "failed (%d)", r);
            free(text);
        }
        cz_tts_release();
        cz_yomi_release();
    }
    g.running = false;
}

static void start(void)
{
    if (g.running) {
        cz_waitq_wake_all(&g.wq);
        return;
    }
    g.running = cz_thread_create("speak", speaker, NULL, 64 * 1024, CZ_PRIO_NORMAL) != NULL;
    if (!g.running) {
        CZ_LOGW("speak", "no memory");
        cz_speak_stop();
    }
}

bool cz_speak_available(void)
{
    cz_stat_t st;
    const char *set = cz_setting_get("tts.model", "");
    return !cz_stat(set[0] ? set : VOICE_MODEL, &st);
}

void cz_speak_stop(void)
{
    free(g.text);
    g.text = NULL;
    g.hold = false;
    g.cancel = 1;
    if (g.out)
        voice_abort(g.out);
    cz_waitq_wake_all(&g.wq);
}

void cz_speak_prepare(void)
{
    cz_speak_stop();
    g.hold = true;
    start();
}

void cz_speak(const char *text, const char *voice)
{
    cz_speak_stop();
    if (!(g.text = strdup(text)))
        return;
    strlcpy(g.voice, voice ? voice : "", sizeof(g.voice));
    start();
}

bool cz_speak_audible(void) { return g.out && !g.out->abort; }
