/* lib/nn/tts_sys.c: the voice model in the kernel: one copy for everybody, and the `say` shell command.
 *
 * Nothing is held while nobody has the model: no memory, no thread, no timer. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/smp.h>
#include <cz/speak.h>
#include <cz/tts.h>
#include <cz/tty.h>
#include <cz/types.h>
#include <cz/vfs.h>
#include <cz/yomi.h>

#include "voice_out.h"

#define AT_ONCE CZ_NN_CORES /* blocks: 0.7 s of sound */

static cz_mutex_t g_lock; /* all zero is a valid mutex */
static cz_tts *g_model;
static int g_users;

int cz_tts_acquire(const cz_tts **t)
{
    int r = 0;
    cz_mutex_lock(&g_lock);
    if (!g_model) {
        const char *set = cz_setting_get("tts.model", "");
        char *file = NULL;
        size_t size = 0;
        r = cz_read_file(set[0] ? set : VOICE_MODEL, &file, &size);
        if (r && r != -CZ_ENOMEM)
            r = -CZ_ENOENT;
        if (!r && !(g_model = cz_tts_open(file, size))) /* copies what it needs */
            r = -CZ_EINVAL;
        free(file);
    }
    if (!r) {
        g_users++;
        *t = g_model;
    }
    cz_mutex_unlock(&g_lock);
    return r;
}

void cz_tts_release(void)
{
    cz_mutex_lock(&g_lock);
    if (g_users > 0 && --g_users == 0) {
        cz_tts_close(g_model);
        g_model = NULL;
    }
    cz_mutex_unlock(&g_lock);
}

static void wav_head(uint8_t h[44], uint32_t bytes)
{
    const uint32_t v[] = {36 + bytes, 16, 1 | 1 << 16, CZ_TTS_RATE, CZ_TTS_RATE * 2, 2 | 16 << 16, bytes};
    memcpy(h, "RIFF....WAVEfmt ....................data....", 44);
    memcpy(h + 4, &v[0], 4);
    memcpy(h + 16, &v[1], 20);
    memcpy(h + 40, &v[6], 4);
}

typedef struct {
    cz_tty_t *t;
    const cz_tts *model;
    cz_tts_job job;
    voice_out *out;
    cz_file_t *file;
    bool bench;
    uint64_t start, first; /* when the command began; when the first sound was ready */
    uint32_t written;      /* bytes in the file */
    int16_t pcm[AT_ONCE * CZ_TTS_BLOCK];
} speaker;

/* one sentence: 0, or an error */
static int speak(speaker *k, const cz_yomi_sentence *s)
{
    cz_tts_speech *sp;
    uint64_t made = 0;
    uint32_t check = 2166136261u;
    int r = cz_tts_begin(k->model, &k->job, s->symbols, s->pitch, s->n_symbols, &sp);
    if (r)
        return r;
    for (int b = 0, n; b < cz_tts_blocks(sp) && r >= 0; b += AT_ONCE) {
        uint64_t t0 = cz_time_us();
        n = r = cz_tts_render(sp, &k->job.env, b, AT_ONCE, k->pcm);
        made += cz_time_us() - t0;
        if (r < 0)
            break;
        if (!k->first)
            k->first = cz_time_us();
        for (int i = 0; k->bench && i < n; i++)
            check = (check ^ (uint16_t)k->pcm[i]) * 16777619u;
        if (k->file) {
            r = cz_write(k->file, k->pcm, (size_t)n * 2) == n * 2 ? 0 : -CZ_EIO;
            k->written += (uint32_t)n * 2;
        } else if (k->out) {
            r = voice_write(k->out, k->pcm, n);
        }
        if (cz_shell_interrupted(k->t))
            r = -CZ_ECANCELED;
    }
    if (k->bench) {
        cz_tts_info f;
        cz_tts_describe(sp, &f);
        cz_tty_printf(k->t, "%d symbols, %d ms of sound: %u ms (symbols %u, melody %u, timbre %u, sound %u us), check %08x, sound %08x\n",
                      f.symbols, cz_tts_samples(sp) / (CZ_TTS_RATE / 1000), (unsigned)((f.us[3] + made + 500) / 1000), (unsigned)f.us[0],
                      (unsigned)f.us[1], (unsigned)f.us[2], (unsigned)made, (unsigned)f.check, (unsigned)check);
    }
    cz_tts_end(sp);
    return r < 0 ? r : 0;
}

static cz_tty_t *g_tty; /* of the last `say` that plays: for Ctrl+C while the rest is heard */
static bool interrupted(void) { return cz_shell_interrupted(g_tty); }

