/* Host tests of apps/chimera's engine. With the path of golden data (golden.py) it is also compared with upstream's
 * own output; the port computes in double like upstream, so the difference is rounding. */
#include <stdio.h>
#include <stdlib.h>

#include "ch_beat.h"
#include "ch_dic.h"
#include <cz/yomi.h>
#include "ch_ja.h"
#include "ch_sing.h"
#include "ch_voice.h"

static int failures;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            failures++;                                                                                                \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

static double num(FILE *f)
{
    double x = NAN;
    if (fscanf(f, "%lf", &x) != 1)
        CHECK(0, "bad golden data");
    return x;
}

static FILE *open_in(const char *dir, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    CHECK(f, "cannot open %s", path);
    return f;
}

static double worst;
static void same(const char *what, int c, double want, double got)
{
    double d = fabs(want - got) / fmax(1e-3, fmax(fabs(want), fabs(got)));
    if (!(d <= worst))
        worst = d;
    CHECK(d < 1e-7, "posture %d %s: %.12g, upstream %.12g", c, what, got, want);
}

static void same_line(const char *what, int c, FILE *f, const ch_line *l)
{
    int n = (int)num(f);
    CHECK(n == 0 || n == 2 * l->n, "posture %d %s: %d points, upstream %d", c, what, l->n, n / 2);
    for (int i = 0; i < n; i++) {
        double want = num(f);
        if (n == 2 * l->n)
            same(what, c, want, i & 1 ? l->p[i / 2].y : l->p[i / 2].x);
    }
}

static void golden_geometry(const char *dir)
{
    FILE *f = open_in(dir, "geometry.txt");
    static ch_tract t;
    static ch_frame fr;
    int body, cases = 0;
    while (f && failures < 20 && fscanf(f, "%d", &body) == 1) {
        double a[CH_N_ARTIC];
        for (int k = 0; k < CH_N_ARTIC; k++)
            a[k] = num(f);
        ch_tract_init(&t, &ch_bodies[body]);
        ch_tract_compute(&t, a, &fr);
        int n = (int)num(f);
        CHECK(n == fr.n_grid, "posture %d: grid of %d, upstream %d", cases, fr.n_grid, n);
        for (int i = 0; i < n; i++) {
            double r = num(f), d = num(f), area = num(f), s = num(f);
            same("region", cases, r, fr.grid[i].region);
            same("d", cases, d, fr.grid[i].d);
            same("area", cases, area, fr.grid[i].area);
            same("s", cases, s, fr.grid[i].s);
        }
        const double mine[] = {fr.length, fr.pharynx_length, fr.teeth_s, fr.lip_s, fr.velum_port, fr.lip_area,
                               fr.tongue_radius, fr.tip.x, fr.tip.y, fr.split, t.contact_tip, t.contact_body,
                               t.contact_tip_n.x, t.contact_tip_n.y, t.contact_body_n.x, t.contact_body_n.y};
        for (int i = 0; i < 16; i++) {
            char w[16];
            snprintf(w, sizeof(w), "scalar %d", i);
            same(w, cases, num(f), mine[i]);
        }
        same_line("outer", cases, f, &fr.outer);
        same_line("inner", cases, f, &fr.inner);
        same_line("tongue", cases, f, &fr.tongue);
        same_line("velum", cases, f, &fr.velum);
        same_line("upper lip", cases, f, &fr.upper_lip);
        same_line("lower lip", cases, f, &fr.lower_lip);
        double ph[18], pm[18], or_[18], om[18];
        ch_tract_resample(&t, a, &fr, ph, pm, 18, or_, om, 18);
        same("pharynx length", cases, num(f), fr.pharynx_length);
        same("mouth length", cases, num(f), fr.lip_s - fr.pharynx_length);
        const double *sec[] = {ph, or_, pm, om};
        for (int j = 0; j < 4; j++)
            for (int i = 0; i < 18; i++)
                same("section", cases, num(f), sec[j][i]);
        cases++;
    }
    if (f)
        fclose(f);
    printf("geometry: %d postures, worst relative difference %.1e\n", cases, worst);
}

static ch_voice voice;

static void run_op(FILE *f, const char *op)
{
    ch_voice *v = &voice;
    if (!strcmp(op, "gate")) {
        v->gate_target = num(f);
    } else if (!strcmp(op, "source")) {
        for (int n = (int)num(f); n > 0; n--) {
            int k = (int)num(f);
            double x = num(f);
            double *p[] = {&v->source.f0, &v->source.glide, &v->source.pressure, &v->source.breathiness,
                           &v->source.tension, &v->source.fry, &v->source.roughness, &v->source.vibrato_depth,
                           &v->source.vibrato_rate, &v->source.drift, &v->source.brightness};
            if (k == 11)
                v->source.voiced = x != 0.0;
            else
                *p[k] = x;
        }
        ch_voice_apply_source(v);
    } else if (!strcmp(op, "artic")) {
        int tip = (int)num(f);
        ch_patch p = {0};
        for (int n = (int)num(f); n > 0; n--) {
            int k = (int)num(f);
            ch_patch_set(&p, k, num(f));
        }
        if (tip >= 0)
            v->artic.tip_free = tip;
        ch_artics_target(&v->artic, &p);
    } else if (!strcmp(op, "schedule")) {
        ch_gestures l = {0};
        double off = num(f);
        for (int n = (int)num(f); n > 0; n--) {
            double t0 = num(f), t1 = num(f), ri = num(f), ro = num(f), st = num(f);
            ch_gesture *g = ch_gestures_add(&l, t0, t1, ri, ro, st, "x");
            g->speed = num(f);
            g->release_hold = num(f);
            g->tag = (int)num(f);
            char label[64];
            if (fscanf(f, "%63s", label) != 1)
                CHECK(0, "label");
            for (int m = (int)num(f); m > 0; m--) {
                int k = (int)num(f);
                ch_g_set(g, k, num(f));
            }
        }
        ch_voice_schedule(v, &l, off);
        ch_gestures_free(&l);
    } else if (!strcmp(op, "release")) {
        ch_voice_release(v, (int)num(f));
    } else {
        ch_voice_cancel(v);
    }
}

