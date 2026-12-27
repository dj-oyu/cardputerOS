/* CHIMERA for CardputerOS: singing (see ch_sing.h).
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt).
 *
 * A note's vowel lands on its beat: its onset takes its time from the note before, its coda sounds just before the
 * next onset. A diphthong holds its first vowel and glides at the end. */
#include "ch_sing.h"

#include <stdlib.h>

#define OFFGLIDE 0.2       /* the share of a held diphthong that glides off */
#define CLOSING_SHARE 0.6  /* at most this share of a vowel moves into a closing ending */
#define CLOSING_VELAR 1.2  /* how strongly the tongue heads for a nasal coda, against the vowel's 1 */
#define CLOSING_ALVEOLAR 0.6
#define CLOSING_APPROACH_MAX 0.15
#define MIN_VOWEL 0.05     /* s */
#define MIN_CONSONANT 0.012
#define LIVE_T0 (-0.045)   /* live gestures start now: most of the planner's lead is taken back */
#define HOLD 30.0          /* a held note lasts at most this long (s) */
#define LEAD 0.006

ch_syl *ch_syls_add(ch_syls *l)
{
    static ch_syl sink;
    if (l->n == l->cap && !l->failed) {
        int cap = l->cap ? l->cap * 2 : 32;
        ch_syl *p = realloc(l->s, (size_t)cap * sizeof(*p));
        if (p) {
            l->s = p;
            l->cap = cap;
        } else {
            l->failed = true;
        }
    }
    ch_syl *o = l->n < l->cap ? &l->s[l->n++] : &sink;
    memset(o, 0, sizeof(*o));
    return o;
}

void ch_syls_free(ch_syls *l)
{
    free(l->s);
    memset(l, 0, sizeof(*l));
}

static double spoken(const char *ipa)
{
    ch_phoneme d;
    return ch_phoneme_get(ipa, CH_MALE, &d) ? d.dur : 0.07;
}

/* sung consonants: k times their spoken length, unless the reader gave them one */
static int consonants(ch_seg *out, const ch_seg *in, int n, double k, double hz)
{
    for (int i = 0; i < n; i++) {
        out[i] = in[i];
        if (out[i].dur <= 0.0)
            out[i].dur = spoken(in[i].ipa) * k;
        out[i].f0 = hz;
        out[i].stress = 0;
        out[i].word_end = false;
    }
    return n;
}

static ch_seg nucleus(const char *ipa, double dur, double hz)
{
    ch_seg s = ch_seg_new(ipa);
    s.dur = dur;
    s.f0 = hz;
    s.stress = 1;
    return s;
}

static double total(const ch_seg *s, int n)
{
    double t = 0.0;
    for (int i = 0; i < n; i++)
        t += s[i].dur;
    return t;
}

/* consonants between two vowels shrink when a short note has no room for them */
static void fit(ch_seg *a, int na, ch_seg *b, int nb, double span)
{
    double cons = total(a, na) + total(b, nb), room = span - MIN_VOWEL;
    if (cons <= room || cons <= 0.0)
        return;
    double k = ch_max(0.0, room) / cons;
    for (int i = 0; i < na; i++)
        a[i].dur = ch_max(MIN_CONSONANT, a[i].dur * k);
    for (int i = 0; i < nb; i++)
        b[i].dur = ch_max(MIN_CONSONANT, b[i].dur * k);
}

static void vibrato(ch_gestures *g, double t0, double t1, double depth, int tag)
{
    ch_gesture *v = ch_gestures_add(g, t0 + 0.22, t1, 0.3, 0.06, 4.0, "vibrato");
    ch_g_set(v, CH_VIBRATO, depth)->tag = tag;
}

/* the syllable whose coda ends the chain of held notes that note k is in */
static const ch_syl *chain(const ch_syl *s, int k)
{
    while (k > 0 && s[k].melisma)
        k--;
    return &s[k];
}

static bool nasal_coda(const ch_syl *s)
{
    return s->n_coda &&
           (ch_is(s->coda[0].ipa, "m") || ch_is(s->coda[0].ipa, "n") || ch_is(s->coda[0].ipa, "ŋ"));
}