/* say [-v VOICE] [-s SPEED%] [-1] [-f] [-b] [-n | -o FILE.wav] TEXT... | -i FILE */
static int cmd_say(cz_tty_t *t, int argc, char **argv)
{
    const char *voice = cz_setting_get("tts.voice", ""), *to = NULL, *in = NULL;
    bool one = false, mute = false;
    int a = 1, speed = 100, status = 1;
    char name[32];
    snprintf(name, sizeof(name), "%s", voice);
    speaker *k = calloc(1, sizeof(*k));
    cz_yomi_sentence *s = malloc(sizeof(*s));
    char *text = NULL;
    if (!k || !s)
        goto out;
    k->t = t;
    for (; a < argc && argv[a][0] == '-' && argv[a][1] && !argv[a][2]; a++) {
        char o = argv[a][1];
        const char *value = strchr("vsoi", o) ? a + 1 < argc ? argv[++a] : NULL : "";
        if (!value)
            goto usage;
        switch (o) {
        case 'v': snprintf(name, sizeof(name), "%s", value); break;
        case 's': speed = atoi(value); break;
        case 'o': to = value; break;
        case 'i': in = value; break;
        case '1': one = true; break;
        case 'f': k->job.fine = true; break;
        case 'b': k->bench = true; break;
        case 'n': mute = true; break;
        default: goto usage;
        }
    }
    if ((in != NULL) == (a < argc) || speed < 25 || speed > 400)
        goto usage;
    if (in) {
        size_t n = 0;
        char *file = NULL;
        if (cz_read_file(in, &file, &n) || !(text = malloc(n + 1))) {
            cz_tty_printf(t, "say: cannot read %s\n", in);
            free(file);
            goto out;
        }
        memcpy(text, file, n);
        text[n] = 0;
        free(file);
    } else {
        size_t len = 1;
        for (int i = a; i < argc; i++)
            len += strlen(argv[i]) + 1;
        if (!(text = calloc(1, len)))
            goto out;
        for (int i = a; i < argc; i++) {
            strcat(text, argv[i]);
            if (i + 1 < argc)
                strcat(text, " ");
        }
    }
    k->start = cz_time_us();
    cz_pm_request_boost(3000);
    const cz_yomi *y = NULL;
    int r = cz_yomi_acquire(&y);
    if (r) {
        cz_tty_printf(t, r == -CZ_ENOENT ? "say: no reading model (chibi-yomi-int4.gguf, see `yomi`)\n" : "say: cannot load the reading model (%d)\n", r);
        goto out;
    }
    r = cz_tts_acquire(&k->model);
    if (r) {
        cz_tty_printf(t, r == -CZ_ENOENT ? "say: no voice model (" VOICE_MODEL ")\n" : "say: cannot load the voice model (%d)\n", r);
        goto reader;
    }
    for (; name[0] && cz_tts_voice(k->model, k->job.voice) && strcmp(cz_tts_voice(k->model, k->job.voice), name); k->job.voice++)
        ;
    if (!cz_tts_voice(k->model, k->job.voice)) {
        cz_tty_puts(t, "say: the voices are");
        for (int i = 0; i < cz_tts_voices(k->model); i++)
            cz_tty_printf(t, " %s", cz_tts_voice(k->model, i));
        cz_tty_puts(t, "\n");
        goto voice;
    }
    k->job.speed = (float)speed / 100.0f;
    cz_yomi_kernel_env(&k->job.env);
    if (one)
        k->job.env.parallel = NULL, k->job.env.cores = 1;
    uint8_t head[44];
    if (to) {
        wav_head(head, 0);
        r = cz_open(to, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &k->file);
        if (!r)
            r = cz_write(k->file, head, 44) == 44 ? 0 : -CZ_EIO;
    } else if (!mute) {
        cz_speak_stop(); /* one voice at a time */
        r = voice_open(&k->out, "say");
    }
    if (r) {
        cz_tty_printf(t, "say: cannot %s (%d)\n", to ? "write the file" : "play", r);
        goto close;
    }
    cz_yomi_job job = {.env = k->job.env, .fine = k->job.fine};
    if (k->bench)
        cz_tty_printf(t, "models ready after %u ms\n", (unsigned)((cz_time_us() - k->start) / 1000));
    status = 0;
    int count = 0;
    for (const char *p = text; (r = cz_yomi_read(y, &job, &p, s)) > 0; count++) {
        cz_pm_request_boost(3000);
        if (k->bench)
            cz_tty_printf(t, "%s\nread in %u ms\n", s->kana, (unsigned)((s->us[3] + 500) / 1000));
        k->job.seed = (uint32_t)count;
        r = speak(k, s);
        if (r == CZ_TTS_E2BIG) {
            cz_tty_puts(t, "say: a sentence is too long, left out\n");
            status = 1;
        } else if (r) {
            break;
        }
    }
    if (r == -CZ_ECANCELED) {
        if (k->out)
            voice_abort(k->out);
        status = 130;
    } else if (r < 0) {
        cz_tty_printf(t, "say: failed (%d)\n", r);
        status = 1;
    } else if (!count) {
        cz_tty_puts(t, "say: nothing to read\n");
        status = 1;
    }
    if (k->bench)
        cz_tty_printf(t, "first sound after %u ms, model %u KB, %d cores\n", (unsigned)(k->first ? (k->first - k->start) / 1000 : 0),
                      (unsigned)(cz_tts_bytes(k->model) / 1024), one ? 1 : cz_smp_cores());
    if (k->file) {
        wav_head(head, k->written);
        if (cz_seek(k->file, 0, CZ_SEEK_SET) < 0 || cz_write(k->file, head, 44) != 44)
            status = 1;
    }
close:
    if (k->file)
        cz_close(k->file);
    if (k->out) {
        g_tty = t;
        int late = voice_close(k->out, interrupted);
        if (k->bench)
            cz_tty_printf(t, "played, the speaker waited %d times\n", late);
    }
voice:
    cz_tts_release();
reader:
    cz_yomi_release();
    goto out;
usage:
    cz_tty_puts(t, "usage: say [-v VOICE] [-s SPEED%] [-o FILE.wav] TEXT... | -i FILE\n"
                   "  speaks Japanese text (chibi-yomi and chibi-tts); -n: no sound, -1: one core, -f: 16-bit inputs,\n"
                   "  -b: reading, time and check values of each sentence\n");
out:
    free(text);
    free(s);
    free(k);
    return status;
}
CZ_SHELL_CMD(say, "say [-v VOICE] [-s SPEED%] [-o FILE.wav] TEXT...|-i FILE - speak Japanese text (chibi-tts)", cmd_say);
