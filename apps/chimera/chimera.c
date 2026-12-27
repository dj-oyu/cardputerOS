/* CHIMERA for CardputerOS: a voice made of air. The app: the sound thread, the four screens and the keys.
 * A port of chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt); docs/modules/chimera.md.
 *
 * Threads: the voice is simulated on the sound thread, which sleeps while nothing sounds. Threads change over only in
 * calls that may block, and neither thread makes one in the middle of a change to the voice, so it needs no lock. */
#include "ch_beat.h"
#include "ch_dic.h"
#include <cz/yomi.h>
#include "ch_ja.h"
#include "ch_sing.h"
#include "chimera_icon.h"
#include "songs.h"
#include "vis.h"

#include "appkit.h"
#include <cz/audio_stream.h>
#include <cz/elfapp.h>
#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/ui.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK (2 * CH_BLOCK)
/* sound queued ahead (ms): what a key waits for; more where no key makes the sound */
#define AHEAD_KEYS 60
#define AHEAD_PLAN 160
#define SNAPS 8
#define HEARD 8192
#define FRAME_MS 40

/* The output rate; the voice is simulated at twice that. A processor that cannot keep up gets the next one, for good
 * (the setting rate). */
static const int RATES[] = {32000, 22050}; /* below 44 kHz the short tube of a child goes out of tune */

enum { M_PLAY, M_SPEAK, M_SING, M_BEAT, M_COUNT };
static const char *const MODES[M_COUNT] = {"PLAY", "SPEAK", "SING", "BEAT"};
static const char *const VOICES[CH_N_BODY] = {"man", "woman", "child"};
#define OWN CH_N_BODY /* the voice after those: voice.txt */
#define MAX_SOUNDS 600
#define DIC_MAX (48 << 20)

static struct {
    ch_voice voice;
    cz_audio_stream_t *out;
    cz_sem_t wake;
    cz_thread_t *thread;
    volatile bool quit, asleep, hold, slow;
    int rate; /* one of RATES */
    int ahead;   /* ms */
    int rest;    /* samples still to render though nothing sounds: the posture moves */
    int load;    /* % of real time that the voice takes */
    bool failed; /* no sound output */
    float heard[HEARD]; /* what was rendered last, for the spectrum */
    u32 n_heard;
    ch_telemetry snap[SNAPS];
    int n_snap;
    ch_player beat;
} s;

static struct {
    int mode, voice, body, view, whole; /* body: whose tables the voice uses */
    ch_own_voice mine; /* no name: none */
    /* play */
    int octave, n_keys, vowel, drive;
    struct {
        u16 code;
        int midi;
    } keys[8];
    bool whisper, creak, vibrato;
    float f1, f2; /* the vowel aimed at (Hz) */
    char words[96];
    ch_syls syl;
    ch_singer singer;
    /* speak, sing */
    int phrase, song, preset;
    char typed[160], own[160]; /* own words to a song's melody */
    char *files[2];            /* readings.txt, phrases.txt */
    const char *lines[100], *sounds[100]; /* sounds: of a line with given times and pitches (ch_said_read), or NULL */
    int n_lines;
    ch_plan plan;
    ch_syls sung;
    double start; /* of what is said or sung, on the voice's clock; < 0 = nothing */
    double pitch, tempo;
    ch_telemetry shown;
    double clock; /* of what is heard now */
    bool dirty, leave;
    int busy, frame; /* the time a picture takes (us), and from one to the next (ms) */
    char *dict;
    cz_file_t *dic_file; /* ja.dic; dic NULL: not open */
    ch_dic *dic;
    bool no_dic;
    char *dic_data; /* all of the file, or NULL */
    cz_yomi *yomi;  /* the model that reads kanji, instead of the dictionary */
    cz_yomi_sentence *yomi_one; /* a sentence of it */
    cz_yomi_job yomi_job;
    bool no_yomi;
} u;

static const ch_body *body(void)
{
    return u.voice == OWN ? &u.mine.body : &ch_bodies[u.body];
}

/* ================================================================ sound */

static bool sounding(void)
{
    const ch_voice *v = &s.voice;
    return v->score.n || s.beat.playing || v->gate_target > 0.0 || v->gate > 1e-3 || v->lim_env > 2e-4 || s.rest > 0;
}

static void beat_tick(void)
{
    ch_gestures due = {0};
    ch_player_tick(&s.beat, s.voice.clock, &due);
    ch_score_add(&s.voice.score, due.g, due.n, 0.0);
    ch_gestures_free(&due);
}

static void sound_thread(void *arg)
{
    float x[BLOCK];
    i16 pcm[BLOCK];
    int since_snap = 0;
    double load = 0.0;
    (void)arg;
    double late = 0.0; /* how long it has not kept up, at its coarsest (s) */
    int boost = 0;
    while (!s.quit) {
        if (s.hold || !sounding()) {
            s.voice.airway.net.coarse = 1;
            load = late = 0.0;
            boost = 0;
            s.asleep = true;
            cz_sem_wait(&s.wake, -1);
            s.asleep = false;
            continue;
        }
        while (!s.quit && cz_audio_stream_queued(s.out) > RATES[s.rate] * s.ahead / 1000)
            cz_sleep_ms(4);
        if (s.beat.playing)
            beat_tick();
        if ((boost -= BLOCK) <= 0) { /* the full clock while it sounds */
            cz_pm_request_boost(1000);
            boost = RATES[s.rate] / 2;
        }
        u64 t0 = cz_time_us();
        ch_voice_render(&s.voice, x, BLOCK);
        double part = (double)(cz_time_us() - t0) * RATES[s.rate] / (1e6 * BLOCK);
        load += 0.02 * (part - load);
        s.load = (int)(load * 100.0 + 0.5);
        /* a processor that does not keep up moves the walls in coarser steps */
        if (load > 0.7 && s.voice.airway.net.coarse < 4) {
            s.voice.airway.net.coarse *= 2;
            load = 0.5;
        }
        late = load > 0.8 ? late + (double)BLOCK / RATES[s.rate] : 0.0;
        if (late > 0.7 && s.rate + 1 < CH_COUNT(RATES))
            s.slow = true; /* the app starts it again at a lower rate */
        if (s.rest > 0)
            s.rest -= BLOCK;
        for (int i = 0; i < BLOCK; i++) {
            s.heard[s.n_heard++ % HEARD] = x[i];
            pcm[i] = (i16)(x[i] * 32000.0f);
        }
        since_snap += BLOCK;
        if (since_snap >= RATES[s.rate] / 32) {
            since_snap = 0;
            ch_voice_telemetry(&s.voice, &s.snap[s.n_snap % SNAPS]);
            s.n_snap++;
        }
        int r = cz_audio_stream_write(s.out, pcm, BLOCK);
        if (r < 0) {
            s.failed = true;
            cz_sleep_ms(4);
        }
    }
}

