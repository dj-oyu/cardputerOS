/* CHIMERA for CardputerOS: Japanese by rule. See ch_ja.h. */
#include "ch_ja.h"

#include <stdio.h>

#define LEAD 0.1 /* s before the first sound */

/* Round figures for unhurried speech; a voice file may bring its own. */
const ch_ja_rules ch_ja_rules_default = {
    .vowel = {0.100, 0.080, 0.075, 0.095, 0.095},
    .n = 0.080, .whispered = 0.060, .tsu = 0.070,
    .last = 0.060, .before_last = 0.010, .first = 0.010, .before_tsu = 0.020, .before_n = 0.020, .alone = 0.010,
    .cons = {0.065, 0.050, 0.090, 0.090, 0.070, 0.065, 0.060, 0.090, 0.085, 0.050, 0.055, 0.070, 0.075, 0.055, 0.070, 0.060,
             0.060, 0.035, 0.060},
    .glide = 0.045,
    .top = 2.0, .low = -4.5, .second = -1.0, .low_accent = -1.0, .accent = 0.5, .after = {0.0, -2.5, -4.0},
    .phrase = 0.0, .fall = -1.0, .end = -1.5, .question = 6.0,
    .burst_k = 0.030, .burst_t = 0.020, .vot = 0.020, .early_end = 0.030, .early_glide = 0.010, .hiss = 0.300,
};

/* the order of ch_ja_rules.cons */
static const char *const CONS[CH_JA_CONS] = {"k", "g", "s", "ɕ", "z", "dʑ", "t", "tɕ", "ts", "d",
                                             "n", "h", "ɸ", "b", "p",  "m", "j", "ɾ",  "w"};
static const char *const VOWEL[5] = {"a", "i", "ɯ", "e", "o"};

static double length_of(const ch_ja_rules *r, const char *ipa)
{
    if (!strcmp(ipa, "ɲ"))
        ipa = "n";
    if (!strcmp(ipa, "ç"))
        ipa = "h";
    if (!strcmp(ipa, "v"))
        ipa = "b";
    for (int i = 0; i < CH_JA_CONS; i++)
        if (!strcmp(ipa, CONS[i]))
            return r->cons[i];
    return 0.07;
}

static bool among(const char *ipa, const char *const *list)
{
    for (; *list; list++)
        if (!strcmp(ipa, *list))
            return true;
    return false;
}

static bool voiceless(const ch_ja_mora *m)
{
    static const char *const L[] = {"k", "s", "ɕ", "t", "tɕ", "ts", "h", "ç", "ɸ", "p", NULL};
    return m->kind == CH_JA_CV && m->n_onset && among(m->onset[0], L);
}

/* i and u between voiceless consonants lose their voice, and the u of desu and masu at the end */
static bool whispered(const ch_ja_mora *m, int i, int n, bool before)
{
    const ch_ja_mora *q = &m[i];
    if (q->whispered)
        return true;
    if (before || q->accent || q->question || (q->vowel != 1 && q->vowel != 2) || !voiceless(q) || q->n_onset > 1)
        return false;
    if (q->pause > 0.0 || i + 1 == n) {
        const ch_ja_mora *p = i ? q - 1 : NULL;
        return p && !p->pause && q->vowel == 2 && !strcmp(q->onset[0], "s") && p->kind == CH_JA_CV && p->n_onset == 1 &&
               ((p->vowel == 3 && !strcmp(p->onset[0], "d")) || (p->vowel == 0 && !strcmp(p->onset[0], "m")));
    }
    return voiceless(q + 1);
}

static const char *nasal_before(const ch_ja_mora *next)
{
    static const char *const LIPS[] = {"p", "b", "m", NULL};
    static const char *const TIP[] = {"t", "d", "n", "ts", "z", "ɾ", "tɕ", "dʑ", "ɲ", NULL};
    const char *c = next && next->kind == CH_JA_CV && next->n_onset ? next->onset[0] : "";
    return among(c, LIPS) ? "m" : among(c, TIP) ? "n" : "ŋ";
}

typedef struct {
    ch_said *s;
    int n, max, phrase;
} said;

static ch_said *add(said *o, const char *ipa, double t0, double t1, double hz)
{
    static ch_said none;
    ch_said *s = o->n < o->max ? &o->s[o->n] : &none;
    o->n++;
    memset(s, 0, sizeof(*s));
    snprintf(s->ipa, sizeof(s->ipa), "%s", ipa);
    s->t0 = t0;
    s->t1 = t1;
    s->hz = hz;
    s->vot = -1.0;
    s->phrase = o->phrase;
    return s;
}

static ch_said *last(said *o)
{
    return o->n && o->n <= o->max && o->s[o->n - 1].phrase == o->phrase ? &o->s[o->n - 1] : NULL;
}