/* a closing rhyme: the velum comes down over the vowel's end while the tongue heads for the coda */
static void closing_rhyme(ch_gestures *g, double a, double b, double lead, const char *coda, const char *vowel,
                          int body)
{
    double len = ch_min(lead * (b - a), 0.25), pull = 0.0;
    ch_patch v, t = {0};
    if (len > 0.0)
        ch_g_set(ch_gestures_add(g, b - 0.06, b + 0.02, len, 0.03, 2.0, "nasal vowel"), CH_VELUM, 0.3);
    bool known = ch_vowel_artic(vowel, body, &v);
    if (ch_is(coda, "ŋ")) {
        pull = CLOSING_VELAR;
        if (!known || v.v[CH_TBY] < 6.95)
            ch_patch_set(&t, CH_TBY, 7.95);
        if (known && v.v[CH_TBX] > 3.0)
            ch_patch_set(&t, CH_TBX, 2.83);
    } else if (ch_is(coda, "n")) {
        pull = CLOSING_ALVEOLAR;
        ch_patch_set(&t, CH_TBX, 3.2);
        ch_patch_set(&t, CH_TBY, 7.4);
    }
    if (t.mask)
        ch_g_patch(ch_gestures_add(g, b - 0.01, b + 0.02, ch_min(CLOSING_APPROACH_MAX, 0.5 * (b - a)), 0.03, pull,
                                   "approach"),
                   &t);
}

typedef struct {
    ch_seg on[CH_CLUSTER], co[CH_CLUSTER];
    int n_on, n_co;
    double at, vowel_end;
} sung;

/* notes i..j are one phrase, with a breath of its own */
static void phrase(ch_plan *out, const ch_note *notes, const ch_syl *syl, int n, int i, int j, const double *times,
                   sung *w, int body, double beat, double vib)
{
    bool last_phrase = j == n - 1;
    ch_segs segs = {0};
    ch_gestures *g = &out->g;
    double next_onset = INFINITY;
    for (int k = i; k <= j; k++) {
        double hz = ch_midi_to_hz(notes[k].midi);
        w[k].n_on = syl[k].melisma ? 0 : consonants(w[k].on, syl[k].onset, syl[k].n_onset, 0.8, hz);
        const ch_syl *c = chain(syl, k);
        w[k].n_co = k < j && syl[k + 1].melisma ? 0 : consonants(w[k].co, c->coda, c->n_coda, 0.8, hz);
        w[k].at = times[k];
    }
    if (!last_phrase) {
        ch_seg tmp[CH_CLUSTER];
        int m = syl[j + 1].melisma ? 0 : consonants(tmp, syl[j + 1].onset, syl[j + 1].n_onset, 0.8, 0.0);
        next_onset = times[j + 1] - total(tmp, m);
    }
    /* a short breath before the next phrase; after the last one there is time */
    double len = notes[j].beats * beat;
    double end = times[j] + len - ch_min(last_phrase ? 0.05 : 0.12, 0.3 * len);
    double fade = last_phrase ? 0.15 : ch_min(0.15, ch_max(0.0, next_onset - 0.05 - end));
    for (int k = i; k <= j; k++)
        fit(w[k].co, w[k].n_co, k < j ? w[k + 1].on : NULL, k < j ? w[k + 1].n_on : 0,
            (k < j ? times[k + 1] : end) - times[k]);
    double first_onset = total(w[i].on, w[i].n_on);
    for (int k = i; k <= j; k++) {
        const ch_syl *c = chain(syl, k);
        double hz = ch_midi_to_hz(notes[k].midi), note_end = k < j ? times[k + 1] - total(w[k + 1].on, w[k + 1].n_on) : end;
        double v = ch_max(0.02, note_end - times[k] - total(w[k].co, w[k].n_co));
        const char *nuc = syl[k].nucleus.ipa, *off = k < j && syl[k + 1].melisma ? NULL : ch_offglide(nuc);
        for (int m = 0; m < w[k].n_on; m++)
            ch_segs_add(&segs, w[k].on[m]);
        if (off && c->closing > 0.0) {
            double half = 0.5 * ch_min(c->closing, CLOSING_SHARE * v);
            ch_segs_add(&segs, nucleus(ch_held_vowel(nuc), v - half, hz));
            ch_segs_add(&segs, nucleus(off, half, hz))->glide = half;
        } else if (off) {
            ch_segs_add(&segs, nucleus(ch_held_vowel(nuc), v * (1.0 - OFFGLIDE), hz));
            ch_segs_add(&segs, nucleus(off, v * OFFGLIDE, hz));
        } else {
            ch_segs_add(&segs, nucleus(ch_held_vowel(nuc), v, hz));
        }
        for (int m = 0; m < w[k].n_co; m++)
            ch_segs_add(&segs, w[k].co[m]);
        w[k].vowel_end = times[k] + v;
    }
    int first = g->n;
    ch_plan_opts o = ch_plan_defaults(body, times[i] - first_onset - 0.06, CH_FLAT);
    o.sung = true;
    double plan_end = ch_plan_timed(out, segs.s, segs.n, &o, NULL);
    ch_segs_free(&segs);
    int keep = first;
    for (int m = first; m < g->n; m++) { /* the folds part only if they are back for the next phrase */
        ch_gesture *x = &g->g[m];
        if (ch_is(x->label, CH_EXHALE) && ch_g_end(x) > next_onset) {
            if (x->t0 >= next_onset)
                continue;
            double close = ch_min(x->ramp_out, next_onset - x->t0);
            x->strength *= close / x->ramp_out;
            x->t1 = next_onset - close;
            x->ramp_out = close;
        }
        g->g[keep++] = *x;
    }
    g->n = keep;
    for (int k = i; k <= j; k++) {
        const ch_syl *c = chain(syl, k);
        if (!w[k].n_co || !nasal_coda(c) || c->closing <= 0.0)
            continue;
        closing_rhyme(g, times[k], w[k].vowel_end, c->nasal_lead, c->coda[0].ipa, ch_held_vowel(syl[k].nucleus.ipa),
                      body);
        ch_phoneme d;
        if (k == j && w[k].n_co == 1 && ch_phoneme_get(c->coda[0].ipa, body, &d)) {
            /* at the end of the phrase it stays closed until the voice has faded */
            double t = w[k].vowel_end + total(w[k].co, w[k].n_co);
            d.targets.mask &= d.dominant;
            ch_g_patch(ch_gestures_add(g, t - 0.03, t + (last_phrase ? 0.1 : ch_min(0.1, fade)), 0.02,
                                       last_phrase ? 0.12 : 0.05, 40.0, "coda held"),
                       &d.targets);
            ch_g_set(ch_gestures_add(g, t - 0.03, t + (last_phrase ? 0.25 : ch_min(0.1, fade)), 0.02, 0.05, 4.0,
                                     "velum"),
                     CH_VELUM, 0.45);
        }
    }
    for (int k = i; k <= j; k++)
        if (w[k].vowel_end - times[k] > 0.3)
            vibrato(g, times[k], w[k].vowel_end, vib, 0);
    out->end = plan_end;
}