static void wake(void)
{
    s.rest = CZ_MAX(s.rest, RATES[s.rate] / 2);
    if (s.asleep)
        cz_sem_post(&s.wake);
}

/* ================================================================ the performer */

static void posture(const ch_patch *p)
{
    ch_artics_target(&s.voice.artic, p);
    wake();
}

/* the vowel between the calibrated ones for a point of the vowel map */
static void aim(void)
{
    static const uint8_t KEYS[] = {CH_TBX, CH_TBY, CH_JAW, CH_LIP_AP, CH_LIP_PROT, CH_LIP_WIDTH, CH_ROOT, CH_LARYNX, CH_CURL};
    static const char *const FROM[] = {"i", "ɪ", "e", "ɛ", "æ", "a", "ɑ", "ɔ", "o", "ʊ", "u", "ʌ", "ə", "ɝ", "ɯ"};
    struct {
        const float *v;
        float w;
    } best[4] = {{NULL, 0}};
    for (int i = 0; i < ch_n_vowels; i++) {
        const ch_vowel_row *r = &ch_vowel_table[i];
        bool use = false;
        for (int k = 0; k < CH_COUNT(FROM); k++)
            use |= ch_is(FROM[k], r->ipa);
        if (!use)
            continue;
        float d = hypotf(logf(u.f1 / r->formant[u.body][0]) * 2.2f, logf(u.f2 / r->formant[u.body][1])) + 0.02f;
        float w = 1.0f / (d * d * d);
        for (int k = 0; k < 4; k++)
            if (w > best[k].w) {
                memmove(&best[k + 1], &best[k], sizeof(best[0]) * (size_t)(3 - k));
                best[k].v = r->v[u.body];
                best[k].w = w;
                break;
            }
    }
    ch_patch p = {0};
    for (int k = 0; k < CH_COUNT(KEYS); k++) {
        float sum = 0, w = 0;
        for (int i = 0; i < 4; i++)
            if (best[i].v) {
                sum += best[i].v[k] * best[i].w;
                w += best[i].w;
            }
        ch_patch_set(&p, KEYS[k], sum / w);
    }
    posture(&p);
}

static const struct {
    const char *ipa, *name;
} VOWEL[10] = {{"i", "ee"}, {"ɪ", "ih"}, {"ɛ", "eh"}, {"æ", "ae"}, {"ɑ", "ah"},
               {"ɔ", "aw"}, {"ʊ", "uh"}, {"u", "oo"}, {"ʌ", "uh"}, {"ɝ", "er"}},
  OWN_VOWEL[CH_N_OWN] = {{"a", "a"}, {"i", "i"}, {"ɯ", "u"}, {"e", "e"}, {"o", "o"}}; /* its keys 1-5 */

static const char *vowel_name(int i, bool ipa)
{
    const char *const *v = u.voice == OWN && i < CH_N_OWN ? &OWN_VOWEL[i].ipa : &VOWEL[i].ipa;
    return ipa ? v[0] : v[1];
}

static void pick_vowel(int i)
{
    const char *ipa = vowel_name(i, true);
    u.vowel = i;
    for (int k = 0; k < ch_n_vowels; k++)
        if (ch_is(ch_vowel_table[k].ipa, ipa)) {
            u.f1 = ch_vowel_table[k].formant[u.body][0];
            u.f2 = ch_vowel_table[k].formant[u.body][1];
        }
    ch_patch p;
    if (ch_vowel_artic(ipa, u.body, &p))
        posture(&p);
}

static void source(void)
{
    ch_source *x = &s.voice.source;
    *x = u.voice == OWN ? u.mine.source : ch_source_default;
    x->f0 = body()->f0;
    if (u.mode == M_PLAY) {
        x->voiced = !u.whisper;
        x->fry = u.creak ? 0.8 : 0.0;
        x->vibrato_depth = u.vibrato ? 35.0 : 0.0;
        x->pressure = (u.voice == OWN ? x->pressure - 3.0 : 4.2) + 1.0 * u.drive;
    }
    ch_voice_apply_source(&s.voice);
}

static void silence(void)
{
    s.beat.playing = false;
    s.voice.gate_target = 0.0;
    ch_singer_stop(&u.singer, &s.voice);
    ch_voice_cancel(&s.voice);
    u.n_keys = 0;
    u.start = -1.0;
    wake();
}

/* the posture between sounds */
static void ready(void)
{
    if (u.mode == M_PLAY) {
        pick_vowel(u.vowel);
    } else {
        ch_patch p;
        if (u.mode == M_BEAT)
            p = ch_beat_ready(u.body);
        else
            ch_vowel_artic("ə", u.body, &p);
        ch_patch_set(&p, CH_JAW, 0.4);
        ch_patch_set(&p, CH_LIP_AP, 0.3);
        posture(&p);
    }
    source();
}

/* Which arithmetic is faster here (ch_vec.h)? Under a millisecond. */
static void choose_arithmetic(void)
{
    u64 best[2] = {~0ull, ~0ull};
    volatile float sink;
    for (int round = 0; round < 8; round++) {
        ch_v4 x = {1.1f, 1.7f, 2.3f, 3.1f}, half = v4_all(0.5);
        bool neon = round & 1;
        u64 t = cz_time_us();
        if (neon)
            for (int i = 0; i < 1000; i++)
                x = x * half + v4_inv(v4_max(v4_sqrt(x, true), half, true), true);
        else
            for (int i = 0; i < 1000; i++)
                x = x * half + v4_inv(v4_max(v4_sqrt(x, false), half, false), false);
        t = cz_time_us() - t;
        sink = x[0];
        best[neon] = CZ_MIN(best[neon], t);
    }
    (void)sink;
    ch_net_neon = best[1] <= best[0];
    CZ_LOGI("chimera", "1000 roots and reciprocals: %u us, estimated %u us", (u32)best[0], (u32)best[1]);
}

/* which voice new_voice makes */
static void choose_voice(int i)
{
    if ((i == OWN) != (u.voice == OWN))
        u.vowel = i == OWN ? 0 : 4; /* "ah" */
    u.voice = i;
    u.body = i == OWN ? u.mine.base : i;
    ch_own_use(i == OWN ? &u.mine : NULL);
}

static bool new_voice(void)
{
    silence();
    ch_voice_free(&s.voice);
    if (!ch_voice_init_at(&s.voice, RATES[s.rate], 2, body()))
        return false;
    if (s.rate) /* the slow processor looks at the score and the posture every 5.8 ms, not 2.9 */
        s.voice.ctrl_every *= 2;
    ch_singer_init(&u.singer, u.body);
    ch_singer_lyrics(&u.singer, u.syl.s, u.syl.n);
    s.beat.body = u.body;
    s.n_snap = 0;
    u.pitch = body()->f0;
    vis_body(u.body, body());
    ch_voice_telemetry(&s.voice, &u.shown);
    ready();
    return true;
}

/* ================================================================ speaking, singing, drumming */