static void golden_voice(const char *dir)
{
    FILE *f = open_in(dir, "voice.txt");
    char name[64];
    int body, fs, n, ops;
    while (f && fscanf(f, "%63s %d %d %d %d", name, &body, &fs, &n, &ops) == 5) {
        float *out = calloc((size_t)n, sizeof(float)), *want = calloc((size_t)n, sizeof(float));
        CHECK(ch_voice_init(&voice, fs, &ch_bodies[body]), "%s: init", name);
        int i = 0, at;
        char op[16];
        for (int o = 0; o < ops; o++) {
            if (fscanf(f, "%d %15s", &at, op) != 2)
                break;
            ch_voice_render(&voice, out + i, at - i);
            i = at;
            run_op(f, op);
        }
        ch_voice_render(&voice, out + i, n - i);
        ch_voice_free(&voice);
        char file[96];
        snprintf(file, sizeof(file), "voice-%s.f32", name);
        FILE *w = open_in(dir, file);
        if (w) {
            CHECK(fread(want, sizeof(float), (size_t)n, w) == (size_t)n, "%s: short", file);
            fclose(w);
        }
        double peak = 0, err = 0, e2 = 0, w2 = 0;
        int first = -1;
        for (int k = 0; k < n; k++) {
            peak = fmax(peak, fabs(want[k]));
            double d = fabs(out[k] - want[k]);
            if (!(d <= err))
                err = d;
            e2 += d * d;
            w2 += want[k] * want[k];
            if (first < 0 && !(d < 6e-4))
                first = k;
        }
        printf("voice %-18s peak %.3f, largest difference %.1e, %.0f dB below it%s\n", name, peak, err,
               10 * log10(w2 / fmax(e2, 1e-30)), first >= 0 ? "  <-- differs" : "");
        CHECK(first < 0, "%s: differs from sample %d on (%g, upstream %g)", name, first, out[first], want[first]);
        free(out);
        free(want);
    }
    if (f)
        fclose(f);
}

static const char *word_of(FILE *f)
{
    static char w[64];
    if (fscanf(f, "%63s", w) != 1) {
        CHECK(0, "bad golden data");
        w[0] = 0;
    }
    return w;
}

static ch_seg read_seg(FILE *f, bool *known)
{
    const char *w = word_of(f);
    const char *ipa = ch_intern(w, (int)strlen(w));
    if (!ipa)
        *known = false;
    ch_seg s = ch_seg_new(ipa ? ipa : "?");
    s.dur = num(f);
    s.f0 = num(f);
    s.stress = (int8_t)num(f);
    s.word_end = num(f) != 0;
    s.component_start = num(f) != 0;
    return s;
}

static int read_segs(FILE *f, ch_seg *s, int max, bool *known)
{
    int n = (int)num(f);
    CHECK(n <= max, "%d segments", n);
    for (int i = 0; i < n; i++)
        s[i] = read_seg(f, known);
    return n;
}

static double worst_plan;
static int numbers;
static void near(const char *name, int i, const char *what, double want, double got)
{
    double d = fabs(want - got) / fmax(1.0, fabs(want));
    worst_plan = fmax(worst_plan, d);
    numbers++;
    CHECK(d < 3e-6, "%s: gesture %d %s %.8g, upstream %.8g", name, i, what, got, want);
}

/* the plan's gestures against the ones in the file */
static void same_gestures(FILE *f, const char *name, const ch_gestures *g, bool check)
{
    int n = (int)num(f);
    CHECK(!check || n == g->n, "%s: %d gestures, upstream %d", name, g->n, n);
    check = check && n == g->n;
    for (int i = 0; i < n; i++) {
        double h[8];
        for (int k = 0; k < 8; k++)
            h[k] = num(f);
        char label[64];
        strcpy(label, word_of(f));
        uint32_t mask = 0;
        const ch_gesture *x = check ? &g->g[i] : NULL;
        for (int m = (int)num(f); m > 0; m--) {
            int k = (int)num(f);
            double v = num(f);
            mask |= 1u << k;
            if (x)
                near(name, i, label, v, x->v[k]);
        }
        if (!x)
            continue;
        CHECK(mask == x->mask, "%s: gesture %d (%s) drives %x, upstream %x", name, i, label, x->mask, mask);
        const double got[] = {x->t0, x->t1, x->ramp_in, x->ramp_out, x->strength, x->speed, x->release_hold};
        static const char *const what[] = {"t0", "t1", "ramp in", "ramp out", "strength", "speed", "hold"};
        for (int k = 0; k < 7; k++)
            near(name, i, what[k], h[k], got[k]);
    }
}

static bool read_syl(FILE *f, ch_syl *s)
{
    bool known = true;
    ch_seg one[4];
    memset(s, 0, sizeof(*s));
    s->n_onset = (uint8_t)read_segs(f, s->onset, CH_CLUSTER, &known);
    read_segs(f, one, 4, &known);
    s->nucleus = one[0];
    s->n_coda = (uint8_t)read_segs(f, s->coda, CH_CLUSTER, &known);
    s->melisma = num(f) != 0;
    s->phrase_end = num(f) != 0;
    return known;
}