int ch_ja_said(const ch_ja_mora *m, int n, const ch_ja_rules *r, double f0, double rate, ch_said *out, int max)
{
    static const char *const HISS[] = {"s", "ɕ", "tɕ", "ts", "ɸ", "ç", NULL};
    static const char *const EARLY[] = {"j", "w", "ɲ", "ç", NULL};
    said o = {.s = out, .max = max};
    double t = LEAD, held = 0.0; /* held: a small tsu, the closure of the consonant after it */
    int from = 0, accent = -1, falls = 0, phrases = 0; /* of the accent phrase; falls, phrases: since the last pause */
    bool before = false;
    for (int i = 0; i < n; i++) {
        const ch_ja_mora *q = &m[i], *next = i + 1 < n && !q->pause ? q + 1 : NULL;
        bool first = !i || q[-1].pause > 0.0, ends = !next, hush = false;
        if (!i || q[-1].phrase) {
            from = i;
            accent = -1;
            for (int k = i; k < n; k++) {
                if (m[k].accent)
                    accent = k;
                if (m[k].phrase)
                    break;
            }
        }
        /* how high, in semitones */
        int d = accent < 0 ? -1 : i - accent;
        double st = r->top + falls * r->fall + phrases * r->phrase + (ends ? r->end : 0.0);
        if (i == from)
            st += d ? r->low : r->low_accent;
        else if (i == from + 1 && accent != from)
            st += r->second;
        if (i > from && !d)
            st += r->accent;
        if (d > 0)
            st += r->after[d < 3 ? d - 1 : 2];
        double hz = f0 * pow(2.0, st / 12.0);

        if (q->kind == CH_JA_TSU) {
            if (next && next->kind == CH_JA_CV && next->n_onset)
                held += r->tsu;
            else {
                add(&o, "ʔ", t, t + r->tsu, 0.0);
                t += r->tsu;
            }
        } else if (q->kind == CH_JA_N) {
            double len = r->n + (ends ? r->last : 0.0);
            add(&o, nasal_before(next), t, t + len, hz)->nucleus = 1;
            t += len;
        } else {
            hush = whispered(m, i, n, before);
            const char *c = q->n_onset ? q->onset[0] : NULL;
            bool glide = q->n_onset > 1;
            if (hush)
                hz = 0.0;
            if (c) {
                double len = length_of(r, c) + (glide ? r->glide : 0.0) + held, end = t + len, stop = end;
                if (glide && !strcmp(c, "h")) { /* hya is one sound */
                    c = "ç";
                    glide = false;
                }
                ch_said *p = last(&o), *s;
                double early = p && among(c, EARLY) ? ch_min(r->early_glide, 0.4 * (p->t1 - p->t0)) : 0.0;
                if (early > 0.0)
                    p->t1 -= early;
                bool k = !strcmp(c, "k"), plosive = k || !strcmp(c, "t") || !strcmp(c, "p");
                if (plosive) /* the vowel begins with the release */
                    stop = ch_max(t + 0.35 * len, end - (k ? r->burst_k : r->burst_t));
                bool cut = glide && stop - t > 0.03;
                double at = cut ? t + 0.6 * (stop - t) : stop;
                s = add(&o, c, t - early, at, hz);
                s->palatal = glide && !strcmp(q->onset[1], "j");
                if (plosive)
                    s->vot = r->vot + end - stop;
                if (cut)
                    add(&o, q->onset[1], at, stop, hz);
                t = end;
                held = 0.0;
            }
            double len = hush ? r->whispered : r->vowel[q->vowel] + (c ? 0.0 : r->alone);
            if (!hush) {
                len += first ? r->first : 0.0;
                if (next && next->kind == CH_JA_TSU)
                    len += r->before_tsu;
                if (next && next->kind == CH_JA_N)
                    len += r->before_n;
                if (next && next->pause > 0.0)
                    len += r->before_last;
            }
            len += ends ? (hush ? 0.5 : 1.0) * r->last : 0.0;
            ch_said *p = last(&o);
            double begin = p ? p->t1 : t;
            if (hush && p && among(p->ipa, HISS)) /* the hiss goes on into it */
                begin = p->t1 = begin + r->hiss * (t + len - begin);
            ch_said *v = add(&o, VOWEL[q->vowel], begin, t + len, hz);
            v->nucleus = 1;
            v->whispered = hush;
            t += len;
            if (q->question) {
                add(&o, VOWEL[q->vowel], t, t + 0.12, hz * pow(2.0, r->question / 12.0))->nucleus = 1;
                t += 0.12;
            }
        }
        before = hush;
        if (q->phrase) {
            falls += accent >= 0 && accent < i;
            phrases++;
        }
        if (ends) {
            ch_said *p = last(&o);
            if (p)
                p->t1 -= ch_min(r->early_end, 0.5 * (p->t1 - p->t0));
            t += q->pause;
            o.phrase++;
            falls = phrases = 0;
            held = 0.0;
            before = false;
        }
    }
    if (o.n > max)
        return 0;
    for (int i = 0; i < o.n; i++) {
        out[i].t0 /= rate;
        out[i].t1 /= rate;
        if (out[i].vot >= 0.0)
            out[i].vot /= rate;
    }
    return o.n;
}