static void begin(void)
{
    u.start = s.voice.clock + 0.05;
    ch_voice_schedule(&s.voice, &u.plan.g, 0.05);
    wake();
}

static const char *line(void)
{
    return u.phrase < u.n_lines ? u.lines[u.phrase] : u.typed;
}

static bool dic_read(void *ctx, uint32_t off, void *to, size_t n)
{
    if (ctx) { /* all of it in memory */
        memcpy(to, (const char *)ctx + off, n);
        return true;
    }
    return cz_seek(u.dic_file, off, CZ_SEEK_SET) == (i64)off && cz_read(u.dic_file, to, n) == (ssize_t)n;
}

/* ja.dic, when a line first needs it; false: there is none */
static bool dictionary(void)
{
    if (u.dic || u.no_dic)
        return u.dic;
    if (cz_open("ja.dic", CZ_O_RDONLY, &u.dic_file) >= 0) {
        i64 size = cz_fsize(u.dic_file);
        /* Every jump in a file this long follows the FAT from its start (40 ms), and a sentence needs a hundred: so read it
         * once. Without the memory it works too, slowly. */
        i64 t0 = cz_time_us(), at = 0;
        if (size > 0 && size <= DIC_MAX && (u.dic_data = malloc((size_t)size))) {
            for (ssize_t k = 1; at < size && k > 0; at += CZ_MAX(k, 0)) {
                if (!(at & ((4 << 20) - 1)))
                    ak_busy("CHIMERA", "Reading the dictionary...", (int)(at * 100 / size), (int)(at >> 22));
                k = cz_read(u.dic_file, u.dic_data + at, (size_t)CZ_MIN(size - at, 1 << 18));
            }
            if (at < size) {
                free(u.dic_data);
                u.dic_data = NULL;
            }
        }
        u.dic = size > 0 && size <= 0x7fffffff ? ch_dic_open(dic_read, u.dic_data, (uint32_t)size) : NULL;
        CZ_LOGI("chimera", "ja.dic: %d KB in memory after %d ms", u.dic_data ? (int)(size >> 10) : 0, (int)((cz_time_us() - t0) / 1000));
        u.dirty = true;
        if (!u.dic) {
            free(u.dic_data);
            u.dic_data = NULL;
            cz_close(u.dic_file);
            CZ_LOGW("chimera", "ja.dic: cannot be used");
        }
    }
    u.no_dic = !u.dic;
    return u.dic;
}

/* chibi-yomi-int4.gguf and words.tsv, when a line first needs them; false: there is no model */
static bool model(void)
{
    if (u.yomi || u.no_yomi)
        return u.yomi;
    i64 t0 = cz_time_us();
    char *data = NULL, *words = NULL;
    size_t n, k;
    if (cz_read_file("chibi-yomi-int4.gguf", &data, &n) >= 0) {
        i64 t1 = cz_time_us();
        if (cz_read_file("words.tsv", &words, &k) < 0)
            words = NULL;
        u.yomi = cz_yomi_open(data, n, words); /* a copy laid out for the processor: the file is not needed after it */
        free(words);
        free(data);
        u.yomi_one = u.yomi ? malloc(sizeof(*u.yomi_one)) : NULL;
        if (u.yomi && !u.yomi_one) {
            cz_yomi_close(u.yomi);
            u.yomi = NULL;
        }
        /* one core: an app has no other.  The work memory is taken for each sentence (37 KB a character) and given back. */
        u.yomi_job = (cz_yomi_job){.env = {.yield = cz_yield}};
        CZ_LOGI("chimera", "chibi-yomi: %d KB read in %d ms, opened in %d ms", (int)(n >> 10), (int)((t1 - t0) / 1000),
                (int)((cz_time_us() - t1) / 1000));
        if (!u.yomi)
            CZ_LOGW("chimera", "chibi-yomi-int4.gguf: cannot be used");
    }
    u.no_yomi = !u.yomi;
    return u.yomi;
}

/* Japanese by rule: text with kanji through the dictionary, kana also without one. The number of sounds; 0: not Japanese, or
 * it cannot be read. */
static int japanese(const char *text, ch_said *x, int max)
{
    enum { MORAS = 400, KANA = 4096 };
    bool any = false, marks = strchr(text, '\'') || strchr(text, '/') || strchr(text, '_');
    for (const uint8_t *p = (const uint8_t *)text; *p; p++)
        any |= *p >= 0xe3 && *p <= 0xe9; /* kana, kanji; not the marks of English text (e2) */
    if (!any)
        return 0;
    ch_ja_mora *m = malloc(sizeof(*m) * MORAS);
    char *kana = malloc(KANA);
    int n = 0;
    if (m && kana) {
        if (marks)
            n = ch_ja_read(text, m, MORAS);
        if (!n && (model() || dictionary())) {
            cz_pm_request_boost(3000);
            i64 t0 = cz_time_us();
            int left = u.yomi ? cz_yomi_kana(u.yomi, &u.yomi_job, text, kana, KANA, u.yomi_one) : ch_dic_kana(u.dic, text, kana, KANA);
            if (left >= 0)
                n = ch_ja_read(kana, m, MORAS);
            CZ_LOGI("chimera", "read in %d ms, %d characters unknown: %.120s", (int)((cz_time_us() - t0) / 1000), left, kana);
        }
        if (!n)
            n = ch_ja_read(text, m, MORAS);
        if (n)
            n = ch_ja_said(m, n, u.voice == OWN ? &u.mine.ja : &ch_ja_rules_default, u.pitch, u.tempo, x, max);
    }
    free(kana);
    free(m);
    return n;
}

static void speak(void)
{
    const char *sounds = u.phrase < u.n_lines ? u.sounds[u.phrase] : NULL;
    silence();
    ch_plan_free(&u.plan);
    memset(&u.plan, 0, sizeof(u.plan));
    ch_said *x = malloc(sizeof(*x) * MAX_SOUNDS);
    int n = !x ? 0 : sounds ? ch_said_read(sounds, u.pitch, u.tempo, x, MAX_SOUNDS) : japanese(line(), x, MAX_SOUNDS);
    bool ok = n && ch_plan_said(&u.plan, x, n, u.body);
    free(x);
    if (sounds || n) {
        if (!ok) {
            ch_plan_free(&u.plan);
            memset(&u.plan, 0, sizeof(u.plan));
            CZ_LOGW("chimera", "line %d cannot be spoken", u.phrase + 1);
            return;
        }
    } else {
        ch_speak(line(), u.body, u.pitch, u.tempo, &u.plan);
    }
    begin();
}

static void read_song(void)
{
    ch_syls_free(&u.sung);
    memset(&u.sung, 0, sizeof(u.sung));
    ch_lyrics(u.own[0] ? u.own : SONGS[u.song].lyrics, &u.sung);
}

static int song_notes(void)
{
    return CZ_MIN(SONGS[u.song].n, u.sung.n);
}