static void golden_plans(const char *dir)
{
    FILE *f = open_in(dir, "planning.txt");
    char kind[16], name[64];
    int plans = 0, skipped = 0;
    while (f && failures < 40 && fscanf(f, "%15s %63s", kind, name) == 2) {
        ch_plan p = {0};
        bool known = true;
        if (!strcmp(kind, "utterance")) {
            ch_seg s[64];
            ch_plan_opts o = ch_plan_defaults((int)num(f), 0, 0);
            o.t0 = num(f);
            o.rate = num(f);
            o.f0 = num(f);
            o.accent = num(f);
            o.intonation = (int)num(f);
            o.open_end = num(f) != 0;
            int n = read_segs(f, s, 64, &known);
            double end = ch_plan_utterance(&p, s, n, &o);
            double want = num(f);
            if (known)
                near(name, -1, "end", want, end);
        } else if (!strcmp(kind, "song")) {
            static ch_note notes[128];
            static ch_syl syl[128];
            int body = (int)num(f);
            double bpm = num(f), t0 = num(f), vib = num(f);
            int n = (int)num(f);
            for (int i = 0; i < n; i++) {
                notes[i].midi = num(f);
                notes[i].beats = num(f);
                known &= read_syl(f, &syl[i]);
            }
            ch_plan_song(&p, notes, syl, n, body, bpm, t0, vib);
            double want = num(f);
            if (known)
                near(name, -1, "end", want, p.end);
        } else {
            int sound = 0, body = (int)num(f);
            while (strcmp(ch_sounds[sound].id, name))
                sound++;
            double f0 = num(f), len = num(f), accent = num(f);
            ch_beat_build(&p.g, sound, body, f0, len, accent);
        }
        if (getenv("CH_LIST") && !strcmp(kind, "song")) /* to compare by hand */
            for (int i = 0; i < p.g.n; i++)
                printf("%d %s %.4f %.4f\n", i, p.g.g[i].label, p.g.g[i].t0, p.g.g[i].t1);
        same_gestures(f, name, &p.g, known);
        plans += known;
        skipped += !known;
        ch_plan_free(&p);
    }
    if (f)
        fclose(f);
    printf("plans: %d compared (%d numbers, worst %.1e), %d with sounds this port has not\n", plans, numbers,
           worst_plan, skipped);
}

static void show(char *out, const ch_seg *s, int n)
{
    out[0] = 0;
    for (int i = 0; i < n && strlen(out) < 200; i++)
        sprintf(out + strlen(out), "%s%s%s ", s[i].ipa, s[i].stress == 1 ? "'" : s[i].stress ? "," : "",
                s[i].component_start ? "+" : "");
}

static void golden_text(const char *dir)
{
    FILE *d = open_in(dir, "cmudict.txt"), *f = open_in(dir, "text.txt");
    static char dict[4000000], line[1024], a[512], b[512];
    int words = 0, lyrics = 0;
    if (!d || !f)
        return;
    dict[fread(dict, 1, sizeof(dict) - 1, d)] = 0;
    fclose(d);
    ch_text_dict(dict);
    while (fgets(line, sizeof(line), f)) {
        bool known = true, is_word = !strcmp(line, "word\n");
        if (!fgets(line, sizeof(line), f))
            break;
        line[strcspn(line, "\n")] = 0;
        if (is_word) {
            ch_seg want[64];
            ch_segs got = {0};
            bool reduce = num(f) != 0;
            int n = read_segs(f, want, 64, &known);
            char low[1024];
            strcpy(low, line);
            for (char *c = low; *c; c++)
                *c |= *c >= 'A' && *c <= 'Z' ? 0x20 : 0;
            bool ascii = true;
            for (char *c = low; *c; c++)
                ascii &= *c > 0;
            ch_word(low, (int)strlen(low), reduce, &got);
            show(a, want, n);
            show(b, got.s, got.n);
            CHECK(!ascii || !strcmp(a, b), "word %s: %s, upstream %s", line, b, a);
            words++;
            ch_segs_free(&got);
        } else {
            ch_syls got = {0};
            ch_lyrics(line, &got);
            int n = (int)num(f);
            CHECK(n == got.n, "lyrics %s: %d syllables, upstream %d", line, got.n, n);
            for (int i = 0; i < n; i++) {
                ch_syl w;
                read_syl(f, &w);
                const char *text = word_of(f);
                if (n != got.n)
                    continue;
                const ch_syl *g = &got.s[i];
                CHECK(!strcmp(text, g->text), "lyrics %s: %s, upstream %s", line, g->text, text);
                show(a, w.onset, w.n_onset);
                show(a + strlen(a), &w.nucleus, 1);
                show(a + strlen(a), w.coda, w.n_coda);
                show(b, g->onset, g->n_onset);
                show(b + strlen(b), &g->nucleus, 1);
                show(b + strlen(b), g->coda, g->n_coda);
                CHECK(!strcmp(a, b), "lyrics %s %d: %s, upstream %s", line, i, b, a);
                CHECK(w.melisma == g->melisma && w.phrase_end == g->phrase_end, "lyrics %s %d: marks", line, i);
            }
            lyrics++;
            ch_syls_free(&got);
        }
        if (!fgets(line, sizeof(line), f))
            break;
    }
    fclose(f);
    ch_text_dict(NULL);
    printf("text: %d words, %d lyrics\n", words, lyrics);
}

/* syllables as upstream's tests/japanese.rs writes them: aspiration as a mark, a held vowel with ~ */
static void sung(const char *text, const char *want)
{
    static char got[1024];
    ch_syls s = {0};
    ch_lyrics(text, &s);
    got[0] = 0;
    for (int i = 0; i < s.n; i++) {
        const ch_syl *y = &s.s[i];
        if (i)
            strcat(got, ".");
        if (y->melisma) {
            strcat(strcat(got, "~"), y->nucleus.ipa);
            continue;
        }
        for (int k = 0; k < y->n_onset; k++)
            strcat(strcat(got, y->onset[k].ipa), y->onset[k].aspirated == 1 ? "ʰ" : "");
        strcat(got, y->nucleus.ipa);
        for (int k = 0; k < y->n_coda; k++)
            strcat(got, y->coda[k].ipa);
    }
    CHECK(!strcmp(got, want), "%s: %s, upstream %s", text, got, want);
    ch_syls_free(&s);
}