void ch_plan_song(ch_plan *out, const ch_note *notes, const ch_syl *syl, int n, int body, double bpm, double t0,
                  double vib)
{
    double beat = 60.0 / bpm, t = t0, end;
    double *times = calloc((size_t)n + 1, sizeof(*times));
    sung *w = calloc((size_t)n + 1, sizeof(*w));
    if (times && w) {
        for (int i = 0; i < n; i++) {
            times[i] = t;
            t += notes[i].beats * beat;
        }
        end = t;
        for (int i = 0, j; i < n; i = j + 1) {
            for (j = i; j < n - 1 && !syl[j].phrase_end; j++)
                ;
            phrase(out, notes, syl, n, i, j, times, w, body, beat, vib);
            end = ch_max(end, out->end);
        }
        out->end = end;
    } else {
        out->g.failed = true;
    }
    free(times);
    free(w);
}

/* ================================================================ live notes */

static ch_syl ah(void)
{
    ch_syl s;
    memset(&s, 0, sizeof(s));
    strcpy(s.text, "ah");
    s.nucleus = ch_seg_new("ɑ");
    return s;
}

void ch_singer_init(ch_singer *s, int body)
{
    memset(s, 0, sizeof(*s));
    s->body = body;
    s->vibrato = 35.0;
    s->next_tag = 2;
    s->sung = -1;
}

void ch_singer_lyrics(ch_singer *s, const ch_syl *syl, int n)
{
    s->syl = syl;
    s->n = n;
    s->cursor = 0;
    s->sung = -1;
}

/* what follows a held vowel: the glide and the coda */
static int tail(ch_seg *out, const ch_syl *s, double hz)
{
    int n = 0;
    if (ch_offglide(s->nucleus.ipa))
        out[n++] = nucleus(ch_offglide(s->nucleus.ipa), 0.07, hz);
    return n + consonants(out + n, s->coda, s->n_coda, 0.7, 0.0);
}

static void send(ch_voice *v, ch_plan *p)
{
    ch_voice_schedule(v, &p->g, LEAD);
    ch_plan_free(p);
}