static void sing(void)
{
    const song *g = &SONGS[u.song];
    ch_note notes[64];
    int n = CZ_MIN(song_notes(), CH_COUNT(notes));
    silence();
    ch_plan_free(&u.plan);
    memset(&u.plan, 0, sizeof(u.plan));
    for (int i = 0; i < n; i++)
        notes[i] = (ch_note){g->notes[i].midi - (u.body == CH_MALE ? 12 : 0), g->notes[i].beats};
    ch_plan_song(&u.plan, notes, u.sung.s, n, u.body, g->bpm, 0.4, 35.0);
    begin();
}

static void load_beat(void)
{
    const ch_beat_preset *p = &ch_beat_presets[u.preset];
    bool on = s.beat.playing;
    silence();
    s.beat.n = ch_beat_parse(p->text, s.beat.steps, CH_MAX_STEPS);
    s.beat.bpm = p->bpm;
    s.beat.swing = p->swing;
    if (on) {
        ch_player_start(&s.beat, s.voice.clock);
        wake();
    }
}

static bool speaking(void)
{
    return u.start >= 0.0 && u.clock < u.start + u.plan.end;
}

/* the same again at the next lower rate */
static bool slower(void)
{
    bool again = speaking(), beat = s.beat.playing;
    s.hold = true; /* nobody may be writing to the stream that goes */
    while (!s.asleep)
        cz_sleep_ms(2);
    cz_audio_stream_close(s.out);
    s.out = NULL;
    s.rate++;
    cz_setting_set_int("rate", RATES[s.rate]);
    CZ_LOGW("chimera", "too slow: down to %d Hz", RATES[s.rate]);
    bool ok = cz_audio_stream_open(&s.out, "chimera", RATES[s.rate], 1, 0) >= 0 && new_voice();
    s.slow = false;
    if (!ok)
        return false; /* the thread stays asleep; the app ends */
    s.hold = false;
    if (again)
        (u.mode == M_SING ? sing : speak)();
    if (beat)
        ch_player_start(&s.beat, s.voice.clock);
    wake();
    u.dirty = true;
    return true;
}

/* ================================================================ the screen */

#define RX 134
#define RW VIS_RIGHT_W
#define TOP 36
static const int VIEW_H[M_COUNT] = {78, 62, 62, 40}; /* of the instrument, below the mode's own panel */
#define VIS_Y(m) (CZ_UI_APP_Y + VIS_LEFT_H - VIEW_H[m])

static void label(int x, int y, const char *t, cz_color_t c)
{
    cz_gfx_text(x, y, t, &cz_font_6x8, c, CZ_BLACK);
}

static void draw_tabs(void)
{
    cz_gfx_fill_rect(RX, CZ_UI_APP_Y, RW, 11, CZ_BLACK);
    for (int i = 0; i < M_COUNT; i++) {
        int x = RX + 2 + i * 46;
        if (i == u.mode)
            cz_gfx_fill_rect(x - 2, CZ_UI_APP_Y, 44, 11, V_BLUE_DIM);
        cz_gfx_text(x + 20 - cz_gfx_text_width(MODES[i], &cz_font_6x8) / 2, CZ_UI_APP_Y + 2, MODES[i], &cz_font_6x8,
                    i == u.mode ? CZ_WHITE : V_BLUE_MID, i == u.mode ? V_BLUE_DIM : CZ_BLACK);
    }
}