static void romaji(void)
{
    static const char *const T[][2] = {{"konnichiwa", "こんにちわ"}, {"kitte, matcha.", "きって, まっちゃ."},
                                       {"Shinkansen", "しんかんせん"}, {"ra-men", "らーめん"}, {"kyou", "きょう"},
                                       {"sampo", "さんぽ"}, {"hon'ya", "ほんや"}, {"jaa fuyu", "じゃあ ふゆ"},
                                       {"onna", "おんな"}, {"tsuki", "つき"}};
    for (int i = 0; i < CH_COUNT(T); i++) {
        char got[64];
        ch_romaji(T[i][0], got, sizeof(got));
        CHECK(!strcmp(got, T[i][1]), "romaji %s: %s", T[i][0], got);
    }
}

/* everything the app can make: finite, not silent, not over full scale, and silent again afterwards */
static double play(double seconds, double *peak)
{
    static float buf[256];
    double e = 0;
    int n = (int)(seconds * voice.fs_out / 256);
    *peak = 0;
    for (int i = 0; i < n; i++) {
        ch_voice_render(&voice, buf, 256);
        e = 0;
        for (int k = 0; k < CH_N_ARTIC; k++) { /* no articulator swings far past its limits */
            double lo = ch_artic_specs[k].min, hi = ch_artic_specs[k].max, x = voice.artic.x[k];
            CHECK(x > lo - 0.15 * (hi - lo) && x < hi + 0.15 * (hi - lo), "articulator %d at %g", k, x);
        }
        for (int k = 0; k < 256; k++) {
            CHECK(isfinite(buf[k]) && fabsf(buf[k]) <= 1.0f, "sample %g", buf[k]);
            *peak = fmax(*peak, fabsf(buf[k]));
            e = fmax(e, fabsf(buf[k]));
        }
        if (failures)
            break;
    }
    return e; /* of the last block */
}

static void sounds(void)
{
    static const char *const SAY[] = {"She sells sea shells, 1984 of them. Really?", "こんにちは。きょうは いい てんきですね。",
                                      "Zyx cardputer's bright-eyed wolves'"};
    static const char SEQ[] = "Pf B t tss kch K ^K P! ! m";
    for (int b = 0; b < CH_N_BODY && !failures; b++) {
        double peak;
        static const struct {
            int rate, coarse;
        } HOW[] = {{32000, 1}, {32000, 4}, {22050, 1}, {22050, 4}}; /* as the app turns it down */
        for (int h = 0; h < CH_COUNT(HOW); h++) {
            CHECK(ch_voice_init_at(&voice, HOW[h].rate, 2, &ch_bodies[b]), "init");
            voice.airway.net.coarse = HOW[h].coarse;
            if (HOW[h].rate < 32000)
                voice.ctrl_every *= 2;
            ch_plan p = {0};
            ch_speak(SAY[b], b, ch_bodies[b].f0, 1.0, &p);
            CHECK(p.end > 1.0 && p.end < 8.0 && p.n > 10, "%s: %.2f s, %d sounds", SAY[b], p.end, p.n);
            ch_voice_schedule(&voice, &p.g, 0.05);
            double rest = (play(p.end, &peak), peak);
            CHECK(rest > 0.05, "%s: peak %.3f", SAY[b], rest);
            double after = play(1.5, &peak);
            CHECK(after < 1e-3 && voice.score.n == 0, "%s: %.2g left after the end, %d gestures", SAY[b], after,
                  voice.score.n);
            ch_plan_free(&p);
            ch_voice_free(&voice);
        }
        CHECK(ch_voice_init(&voice, 32000, &ch_bodies[b]), "init");
        ch_singer s;
        ch_syls l = {0};
        ch_lyrics("さくら star", &l);
        ch_singer_init(&s, b);
        ch_singer_lyrics(&s, l.s, l.n);
        for (int i = 0; i < 6; i++) {
            ch_singer_on(&s, &voice, 57 + i, 100);
            play(0.3, &peak);
            CHECK(peak > 0.03, "live note %d: peak %.3f", i, peak);
            ch_singer_off(&s, &voice, 57 + i);
            play(0.1, &peak);
        }
        double after = play(2.0, &peak);
        CHECK(after < 1e-3, "live notes: %.2g left", after);
        ch_syls_free(&l);
        for (int slow = 0; slow < 2; slow++) { /* as at full speed, and as the app does it at its slowest */
            ch_voice_free(&voice);
            CHECK(ch_voice_init_at(&voice, slow ? 22050 : 32000, 2, &ch_bodies[b]), "init");
            voice.ctrl_every *= 1 + slow;
            ch_player pl = {.body = b, .bpm = 120};
            pl.n = ch_beat_parse(SEQ, pl.steps, CH_MAX_STEPS);
            CHECK(pl.n == CH_N_SOUNDS, "%d steps", pl.n);
            ch_player_start(&pl, voice.clock);
            double loudest = 0;
            for (int i = 0; i < 100; i++) {
                ch_gestures g = {0};
                ch_player_tick(&pl, voice.clock, &g);
                ch_score_add(&voice.score, g.g, g.n, 0.0);
                ch_gestures_free(&g);
                play(0.02, &peak);
                loudest = fmax(loudest, peak);
            }
            CHECK(loudest > 0.05, "beat: peak %.3f", loudest);
        }
        ch_voice_free(&voice);
    }
    printf("sounds: speech, live notes and beats of %d bodies\n", CH_N_BODY);
}