static void start_note(ch_singer *s, ch_voice *v, const ch_syl *syl, int midi, int velocity)
{
    ch_seg segs[2 * CH_CLUSTER + 4];
    int n = 0, tag = s->next_tag;
    double hz = ch_midi_to_hz(midi), last[2];
    ch_plan p = {0};
    s->next_tag += 2;
    /* codas before may finish, but their breath out must not open the folds on this onset */
    for (int i = 0; s->exhales && i < s->n_tails; i++)
        ch_voice_release(v, s->tails[i] + 1);
    s->exhales = false;
    if (s->sounding) { /* legato: the end of the syllable before comes first */
        ch_voice_release(v, s->tag);
        ch_voice_release(v, s->tag + 1);
        n = tail(segs, &s->now, ch_midi_to_hz(s->midi));
    }
    n += consonants(segs + n, syl->onset, syl->n_onset, 0.7, 0.0);
    segs[n++] = nucleus(ch_held_vowel(syl->nucleus.ipa), HOLD, hz);
    ch_plan_opts o = ch_plan_defaults(s->body, LIVE_T0, CH_FLAT);
    o.open_end = true;
    ch_plan_timed(&p, segs, n, &o, last);
    double x = velocity / 96.0;
    double drive = 0.62 + 0.4 * ch_clamp(x, 0.0, 1.0) + 0.12 * ch_max(0.0, (velocity - 96.0) / 31.0);
    for (int i = 0; i < p.g.n; i++) {
        ch_gesture *g = &p.g.g[i];
        g->tag = ch_g_has(g, CH_F0) ? tag + 1 : tag;
        if (ch_g_has(g, CH_BREATH))
            g->v[CH_BREATH] *= (float)drive;
    }
    vibrato(&p.g, last[0], last[1], s->vibrato, tag + 1);
    send(v, &p);
    s->now = *syl;
    s->midi = midi;
    s->tag = tag;
    s->sounding = true;
}

/* the held vowel moves to a new pitch */
static void glide(ch_singer *s, ch_voice *v, int midi)
{
    ch_plan p = {0};
    ch_voice_release(v, s->tag + 1);
    s->midi = midi;
    ch_g_set(ch_gestures_add(&p.g, 0.0, HOLD, 0.05, 0.06, 6.0, "pitch"), CH_F0, ch_midi_to_hz(midi))->tag = s->tag + 1;
    vibrato(&p.g, 0.0, HOLD, s->vibrato, s->tag + 1);
    send(v, &p);
}

static void drop_key(ch_singer *s, int midi)
{
    int n = 0;
    for (int i = 0; i < s->n_keys; i++)
        if (s->keys[i] != midi)
            s->keys[n++] = s->keys[i];
    s->n_keys = n;
}

void ch_singer_on(ch_singer *s, ch_voice *v, int midi, int velocity)
{
    ch_syl one = ah();
    int n = s->n ? s->n : 1, i = s->cursor % n;
    const ch_syl *syl = s->n ? &s->syl[i] : &one;
    drop_key(s, midi);
    if (s->n_keys < CH_COUNT(s->keys))
        s->keys[s->n_keys++] = (uint8_t)midi;
    if (syl->melisma && s->sounding) {
        glide(s, v, midi);
    } else if (syl->melisma) { /* nothing is held: the vowel again, without its onset */
        one = *chain(s->syl, i);
        one.n_onset = 0;
        start_note(s, v, &one, midi, velocity);
    } else {
        start_note(s, v, syl, midi, velocity);
    }
    s->sung = i;
    s->cursor = (i + 1) % n;
}

void ch_singer_off(ch_singer *s, ch_voice *v, int midi)
{
    drop_key(s, midi);
    if (!s->sounding || s->midi != midi)
        return;
    if (s->n_keys) { /* back to a key still down */
        glide(s, v, s->keys[s->n_keys - 1]);
        return;
    }
    s->sounding = false;
    s->sung = -1;
    ch_voice_release(v, s->tag);
    ch_voice_release(v, s->tag + 1);
    if (s->n && s->syl[s->cursor % s->n].melisma)
        return; /* the vowel goes on there; the coda waits */
    ch_seg segs[CH_CLUSTER + 1];
    int n = tail(segs, &s->now, ch_midi_to_hz(midi)), tag = s->next_tag;
    if (!n)
        return;
    ch_plan p = {0};
    ch_plan_opts o = ch_plan_defaults(s->body, LIVE_T0, CH_FLAT);
    ch_plan_timed(&p, segs, n, &o, NULL);
    s->next_tag += 2;
    for (int i = 0; i < p.g.n; i++)
        p.g.g[i].tag = ch_is(p.g.g[i].label, CH_EXHALE) ? tag + 1 : tag;
    send(v, &p);
    if (s->n_tails == CH_COUNT(s->tails))
        memmove(s->tails, s->tails + 1, sizeof(s->tails[0]) * (size_t)(--s->n_tails));
    s->tails[s->n_tails++] = tag;
    s->exhales = true;
}

void ch_singer_stop(ch_singer *s, ch_voice *v)
{
    if (s->sounding) {
        ch_voice_release(v, s->tag);
        ch_voice_release(v, s->tag + 1);
    }
    for (int i = 0; i < s->n_tails; i++) {
        ch_voice_release(v, s->tails[i]);
        ch_voice_release(v, s->tails[i] + 1);
    }
    s->sounding = s->exhales = false;
    s->n_tails = s->n_keys = 0;
    s->sung = -1;
}