static void note_name(int midi, char *out, size_t size)
{
    static const char *const N[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    snprintf(out, size, "%s%d", N[midi % 12], midi / 12 - 1);
}

static void draw_status(void)
{
    char t[48], what[28] = "", n[8];
    const int y = CZ_UI_APP_Y + 14;
    if (u.mode == M_PLAY) {
        if (u.n_keys)
            note_name(u.keys[u.n_keys - 1].midi, n, sizeof(n));
        snprintf(what, sizeof(what), "%s %s%s", u.vowel >= 0 ? vowel_name(u.vowel, false) : "~",
                 u.whisper ? "whisper" : u.creak ? "creak" : "", u.n_keys ? n : "");
    } else if (u.mode == M_SPEAK) {
        snprintf(what, sizeof(what), "%dHz x%.1f", (int)(u.pitch + 0.5), u.tempo);
    } else if (u.mode == M_SING) {
        snprintf(what, sizeof(what), "%d bpm", (int)SONGS[u.song].bpm);
    } else {
        snprintf(what, sizeof(what), "%d bpm", (int)(s.beat.bpm + 0.5));
    }
    cz_gfx_fill_rect(RX, y, RW, 8, CZ_BLACK);
    snprintf(t, sizeof(t), "%s  %s", u.voice == OWN ? u.mine.name : VOICES[u.voice], what);
    label(RX + 2, y, t, V_LABEL);
    if (s.failed)
        snprintf(t, sizeof(t), "no sound");
    else if (!s.asleep)
        snprintf(t, sizeof(t), "%dk CPU %d%%", RATES[s.rate] / 1000, s.load);
    else
        t[0] = 0;
    cz_gfx_text_right(RX + RW - 1, y, t, &cz_font_6x8, s.failed ? V_RED : V_BLUE_MID, CZ_BLACK);
}

/* ---- play: a keyboard with the keys that play it */
static const struct {
    u16 code;
    int8_t note;
    char name;
} PIANO[] = {{CZ_KEY_A, 0, 'A'},  {CZ_KEY_W, 1, 'W'},  {CZ_KEY_S, 2, 'S'},  {CZ_KEY_E, 3, 'E'},  {CZ_KEY_D, 4, 'D'},
             {CZ_KEY_F, 5, 'F'},  {CZ_KEY_T, 6, 'T'},  {CZ_KEY_G, 7, 'G'},  {CZ_KEY_Y, 8, 'Y'},  {CZ_KEY_H, 9, 'H'},
             {CZ_KEY_U, 10, 'U'}, {CZ_KEY_J, 11, 'J'}, {CZ_KEY_K, 12, 'K'}, {CZ_KEY_O, 13, 'O'}, {CZ_KEY_L, 14, 'L'}};

static int key_midi(int note)
{
    return 48 + (u.body == CH_MALE ? -12 : 0) + 12 * u.octave + note;
}

static void draw_play(int h)
{
    static const int8_t WHITE_X[12] = {0, -1, 1, -2, 2, 3, -4, 4, -5, 5, -6, 6};
    const int kw = 20, top = TOP + 2, tall = h - 4;
    cz_gfx_fill_rect(RX, TOP, RW, h, CZ_BLACK);
    for (int black = 0; black < 2; black++)
        for (int i = 0; i < CH_COUNT(PIANO); i++) {
            int note = PIANO[i].note, pos = WHITE_X[note % 12];
            if ((note % 12 && pos < 0) != black)
                continue;
            bool on = false;
            for (int k = 0; k < u.n_keys; k++)
                on |= u.keys[k].midi == key_midi(note);
            int x = RX + 2 + kw * ((black ? -pos : pos) + 7 * (note / 12)) - (black ? 6 : 0);
            int w = black ? 13 : kw - 1, hh = black ? tall * 5 / 9 : tall;
            char t[2] = {PIANO[i].name, 0};
            cz_color_t bg = on ? V_GREEN : black ? CZ_BLACK : CZ_RGB(24, 48, 64);
            cz_gfx_fill_rect(x, top, w, hh, bg);
            cz_gfx_rect(x, top, w, hh, on ? V_GREEN : V_BLUE_MID);
            cz_gfx_text(x + w / 2 - 2, top + hh - 10, t, &cz_font_5x7, on ? CZ_BLACK : V_LABEL, bg);
        }
}

/* ---- speak: the line, and the sounds passing by */
static const char *sound_name(const char *ipa)
{
    static const char *const T[][2] = {
        {"ɑ", "ah"}, {"æ", "ae"}, {"ʌ", "uh"}, {"ə", "uh"}, {"ɔ", "aw"}, {"aʊ", "ow"}, {"aɪ", "ai"}, {"ɛ", "eh"},
        {"ɝ", "er"}, {"ɚ", "er"}, {"eɪ", "ei"}, {"ɪ", "ih"}, {"i", "ee"}, {"oʊ", "ou"}, {"ɔɪ", "oi"}, {"ʊ", "uu"},
        {"u", "oo"}, {"ɯ", "u"}, {"ð", "dh"}, {"θ", "th"}, {"ʃ", "sh"}, {"ʒ", "zh"}, {"tʃ", "ch"}, {"dʒ", "j"},
        {"ɹ", "r"}, {"ŋ", "ng"}, {"ɾ", "r"}, {"ɫ", "l"}, {"j", "y"}, {"ɕ", "sh"}, {"tɕ", "ch"}, {"dʑ", "j"},
        {"ɲ", "ny"}, {"ç", "hy"}, {"ɸ", "f"}, {"ʔ", "'"}, {"ɐ", "a"}};
    for (int i = 0; i < CH_COUNT(T); i++)
        if (ch_is(T[i][0], ipa))
            return T[i][1];
    return (uint8_t)ipa[0] < 0x80 ? ipa : "?";
}

static void draw_speak(int h)
{
    cz_gfx_fill_rect(RX, TOP, RW, h, CZ_BLACK);
    char count[16];
    snprintf(count, sizeof(count), "%d/%d", u.phrase + 1, u.n_lines + (u.typed[0] != 0));
    cz_rect_t box = cz_rect_xywh(RX + 3, TOP, RW - 6, 34);
    cz_gfx_text_box(&box, line(), &cz_font_8x16, speaking() ? CZ_WHITE : V_LABEL, CZ_BLACK, CZ_ALIGN_LEFT, 0, true);
    const int y = TOP + 38, x0 = RX + 40;
    cz_gfx_hline(RX, y - 2, RW, V_FRAME);
    if (!speaking()) {
        label(RX + 3, y + 2, "Enter: speak", V_BLUE_MID);
        cz_gfx_text_right(RX + RW - 2, y + 2, count, &cz_font_6x8, V_BLUE_MID, CZ_BLACK);
        return;
    }
    float t = (float)(u.clock - u.start);
    int free = RX; /* where the next name has room */
    cz_gfx_vline(x0, y, 12, V_AMBER);
    for (int i = 0; i < u.plan.n; i++) {
        const ch_time *p = &u.plan.t[i];
        int a = x0 + (int)((p->t0 - t) * 150.0f), b = x0 + (int)((p->t1 - t) * 150.0f);
        if (b <= RX || a >= RX + RW)
            continue;
        a = CZ_MAX(a, RX);
        bool now = t >= p->t0 && t < p->t1;
        cz_color_t c = now ? V_AMBER : p->vowel ? V_GREEN : V_BLUE;
        cz_gfx_fill_rect(a, y + 10, CZ_MIN(b, RX + RW) - a - 1, 2, c);
        const char *name = sound_name(p->ipa);
        int w = cz_gfx_text_width(name, &cz_font_6x8);
        if (a >= free && a + w < RX + RW) {
            label(a, y + 1, name, c);
            free = a + w + 1;
        }
    }
}

/* ---- sing: the notes as bars, the words on them */
static void draw_sing(int h)
{
    const song *g = &SONGS[u.song];
    int n = song_notes(), lo = 127, hi = 0;
    double beat = 60.0 / g->bpm, t = speaking() ? u.clock - u.start - 0.4 : 0.0, at = 0.0;
    cz_gfx_fill_rect(RX, TOP, RW, h, CZ_BLACK);
    cz_gfx_text_fit(RX + 3, TOP - 1, u.own[0] ? u.own : g->name, RW - 6, &cz_font_8x16, V_LABEL, CZ_BLACK);
    for (int i = 0; i < n; i++) {
        lo = CZ_MIN(lo, (int)g->notes[i].midi);
        hi = CZ_MAX(hi, (int)g->notes[i].midi);
    }
    const int y0 = TOP + 16, y1 = TOP + h - 13;
    const double px = 62.0, x0 = RX + (speaking() ? 40 : 6); /* per second */
    for (int i = 0; i < n; i++) {
        double len = g->notes[i].beats * beat;
        int a = (int)(x0 + (at - t) * px), b = (int)(x0 + (at + len - t) * px) - 1;
        bool now = speaking() && t >= at && t < at + len;
        at += len;
        if (b <= RX || a >= RX + RW)
            continue;
        int y = y1 - (int)((g->notes[i].midi - lo) * (y1 - y0) / CZ_MAX(1, hi - lo));
        int ca = CZ_MAX(a, RX), cb = CZ_MIN(b, RX + RW);
        cz_gfx_fill_rect(ca, y, cb - ca, 3, now ? V_AMBER : V_GREEN);
        const char *w = u.sung.s[i].melisma ? "" : u.sung.s[i].text;
        if (a >= RX && a + cz_gfx_text_width(w, &cz_font_6x8) <= RX + RW)
            label(a, y + 4, w, now ? CZ_WHITE : V_LABEL);
    }
    if (speaking())
        cz_gfx_vline((int)x0, y0, y1 - y0 + 3, V_AMBER);
}

/* ---- beat: a row for each sound, a column for each step */
static void draw_beat(int h)
{
    const int rh = 7, x0 = RX + 30, y0 = TOP + 9, n = s.beat.n, cw = CZ_MIN(10, (RW - 32) / CZ_MAX(1, n));
    int now = ch_player_step(&s.beat, u.clock);
    char t[40];
    cz_gfx_fill_rect(RX, TOP, RW, h, CZ_BLACK);
    snprintf(t, sizeof(t), "%d/%d %s", u.preset + 1, CH_N_PRESETS, ch_beat_presets[u.preset].name);
    label(RX + 2, TOP - 1, t, V_LABEL);
    for (int r = 0; r < CH_N_SOUNDS; r++) {
        snprintf(t, sizeof(t), "%d", (r + 1) % 10);
        cz_gfx_text(RX + 1, y0 + r * rh, t, &cz_font_5x7, V_BLUE_MID, V_BLUE_MID);
        cz_gfx_text(RX + 10, y0 + r * rh, ch_sounds[r].id, &cz_font_5x7, V_LABEL, V_LABEL);
        for (int i = 0; i < n; i++) {
            bool on = s.beat.steps[i].sound == r;
            cz_gfx_fill_rect(x0 + i * cw, y0 + r * rh, cw - 1, rh - 1,
                             on ? (i == now ? CZ_WHITE : V_AMBER) : i == now ? V_BLUE_DIM
                             : i % 4 == 0                                    ? CZ_RGB(16, 52, 76)
                                                                             : CZ_RGB(8, 28, 40));
        }
    }
}

static void footer(void)
{
    static const char *const T[M_COUNT] = {
        "A-L:sing 0-9:vowel Z/X:octave M:words  /:keys", "Enter:speak T/J:type Up/Dn:line L/R:pitch /:keys",
        "Enter:sing Up/Dn:song T/J:own words  /:keys", "Enter:play 0-9:hit Up/Dn:beat L/R:tempo /:keys"};
    ak_draw_footer(T[u.mode]);
}

/* every key of the mode, until a key is pressed */
static void help(void)
{
    static const char *const ALL[] = {"Tab", "next screen: play, speak, sing, beat", "N", "voice: man, woman, child, voice.txt",
                                      "V", "picture: folds, spectrum, tube ...", "B", "whole head / mouth and throat",
                                      "Esc", "leave", NULL};
    static const char *const OWN[M_COUNT][15] = {
        {"A..L W..O", "sing a note while held", "Z X", "an octave down, up", "0..9", "vowels", "Fn+arrows",
         "between the vowels", "Q R C", "whisper, creak, vibrato", "- =", "less, more breath", "M I",
         "words to sing (I: romaji)", NULL},
        {"Enter", "speak, stop", "Up Dn", "choose a line", "T J", "own text (J: romaji to kana)", "L R", "pitch", "- =",
         "slower, faster", NULL},
        {"Enter", "sing, stop", "Up Dn", "choose a song", "T J", "own words (J: romaji to kana)", NULL},
        {"Enter", "play, stop", "Up Dn", "choose a beat", "L R", "tempo", "0..9", "one sound", NULL}};
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H, CZ_BLACK);
    label(6, CZ_UI_APP_Y + 3, MODES[u.mode], CZ_WHITE);
    int y = CZ_UI_APP_Y + 15;
    for (int part = 0; part < 2; part++, y += 3)
        for (const char *const *p = part ? ALL : OWN[u.mode]; *p; p += 2, y += 10) {
            label(6, y, p[0], V_AMBER);
            label(74, y, p[1], V_LABEL);
        }
    ak_draw_footer("any key: back");
    cz_gfx_present();
    cz_ui_event_t ev;
    do
        cz_ui_get_event(&ev, -1);
    while (ev.type != CZ_UI_EV_QUIT && !(ev.type == CZ_UI_EV_KEY && ev.key.action == CZ_KEY_PRESSED));
    u.leave = ev.type == CZ_UI_EV_QUIT;
    u.dirty = true;
}