/* the calibrated vowels have the formants they were calibrated to: the whole geometry and network in one number */
static void formants(void)
{
    static ch_airway w;
    static const struct {
        double fs, ok;
    } AT[] = {{64000, 0.08}, {44100, 0.12}};
    for (int q = 0; q < CH_COUNT(AT); q++) {
        double worst = 0;
        for (int b = 0; b < CH_N_BODY; b++) {
            CHECK(ch_airway_init(&w, AT[q].fs, &ch_bodies[b]), "airway");
            for (int i = 0; i < ch_n_vowels; i++) {
                const ch_vowel_row *r = &ch_vowel_table[i];
                ch_patch p;
                ch_artics a;
                float db[200], hz[4] = {0};
                ch_artics_init(&a);
                ch_vowel_artic(r->ipa, b, &p);
                for (int k = 0; k < CH_N_ARTIC; k++)
                    if (ch_patch_has(&p, k))
                        a.x[k] = p.v[k];
                ch_airway_pose(&w, a.x);
                ch_transfer(&w, 50, 20, 200, db);
                ch_peaks(db, 50, 20, 200, hz, 4);
                for (int k = 0; k < 2; k++) {
                    double e = fabs(hz[k] / r->formant[b][k] - 1);
                    worst = fmax(worst, e);
                    CHECK(e < AT[q].ok, "%s %s: F%d %.0f Hz, upstream %d", ch_bodies[b].name, r->ipa, k + 1, hz[k],
                          r->formant[b][k]);
                }
            }
        }
        printf("formants at %.0f Hz: %d vowels, worst difference %.1f %%\n", AT[q].fs, ch_n_vowels, 100 * worst);
    }
}

static void kana(void)
{
    sung("さくら", "sa.kʰɯ.ɾa");
    sung("かえる", "kʰa.e.ɾɯ");
    sung("あいうえお", "a.i.ɯ.e.o");
    sung("なにぬねの", "na.ɲi.nɯ.ne.no");
    sung("まみむめも らりるれろ", "ma.mi.mɯ.me.mo.ɾa.ɾi.ɾɯ.ɾe.ɾo");
    sung("やゆよ わを", "ja.jɯ.jo.wa.o");
    sung("さしすせそ", "sa.ɕi.sɯ.se.so");
    sung("たちつてと", "tʰa.tɕi.tsɯ.tʰe.tʰo");
    sung("はひふへほ", "ha.çi.ɸɯ.he.ho");
    sung("ざじずぜぞ", "dza.dʑi.zɯ.ze.zo");
    sung("ぞう かぜ", "dzo.~o.kʰa.ze");
    sung("だぢづでど", "da.dʑi.zɯ.de.do");
    sung("がぎぐげご ばびぶべぼ", "ga.gi.gɯ.ge.go.ba.bi.bɯ.be.bo");
    sung("ぱぴぷぺぽ", "pʰa.pʰi.pʰɯ.pʰe.pʰo");
    sung("きょう", "kʰjo.~o");
    sung("しゃしん", "ɕa.ɕiŋ.ŋ");
    sung("りょこう", "ɾjo.kʰo.~o");
    sung("ちゃ じゃ にゃ ひゃ みゃ ぎゅ びょ ぴゅ", "tɕa.dʑa.ɲa.hja.mja.gjɯ.bjo.pʰjɯ");
    sung("ふぁ ふぃ ふぇ ふぉ", "ɸa.ɸi.ɸe.ɸo");
    sung("てぃ でぃ とぅ どぅ", "tʰi.di.tʰɯ.dɯ");
    sung("うぃ うぇ うぉ", "wi.we.wo");
    sung("ちぇ しぇ じぇ", "tɕe.ɕe.dʑe");
    sung("ゔぁ ゔぃ ゔ ゔぇ ゔぉ", "va.vi.vɯ.ve.vo");
    sung("つぁ くぁ いぇ でゅ ふゅ", "tsa.kʰwa.je.djɯ.ɸjɯ");
    sung("ファイト", "ɸa.i.tʰo");
    sung("しんぶん", "ɕim.m.bɯŋ.ŋ");
    sung("さんぽ", "sam.m.pʰo");
    sung("もんもん", "mom.m.moŋ.ŋ");
    sung("ぎんこう", "giŋ.ŋ.kʰo.~o");
    sung("まんが", "maŋ.ŋ.ga");
    sung("ほん", "hoŋ.ŋ");
    sung("こんや", "kʰoŋ.ŋ.ja");
    sung("れんあい", "ɾeŋ.ŋ.a.i");
    sung("せんせい", "seŋ.ŋ.se.i");
    sung("かんたん", "kʰan.n.tʰaŋ.ŋ");
    sung("ごりらんど", "go.ɾi.ɾan.n.do");
    sung("さんま", "sam.m.ma");
    sung("こんにちわ", "kʰon.n.ɲi.tɕi.wa");
    sung("はんちょう", "han.n.tɕo.~o");
    sung("あんざい", "an.n.dza.i");
    sung("かんずめ", "kʰan.n.dzɯ.me");
    sung("あざ", "a.za");
    sung("ほーん", "hoŋ.~o.ŋ");
    sung("あんん", "aŋ.ŋ.~ŋ");
    sung("んば", "m.ba");
    sung("んー", "ŋ.~ŋ");
    sung("がっこう", "ga.~a.kʰo.~o");
    sung("きって", "kʰi.~i.tʰe");
    sung("あっ", "aʔ.ʔ");
    sung("あっあ", "aʔ.ʔ.a");
    sung("あっや", "aʔ.ʔ.ja");
    sung("っか", "kʰa");
    sung("コーヒー", "kʰo.~o.çi.~i");
    sung("おかあさん", "o.kʰa.~a.saŋ.ŋ");
    sung("とうきょう", "tʰo.~o.kʰjo.~o");
    sung("せんせい", "seŋ.ŋ.se.i");
    sung("ええ", "e.~e");
    sung("おおきい", "o.~o.kʰi.~i");
    sung("ゆうき", "jɯ.~ɯ.kʰi");
    sung("さ〜くら", "sa.~a.kʰɯ.ɾa");
    sung("かい", "kʰa.i");
    sung("とおい", "tʰo.~o.i");
    sung("おもう", "o.mo.~o");
    sung("おも-う", "o.mo.ɯ");
    sung("お-おきい", "o.o.kʰi.~i");
    sung("さくら-", "sa.kʰɯ.ɾa");
    sung("ヴァイオリン", "va.i.o.ɾiŋ.ŋ");
    sung("ｶﾞｯｺｳ", "ga.~a.kʰo.~o");
    sung("ﾊﾟﾝ ｺｰﾋｰ", "pʰaŋ.ŋ.kʰo.~o.çi.~i");
    sung("ここゝ", "kʰo.kʰo.kʰo");
    sung("はゞ", "ha.ba");
    sung("わたしは", "wa.tʰa.ɕi.ha");
    sung("へや", "he.ja");
    sung("わたしわ", "wa.tʰa.ɕi.wa");
    sung("こんにちは", "kʰon.n.ɲi.tɕi.wa");
    sung("こんばんは", "kʰom.m.baŋ.ŋ.wa");
    sung("さ私く", "sa.kʰɯ");
    sung("わゝ", "wa.wa");
}

/* a voice and a sentence from files: numbers made up for this test */
static const char VOICE[] = "name test\nbase child\npitch 300\nbody 0.65 1 2 4 0.2 0.1\nsource 8 0.1 0.6 0.02 0.4\n"
                            "a 2 5.8 1.8 1.8 0.1 0.8 -0.2 0\ni 3.8 7.8 0.8 1.2 0 0.8 0.5 0\n"
                            "u 2.6 7 0.8 0.5 0.4 0.2 0.3 0\ne 3.3 7 1.2 1.5 0 0.7 0.1 0\r\no 1.8 6.6 1.2 0.6 0.8 0.1 0 0\n";

static void own(void)
{
    static const char MORE[] = "open 0.5 0.1 0.31 0.4 0.3 0.35 0.2 0.03 0.7 0.5\nair 0.5 1 -0.5 0.2 0.1 -1 0.3 -1 0.1\nsound s,z ttX 6.1 ttY 9\r\n"
                               "sound tɕ tbX 3";
    static const char *const BAD_MORE[] = {"open 1 2", "open 0.5 0.1 0.3 0.4 0.3 0.35 0.2 0.03 0.7 9", "air 9 0 0 0 0 0 0 0 0", "sound", "sound s", "sound s ttX", "sound s ttX 99",
                                           "sound s nose 1", "sound qq ttX 6", "sound s,,z ttX 6", "sound s ttX nan",
                                           "sound s, ttX 6\nsound ttX 6"};
    static const char SAID[] = "300 k,100,150,320,60,- o,150,300,320,-1,n,0.9 n,300,360,340,-1,n | ɕ,600,680,0,-1,- "
                               "i,680,760,0,-1,wn t,760,790,300,50,- a,790,1000,280,-1,n";
    static const char *const BAD[] = {"", "x", "300", "300 k", "300 k,1,2,3", "300 k,1,2,3,-1", "300 k,2,1,3,-1,-",
                                      "300 k,1,nan,3,-1,-", "300 qq,1,2,3,-1,-", "300 a,5,9,3,-1,- a,1,2,3,-1,-",
                                      "nan a,1,2,3,-1,-", "300 a,1,inf,3,-1,-", "300 toolongname,1,2,3,-1,-", "300 a,1,2,3,-1,n,", "300 a,1,2,3,-1,n,0", "300 a,1,2,3,-1,n,x"};
    static ch_own_voice v;
    ch_said s[8];
    char text[sizeof(VOICE) + 256];
    CHECK(ch_own_read(&v, VOICE) && v.base == CH_CHILD && !strcmp(v.name, "test") && v.body.f0 == 300, "voice");
    for (size_t cut = 0; cut + 4 < sizeof(VOICE); cut += 3) { /* any part of it: refused, nothing read past the end */
        snprintf(text, sizeof(VOICE), "%.*s", (int)cut, VOICE);
        ch_own_voice w;
        CHECK(!ch_own_read(&w, text), "a voice cut off after %d bytes", (int)cut);
    }
    CHECK(!v.n_cons && v.open.velum == ch_openings_default.velum, "what a short file leaves as it is");
    for (int i = 0; i < CH_COUNT(BAD_MORE); i++) {
        snprintf(text, sizeof(text), "%s%s\n", VOICE, BAD_MORE[i]);
        CHECK(!ch_own_read(&v, text), "taken: %s", BAD_MORE[i]);
    }
    snprintf(text, sizeof(text), "%s", VOICE);
    for (int i = 0; i < 9; i++) /* more consonants than there is room for */
        strcat(text, "sound s,z,t,d,n,k ttX 6\n");
    CHECK(!ch_own_read(&v, text), "54 consonants");
    snprintf(text, sizeof(text), "%s%s", VOICE, MORE);
    CHECK(ch_own_read(&v, text) && v.n_cons == 3 && v.open.voiceless == 0.31 && v.body.ostium == -1, "all of a voice");
    for (int i = 0; i < CH_COUNT(BAD); i++)
        CHECK(ch_said_read(BAD[i], 300, 1, s, 8) == 0, "taken: %s", BAD[i]);
    CHECK(ch_said_read(SAID, 300, 1, s, 6) == 0, "more sounds than there is room for");
    for (int slow = 0; slow < 2; slow++) {
        int n = ch_said_read(SAID, 150, 2, s, 8);
        CHECK(n == 7 && s[1].hz == 160 && fabs(s[6].t1 - 0.5) < 1e-9 && s[3].phrase == 1 && s[4].whispered && s[1].level == 0.9 &&
                  s[2].level == 0, "%d sounds", n);
        n = ch_said_read(SAID, 300, 1, s, 8);
        ch_patch p;
        ch_plan plan = {0};
        double peak;
        ch_phoneme sound;
        ch_own_use(&v);
        CHECK(ch_phoneme_get("z", v.base, &sound) && sound.targets.v[CH_TTX] == 6.1, "the voice's consonant");
        CHECK(ch_vowel_artic("ɯ", v.base, &p) && p.v[CH_TBY] == 7, "the voice's vowel");
        CHECK(ch_plan_said(&plan, s, n, v.base) && plan.n == 7 && fabs(plan.t[6].t1 - 1.0) < 1e-3, "plan: %d", plan.n);
        ch_own_use(NULL);
        CHECK(ch_phoneme_get("z", v.base, &sound) && sound.targets.v[CH_TTX] != 6.1 && ch_open.voiceless == 0.3, "the tables'");
        CHECK(ch_vowel_artic("ɯ", v.base, &p) && p.v[CH_TBY] != 7, "the table's vowel");
        CHECK(ch_voice_init_at(&voice, slow ? 22050 : 32000, 2, &v.body), "init");
        voice.ctrl_every *= 1 + slow;
        voice.source = v.source;
        ch_voice_apply_source(&voice);
        ch_voice_schedule(&voice, &plan.g, 0.0);
        play(0.25, &peak);
        CHECK(peak > 0.03, "peak %.3f", peak);
        CHECK(fabs(voice.f0 - 325) < 15, "pitch %.0f", voice.f0);
        play(0.25, &peak);
        play(0.05, &peak);
        play(0.45, &peak);
        CHECK(peak > 0.03, "after the pause: peak %.3f", peak);
        play(1.5, &peak);
        play(0.5, &peak);
        CHECK(peak < 1e-3 && voice.score.n == 0, "%.2g left, %d gestures", peak, voice.score.n);
        ch_plan_free(&plan);
        ch_voice_free(&voice);
    }
    printf("own: a voice and a sentence from files\n");
}