/* the voice goes first: let it run between the parts of a picture. Returns the time after that. */
static u64 breathe(u64 since)
{
    u.busy += (int)(cz_time_us() - since);
    cz_yield();
    return cz_time_us();
}

static void draw(bool all)
{
    static void (*const PANEL[M_COUNT])(int) = {draw_play, draw_speak, draw_sing, draw_beat};
    if (all) {
        cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H, CZ_BLACK);
        draw_tabs();
        footer();
    }
    u64 t = cz_time_us();
    draw_status();
    PANEL[u.mode](VIS_Y(u.mode) - TOP - 2);
    t = breathe(t);
    vis_head(0, CZ_UI_APP_Y, u.whole);
    t = breathe(t);
    vis_instrument(RX, VIS_Y(u.mode), VIEW_H[u.mode], u.view);
    cz_gfx_present();
    breathe(t);
}

/* what is heard now: the queue is that much behind the voice */
static void look(double dt)
{
    static float x[VIS_FFT];
    double behind = s.asleep ? 0.0 : (double)cz_audio_stream_queued(s.out) / RATES[s.rate];
    u.clock = s.voice.clock - behind;
    for (int i = s.n_snap - 1; i >= 0 && i > s.n_snap - SNAPS; i--)
        if (s.snap[i % SNAPS].clock <= u.clock + 0.01 || i == s.n_snap - SNAPS + 1 || i == 0) {
            u.shown = s.snap[i % SNAPS];
            break;
        }
    u32 end = s.n_heard - (u32)CZ_MIN(behind * RATES[s.rate], HEARD - VIS_FFT);
    for (u32 i = 0; i < VIS_FFT; i++)
        x[i] = s.asleep || end < VIS_FFT ? 0.0f : s.heard[(end - VIS_FFT + i) % HEARD];
    vis_update(&u.shown, x, RATES[s.rate], dt);
}

/* ================================================================ keys */

static void set_mode(int m)
{
    silence();
    u.mode = m;
    s.ahead = m == M_SPEAK || m == M_SING ? AHEAD_PLAN : AHEAD_KEYS;
    cz_ui_set_text_input(m == M_PLAY); /* every letter is a key of the instrument there */
    ready();
    u.dirty = true;
}

/* kernels before 2026-12-27 do not have it */
extern __typeof__(cz_ui_input_kana) cz_ui_input_kana CZ_WEAK;

/* A line of text from the keyboard; kana: romaji becomes hiragana, at once and with kanji where the kernel has SKK. */
static bool type(const char *title, char *out, size_t size, bool kana, bool kanji)
{
    char in[160] = "";
    silence();
    int n = kana && kanji && cz_ui_input_kana ? cz_ui_input_kana(title, "romaji:", in, sizeof(in))
                                              : cz_ui_input(title, kana ? "romaji:" : "text:", in, sizeof(in), false);
    u.dirty = true;
    if (n < 0)
        return false;
    if (kana)
        ch_romaji(in, out, (int)size);
    else
        snprintf(out, size, "%s", in);
    return true;
}

static void note_on(u16 code, int midi)
{
    for (int i = 0; i < u.n_keys; i++)
        if (u.keys[i].code == code)
            return;
    if (u.n_keys == CH_COUNT(u.keys))
        return;
    u.keys[u.n_keys].code = code;
    u.keys[u.n_keys++].midi = midi;
    if (u.syl.n) {
        ch_singer_on(&u.singer, &s.voice, midi, 60 + 8 * u.drive);
    } else {
        s.voice.source.f0 = ch_midi_to_hz(midi);
        if (s.voice.gate < 0.05)
            s.voice.f0 = s.voice.source.f0; /* a new note starts at its pitch */
        s.voice.gate_target = 1.0;
    }
    wake();
}