/* ================================================================ Japanese by rule */

static void rule(void)
{
    static ch_ja_mora m[60];
    static ch_said s[120];
    const ch_ja_rules *r = &ch_ja_rules_default;
    CHECK(ch_ja_read("コ'エガ/キコエマ'スカ？", m, 60) == 9 && m[0].accent && m[2].phrase && !m[1].phrase && m[7].kind == CH_JA_CV &&
              m[8].question && m[8].pause > 0, "marks");
    CHECK(ch_ja_read("がっこう、さんぽ", m, 60) == 7 && m[1].kind == CH_JA_TSU && m[3].vowel == 4 && m[3].pause > 0 && m[5].kind == CH_JA_N,
          "hiragana: u after o");
    CHECK(ch_ja_read("オモウ", m, 60) == 3 && m[2].vowel == 2, "katakana: u stays");
    static const char *const NOT[] = {"", "abc", "あ1", "漢字", "あ漢", "'", "/、。", "\xe3\x81", "_"};
    for (int i = 0; i < CH_COUNT(NOT); i++)
        CHECK(ch_ja_read(NOT[i], m, 60) == 0, "taken: %s", NOT[i]);
    CHECK(ch_ja_read("ああああ", m, 3) == 0, "more moras than there is room for");
    int n = ch_ja_said(m, ch_ja_read("ワタシノ/コ'エデス", m, 60), r, 200, 1, s, 120);
    CHECK(n == 15 && ch_ja_said(m, 8, r, 200, 1, s, 14) == 0, "%d sounds", n);
    n = ch_ja_said(m, 8, r, 200, 1, s, 120);
    double at = 0;
    for (int i = 0; i < n; i++) {
        CHECK(s[i].t0 >= at - 1e-9 && s[i].t1 > s[i].t0, "sound %d: %.3f..%.3f", i, s[i].t0, s[i].t1);
        at = s[i].t1;
    }
    CHECK(!strcmp(s[0].ipa, "w") && s[1].hz < s[3].hz && s[9].hz > s[11].hz, "low, high, and the fall after the accent");
    CHECK(s[n - 1].whispered && s[n - 1].hz == 0, "the u of desu");
    double end = s[n - 1].t1;
    ch_ja_said(m, 8, r, 200, 2, s, 120);
    CHECK(fabs(s[n - 1].t1 - end / 2) < 1e-9, "twice as fast");
    ch_plan p = {0};
    CHECK(ch_plan_said(&p, s, n, CH_FEMALE), "plan");
    ch_plan_free(&p);
    static ch_own_voice v;
    char text[2048];
    snprintf(text, sizeof(text), "%srhythm 90 80 70 90 90 80 60 70 50 10 10 20 20 10\nmelody 1 -4 -2 -1 1 1 -1 -3 0 -2 -2\n"
             "timing 30 20 10 30 10 0.3\nhold 70 60 80 80 80 70 60 90 90 50 60 70 70 60 80 60 70 40 60 45\n", VOICE);
    CHECK(ch_own_read(&v, text) && v.ja.vowel[0] == 0.09 && v.ja.alone == 0.01 && v.ja.low == -4 && v.ja.end == -2 &&
              v.ja.hiss == 0.3 && v.ja.glide == 0.045 && v.ja.question == r->question, "a voice's own rules");
    static const char *const BAD[] = {"rhythm 1 2", "melody 1", "timing 1 2 3 4 5 6", "hold 70"};
    for (int i = 0; i < CH_COUNT(BAD); i++) {
        snprintf(text, sizeof(text), "%s%s\n", VOICE, BAD[i]);
        CHECK(!ch_own_read(&v, text), "taken: %s", BAD[i]);
    }
    printf("rule: kana with accents\n");
}

typedef struct {
    uint8_t *data;
    uint32_t size;
} image;

static bool image_read(void *ctx, uint32_t off, void *to, size_t n)
{
    const image *f = ctx;
    if (off > f->size || n > f->size - off)
        return false;
    memcpy(to, f->data + off, n);
    return true;
}