static void note_off(u16 code)
{
    for (int i = 0; i < u.n_keys; i++) {
        if (u.keys[i].code != code)
            continue;
        int midi = u.keys[i].midi;
        memmove(&u.keys[i], &u.keys[i + 1], sizeof(u.keys[0]) * (size_t)(--u.n_keys - i));
        if (u.syl.n)
            ch_singer_off(&u.singer, &s.voice, midi);
        else if (u.n_keys)
            s.voice.source.f0 = ch_midi_to_hz(u.keys[u.n_keys - 1].midi);
        else
            s.voice.gate_target = 0.0;
        wake();
        return;
    }
}

static int digit(u16 code)
{
    return code >= CZ_KEY_1 && code <= CZ_KEY_0 ? code - CZ_KEY_1 : -1;
}

static void key_play(const cz_key_event_t *k)
{
    int d = digit(k->code);
    if (k->action == CZ_KEY_RELEASED) {
        note_off(k->code);
        return;
    }
    double step = 0.05;
    switch (k->code) {
    case CZ_KEY_UP: u.f1 *= (float)(1.0 - step); break;
    case CZ_KEY_DOWN: u.f1 *= (float)(1.0 + step); break;
    case CZ_KEY_LEFT: u.f2 *= (float)(1.0 + step); break;
    case CZ_KEY_RIGHT: u.f2 *= (float)(1.0 - step); break;
    default:
        if (k->action != CZ_KEY_PRESSED)
            return;
        if (d >= 0) {
            pick_vowel(d);
            return;
        }
        for (int i = 0; i < CH_COUNT(PIANO); i++)
            if (PIANO[i].code == k->code) {
                note_on(k->code, key_midi(PIANO[i].note));
                return;
            }
        switch (k->code) {
        case CZ_KEY_Z: u.octave = CZ_MAX(-1, u.octave - 1); return;
        case CZ_KEY_X: u.octave = CZ_MIN(2, u.octave + 1); return;
        case CZ_KEY_Q: u.whisper = !u.whisper; break;
        case CZ_KEY_R: u.creak = !u.creak; break;
        case CZ_KEY_C: u.vibrato = !u.vibrato; break;
        case CZ_KEY_MINUS: u.drive = CZ_MAX(0, u.drive - 1); break;
        case CZ_KEY_EQUAL: u.drive = CZ_MIN(8, u.drive + 1); break;
        case CZ_KEY_M:
        case CZ_KEY_I:
            if (type("Words to sing, empty: the vowel", u.words, sizeof(u.words), k->code == CZ_KEY_I, false)) {
                ch_syls_free(&u.syl);
                memset(&u.syl, 0, sizeof(u.syl));
                ch_lyrics(u.words, &u.syl);
                ch_singer_lyrics(&u.singer, u.syl.s, u.syl.n);
            }
            return;
        default: return;
        }
        double f0 = s.voice.source.f0;
        source();
        s.voice.source.f0 = f0;
        return;
    }
    u.f1 = (float)ch_clamp(u.f1, 230, 1250);
    u.f2 = (float)ch_clamp(u.f2, 700, 3500);
    u.vowel = -1;
    aim();
}

static void key_speak(const cz_key_event_t *k)
{
    int n = u.n_lines + (u.typed[0] != 0);
    switch (k->code) {
    case CZ_KEY_UP: u.phrase = (u.phrase + n - 1) % n; silence(); break;
    case CZ_KEY_DOWN: u.phrase = (u.phrase + 1) % n; silence(); break;
    case CZ_KEY_LEFT: u.pitch = CZ_MAX(60.0, u.pitch / 1.06); break;
    case CZ_KEY_RIGHT: u.pitch = CZ_MIN(500.0, u.pitch * 1.06); break;
    case CZ_KEY_MINUS: u.tempo = CZ_MAX(0.5, u.tempo - 0.1); break;
    case CZ_KEY_EQUAL: u.tempo = CZ_MIN(2.0, u.tempo + 0.1); break;
    case CZ_KEY_T:
    case CZ_KEY_J:
        if (type("Say", u.typed, sizeof(u.typed), k->code == CZ_KEY_J, true)) {
            u.phrase = u.typed[0] ? u.n_lines : 0;
            speak();
        }
        break;
    case CZ_KEY_ENTER:
    case CZ_KEY_SPACE:
        if (speaking())
            silence();
        else
            speak();
        break;
    default: break;
    }
}

static void key_sing(const cz_key_event_t *k)
{
    const int n = CH_COUNT(SONGS);
    switch (k->code) {
    case CZ_KEY_UP:
    case CZ_KEY_DOWN:
        silence();
        u.song = (u.song + (k->code == CZ_KEY_UP ? n - 1 : 1)) % n;
        u.own[0] = 0;
        read_song();
        break;
    case CZ_KEY_T:
    case CZ_KEY_J:
        if (type("Own words, empty: the song's", u.own, sizeof(u.own), k->code == CZ_KEY_J, false)) {
            read_song();
            if (song_notes())
                sing();
        }
        break;
    case CZ_KEY_ENTER:
    case CZ_KEY_SPACE:
        if (speaking())
            silence();
        else if (song_notes())
            sing();
        break;
    default: break;
    }
}

static void key_beat(const cz_key_event_t *k)
{
    int d = digit(k->code);
    if (d >= 0 && k->action == CZ_KEY_PRESSED) {
        ch_gestures hit = {0};
        ch_step st = {(int8_t)d, CH_BASS_NOTE, true};
        ch_beat_hit(&hit, st, u.body, ch_sounds[d].latency + 0.01, 0.4);
        ch_voice_schedule(&s.voice, &hit, 0.0);
        ch_gestures_free(&hit);
        wake();
        return;
    }
    switch (k->code) {
    case CZ_KEY_UP: u.preset = (u.preset + CH_N_PRESETS - 1) % CH_N_PRESETS; load_beat(); break;
    case CZ_KEY_DOWN: u.preset = (u.preset + 1) % CH_N_PRESETS; load_beat(); break;
    case CZ_KEY_LEFT: ch_player_tempo(&s.beat, s.beat.bpm - 4, s.beat.swing); break;
    case CZ_KEY_RIGHT: ch_player_tempo(&s.beat, s.beat.bpm + 4, s.beat.swing); break;
    case CZ_KEY_ENTER:
    case CZ_KEY_SPACE:
        if (s.beat.playing) {
            silence();
        } else {
            ch_player_start(&s.beat, s.voice.clock);
            wake();
        }
        break;
    default: break;
    }
}

/* false: leave the app */
static bool on_key(const cz_key_event_t *k)
{
    if (k->action == CZ_KEY_PRESSED) {
        switch (k->code) {
        case CZ_KEY_ESC: return false;
        case CZ_KEY_TAB: set_mode((u.mode + (k->mods & CZ_MOD_SHIFT ? M_COUNT - 1 : 1)) % M_COUNT); return true;
        case CZ_KEY_V: u.view = (u.view + 1) % VIS_COUNT; return true;
        case CZ_KEY_SLASH:
            silence();
            help();
            return !u.leave;
        case CZ_KEY_B: u.whole = !u.whole; return true;
        case CZ_KEY_N:
            choose_voice((u.voice + 1) % (CH_N_BODY + (u.mine.name[0] != 0)));
            new_voice();
            return true;
        default: break;
        }
    }
    if (u.mode == M_PLAY)
        key_play(k);
    else if (k->action != CZ_KEY_RELEASED)
        (u.mode == M_SPEAK ? key_speak : u.mode == M_SING ? key_sing : key_beat)(k);
    return true;
}

/* ================================================================ */

/* the lines of a file in the app's folder: a phrase, or a phrase, a tab and its sounds */
static void load_lines(const char *name, char **text)
{
    size_t n;
    if (cz_read_file(name, text, &n) < 0)
        *text = NULL;
    ch_said *x = *text ? malloc(sizeof(*x) * MAX_SOUNDS) : NULL;
    for (char *p = *text; x && *p && u.n_lines < CH_COUNT(u.lines);) {
        char *end = p + strcspn(p, "\r\n"), *tab;
        bool more = *end;
        *end = 0;
        tab = strchr(p, '\t');
        if (tab)
            *tab++ = 0;
        if (tab && !ch_said_read(tab, 200.0, 1.0, x, MAX_SOUNDS)) {
            CZ_LOGW("chimera", "%s: not a reading: %s", name, p);
        } else if (*p) {
            u.sounds[u.n_lines] = tab;
            u.lines[u.n_lines++] = p;
        }
        p = end + more;
    }
    free(x);
}

/* readings.txt, the built-in phrases, phrases.txt; voice.txt; cmudict.txt */
static void load_files(void)
{
    size_t n;
    char *own;
    load_lines("readings.txt", &u.files[0]);
    for (int i = 0; i < CH_COUNT(PHRASES) && u.n_lines < CH_COUNT(u.lines); i++)
        u.lines[u.n_lines++] = PHRASES[i];
    load_lines("phrases.txt", &u.files[1]);
    if (cz_read_file("voice.txt", &own, &n) >= 0) {
        if (!ch_own_read(&u.mine, own)) {
            CZ_LOGW("chimera", "voice.txt: a line is missing or a number out of range");
            u.mine.name[0] = 0;
        }
        free(own);
    }
    if (cz_read_file("cmudict.txt", &u.dict, &n) < 0)
        u.dict = NULL;
    ch_text_dict(u.dict);
}

static void run(void)
{
    cz_ui_event_t ev;
    u64 last = cz_time_us();
    int quiet = 0;
    bool ticking = false;
    set_mode(M_PLAY);
    for (;;) {
        if (u.dirty || !ticking) {
            look(0.0);
            draw(u.dirty);
            u.dirty = false;
        }
        bool want = !s.asleep || quiet > 0;
        if (want != ticking)
            cz_ui_set_tick(want ? u.frame : 0);
        if (want && !ticking)
            last = cz_time_us();
        ticking = want;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT)
            return;
        if (type == CZ_UI_EV_REDRAW)
            u.dirty = true;
        if (s.slow && !slower()) {
            ak_message("CHIMERA", "No sound output");
            return;
        }
        if (type == CZ_UI_EV_KEY && !on_key(&ev.key))
            return;
        if (type == CZ_UI_EV_KEY && !s.asleep)
            quiet = 1000 / FRAME_MS; /* a second more, for the trails to fade */
        if (type == CZ_UI_EV_TICK) {
            u64 now = cz_time_us();
            u.busy = 0;
            look((double)(now - last) / 1e6);
            u.busy = (int)(cz_time_us() - now);
            last = now;
            draw(false);
            /* fewer pictures where they would take more than the voice leaves */
            int frame = (int)ch_clamp(u.busy / 10 / ch_max(8, 85 - (s.asleep ? 0 : s.load)), FRAME_MS, 250);
            if (abs(frame - u.frame) > u.frame / 4) {
                u.frame = frame;
                cz_ui_set_tick(frame);
            }
            quiet = s.asleep ? quiet - 1 : 1000 / FRAME_MS;
        }
    }
}

static void chimera_main(void *arg)
{
    (void)arg;
    u.view = (int)ch_clamp(cz_setting_get_int("view", VIS_SPECTRUM), 0, VIS_COUNT - 1);
    u.whole = cz_setting_get_int("head", 0) != 0;
    u.vowel = 4; /* "ah" */
    u.drive = 3;
    u.vibrato = true;
    u.tempo = 1.0;
    u.start = -1.0;
    u.frame = FRAME_MS;
    cz_ui_set_title("CHIMERA");
    cz_sem_init(&s.wake, 0);
    int rate = cz_setting_get_int("rate", RATES[0]);
    while (s.rate + 1 < CH_COUNT(RATES) && RATES[s.rate] > rate)
        s.rate++;
    load_files();
    int voice = cz_setting_get_int("voice", CH_FEMALE);
    choose_voice(voice >= 0 && voice < CH_N_BODY + (u.mine.name[0] != 0) ? voice : CH_FEMALE);
    int r = cz_audio_stream_open(&s.out, "chimera", RATES[s.rate], 1, 0);
    if (r < 0) {
        ak_message("CHIMERA", "No sound output");
        return;
    }
    if (!vis_init(u.body, body()) || !new_voice()) {
        cz_audio_stream_close(s.out);
        ak_message("CHIMERA", "Not enough memory");
        return;
    }
    choose_arithmetic();
    read_song();
    load_beat();
    s.thread = cz_thread_create("chimera voice", sound_thread, NULL, 0, CZ_PRIO_HIGH);
    if (s.thread)
        run();
    s.quit = true;
    cz_sem_post(&s.wake);
    if (s.thread)
        cz_thread_join(s.thread);
    if (s.out) {
        cz_audio_stream_flush(s.out);
        cz_audio_stream_close(s.out);
    }
    if (u.yomi) {
        cz_yomi_close(u.yomi);
        free(u.yomi_one);
    }
    if (u.dic) {
        ch_dic_close(u.dic);
        free(u.dic_data);
        cz_close(u.dic_file);
    }
    cz_setting_set_int("voice", u.voice);
    cz_setting_set_int("view", u.view);
    cz_setting_set_int("head", u.whole);
    cz_settings_save();
}

CZ_ELF_APP_ICON = {CHIMERA_ICON};
CZ_ELF_APP("chimera", .title = "CHIMERA", .glyph = 'C', .color = CZ_RGB(0x1f, 0x5f, 0x8c), .main = chimera_main);