static void dictionary(const char *path)
{
    static const struct {
        const char *text, *kana;
        int left;
    } T[] = {
        {"私の声が聞こえます。", "ワタシノ/コ'エガ/キコエマ'_ス。", 0},
        {"三百三本です", "サ'ンビャク/サン'ボンデ_ス", 0},
        {"303本、103本", "サ'ンビャク/サン'ボン、ヒャク'/サン'ボン", 0},
        {"コンピュータは", "コンピュ'ータワ", 0},
        {"声鬱", "コ'エ", 1},
        {"", "", 0},
        {"。、", "", 0},
        {"\xe3\x81", "", 2},
    };
    image f = {0};
    char out[2048];
    FILE *file = fopen(path, "rb");
    CHECK(file, "%s", path);
    if (!file)
        return;
    f.data = malloc(1 << 16);
    f.size = (uint32_t)fread(f.data, 1, 1 << 16, file);
    fclose(file);
    ch_dic *d = ch_dic_open(image_read, &f, f.size);
    CHECK(d, "open");
    for (int i = 0; d && i < CH_COUNT(T); i++) {
        int left = ch_dic_kana(d, T[i].text, out, sizeof(out));
        CHECK(!strcmp(out, T[i].kana) && left == T[i].left, "%s: %s, %d", T[i].text, out, left);
    }
    char longer[4000] = "";
    for (int i = 0; i < 1200; i++)
        strcat(longer, "声");
    CHECK(d && ch_dic_kana(d, longer, out, 40) < 0, "no room");
    CHECK(d && ch_dic_kana(d, "99999999999999999999999999999999999", out, sizeof(out)) >= 0, "a long number");
    ch_dic_close(d);
    CHECK(!ch_dic_open(image_read, &f, f.size - 40) && !ch_dic_open(image_read, &f, 20), "a file cut off");
    uint8_t *whole = malloc(f.size);
    memcpy(whole, f.data, f.size);
    unsigned rnd = 1;
    for (int i = 0; i < 3000; i++) { /* damaged: anything may come out, but nothing breaks */
        memcpy(f.data, whole, f.size);
        for (int k = 0; k < 3; k++) {
            rnd = rnd * 1103515245u + 12345u;
            f.data[(rnd >> 8) % f.size] = (uint8_t)(rnd >> 24);
        }
        if ((d = ch_dic_open(image_read, &f, f.size)))
            ch_dic_kana(d, "私の声が三百三本聞こえます。コンピュータは", out, sizeof(out));
        ch_dic_close(d);
    }
    free(whole);
    free(f.data);
    printf("dictionary: kanji to kana\n");
}

static void model(const char *path)
{
    static const struct {
        const char *text, *kana;
        int left;
    } T[] = {
        {"声が聞こえます。", "コエ'ガ/キコエ'マ_ス。", 0},
        {"声が聞こえます", "コエ'ガ/キコエ'マ_ス。", 0},
        {"アイ。アイ？声\nア!", "アイ。アイ？コエ'。ア。", 0},
        {"声鬱", "コエ'。", 1},
        {"Echo が Echo ii。", "エ'ガ/アイ。", 0}, /* a word, a phrase */
        {"echos", "", 5},
        {"", "", 0},
        {"。 ", "", 0},
        {"\xe3\x81", "", 2},
    };
    static const char WORDS[] = "chibi-yomi-words 2\necho\tエ\necho ii\tアイ\n";
    enum { HEAD = 9000 };
    FILE *file = fopen(path, "rb");
    CHECK(file, "%s", path);
    if (!file)
        return;
    uint8_t *data = calloc(1, 8 << 20), whole[HEAD];
    size_t size = fread(data, 1, 8 << 20, file);
    fclose(file);
    char out[2048], longer[1501] = "";
    static const cz_yomi_job job; /* one core, memory from malloc */
    cz_yomi *y = cz_yomi_open(data, size, WORDS);
    CHECK(y, "open");
    for (int i = 0; y && i < CH_COUNT(T); i++) {
        int left = cz_yomi_kana(y, &job, T[i].text, out, sizeof(out), NULL);
        CHECK(!strcmp(out, T[i].kana) && left == T[i].left, "%s: %s, %d", T[i].text, out, left);
    }
    for (int i = 0; i < 500; i++)
        strcat(longer, "声");
    CHECK(y && cz_yomi_kana(y, &job, longer, out, 40, NULL) < 0, "no room");
    CHECK(y && cz_yomi_kana(y, &job, longer, out, sizeof(out), NULL) < 0, "no room for all"); /* 1000 kana */
    longer[600] = 0; /* more than one piece */
    CHECK(y && !cz_yomi_kana(y, &job, longer, out, sizeof(out), NULL) && strlen(out) > 1200, "a long one: %d", (int)strlen(out));
    cz_yomi_close(y);
    CHECK(!cz_yomi_open(data, size - 64, NULL) && !cz_yomi_open(data, 5000, NULL) && !cz_yomi_open(data, 20, NULL), "a file cut off");
    memcpy(whole, data, HEAD);
    unsigned rnd = 1;
    int opened = 0;
    for (int i = 0; i < 3000; i++) { /* damaged names, sizes, places: refused, or read as something */
        memcpy(data, whole, HEAD);
        for (int k = 0; k < 2; k++) {
            rnd = rnd * 1103515245u + 12345u;
            data[(rnd >> 8) % HEAD] = (uint8_t)(rnd >> 24);
        }
        if ((y = cz_yomi_open(data, size, WORDS)) && opened++ < 40)
            cz_yomi_kana(y, &job, "声が", out, sizeof(out), NULL);
        cz_yomi_close(y);
    }
    free(data);
    printf("model: kanji to kana, %d of 3000 damaged ones opened\n", opened);
}

int main(int argc, char **argv)
{
    if (argc > 3) {
        golden_geometry(argv[3]);
        golden_voice(argv[3]);
        golden_plans(argv[3]);
        golden_text(argv[3]);
    }
    kana();
    romaji();
    formants();
    sounds();
    own();
    rule();
    if (argc > 1)
        dictionary(argv[1]);
    if (argc > 2)
        model(argv[2]);
    printf("%s\n", failures ? "FAILED" : "chimera host suite: OK");
    return failures != 0;
}
