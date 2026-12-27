/* CHIMERA for CardputerOS: a voice of one's own, and sentences with given times and pitches. See ch_own.h. */
#include "ch_own.h"

#include <stdlib.h>

#define PITCH_LEAD 0.03 /* the voice follows its score this much later (s) */

/* ================================================================ voice.txt */

/* n numbers at s, each in its range; false otherwise */
static bool numbers(const char *s, int n, const double (*range)[2], double *out)
{
    for (int i = 0; i < n; i++) {
        char *end;
        out[i] = strtod(s, &end);
        if (end == s || !(out[i] >= range[i][0] && out[i] <= range[i][1]))
            return false;
        s = end;
    }
    return true;
}

/* "s,z ttX 6.2 ttY 9": targets of consonants */
static bool consonants(ch_own_voice *v, const char *s, int len)
{
    static const char *const KEY[CH_N_ARTIC] = {"jaw",      "tbX",         "tbY",   "ttX",    "ttY",       "curl",
                                                "root",     "lipAp",       "lipProt", "lipWidth", "labiodental", "velum",
                                                "larynx",   "epilarynx",   "ventricular", "lateral", "dorsum"};
    const char *end = s + len, *list = s;
    ch_patch p = {0};
    s += strcspn(s, " \r\n");
    const char *list_end = s;
    while (s < end) {
        s += *s == ' ';
        int n = (int)strcspn(s, " \r\n"), k = 0;
        while (k < CH_N_ARTIC && !((int)strlen(KEY[k]) == n && !memcmp(KEY[k], s, (size_t)n)))
            k++;
        if (k == CH_N_ARTIC || s[n] != ' ')
            return false;
        char *after;
        double x = strtod(s + n, &after);
        if (after == s + n || after > end || !(x >= ch_artic_specs[k].min && x <= ch_artic_specs[k].max))
            return false;
        ch_patch_set(&p, k, x);
        s = after;
    }
    for (s = list; p.mask && s < list_end; s++) {
        int n = (int)strcspn(s, ", \r\n");
        const char *ipa = n ? ch_intern(s, n) : NULL;
        if (!ipa || n >= (int)sizeof(v->cons[0].ipa) || v->n_cons == CH_COUNT(v->cons))
            return false;
        memcpy(v->cons[v->n_cons].ipa, ipa, (size_t)n);
        v->cons[v->n_cons++].p = p;
        s += n;
    }
    return p.mask != 0;
}

void ch_own_use(const ch_own_voice *v)
{
    ch_own_vowels = v ? v->vowel : NULL;
    ch_own_consonants = v ? v->cons : NULL;
    ch_n_own_consonants = v ? v->n_cons : 0;
    ch_open = v ? v->open : ch_openings_default;
}

bool ch_own_read(ch_own_voice *v, const char *text)
{
    static const double PITCH[1][2] = {{60, 500}};
    static const double BODY[6][2] = {{0.45, 1.2}, {0.6, 1.3}, {1.5, 2.6}, {2.5, 5.5}, {0.1, 1.2}, {-0.1, 0.3}};
    static const double SOURCE[5][2] = {{2, 14}, {0, 1}, {0, 1}, {0, 1}, {0, 1}};
    /* velum, voiced fricatives, voiceless ones, aspiration, h, affricates, breathing out; inset, into, out_of */
    static const double OPEN[10][2] = {{0, 1}, {0, 0.5}, {0, 0.8}, {0, 0.8}, {0, 0.8}, {0, 0.8}, {0, 0.8}, {0, 0.1}, {0, 1.5}, {0, 1.5}};
    /* octaves: turbulence at the folds, mouth, teeth; the nose's width and length, its sinus's opening and volume; parting, speed */
    static const double AIR[9][2] = {{-4, 4}, {-4, 4}, {-4, 4}, {-1.5, 1.5}, {-0.5, 0.5}, {-4, 2}, {-3, 3}, {-3, 1}, {-1.5, 1.5}};
    /* Japanese by rule: ch_ja_rules' fields in their order, times in ms */
    static const double RHYTHM[14][2] = {{20, 300}, {20, 300}, {20, 300}, {20, 300}, {20, 300}, {20, 300}, {20, 300},
                                         {20, 300}, {-20, 300}, {-50, 200}, {-50, 200}, {-50, 200}, {-50, 200}, {-50, 200}};
    static const double MELODY[11][2] = {{-12, 12}, {-12, 12}, {-12, 12}, {-12, 12}, {-12, 12}, {-12, 12},
                                         {-12, 12}, {-12, 12}, {-12, 12}, {-12, 12}, {-12, 12}};
    static const double TIMING[6][2] = {{0, 100}, {0, 100}, {0, 100}, {0, 150}, {0, 100}, {0, 0.9}};
    double hold[CH_JA_CONS + 1][2];
    static const char *const BASE[CH_N_BODY] = {"man", "woman", "child"};
    double limit[CH_OWN_KEYS][2], x[CH_JA_CONS + 1]; /* the longest line: hold */
    unsigned seen = 0;
    memset(v, 0, sizeof(*v));
    v->source = ch_source_default;
    v->open = ch_openings_default;
    v->ja = ch_ja_rules_default;
    v->base = -1;
    for (int k = 0; k <= CH_JA_CONS; k++) {
        hold[k][0] = 10;
        hold[k][1] = 300;
    }
    for (int k = 0; k < CH_OWN_KEYS; k++) {
        limit[k][0] = ch_artic_specs[ch_own_keys[k]].min;
        limit[k][1] = ch_artic_specs[ch_own_keys[k]].max;
    }
    for (const char *p = text; *p; p += strcspn(p, "\n"), p += *p == '\n') {
        int n = (int)strcspn(p, " \r\n");
        const char *arg = p + n + (p[n] == ' ');
        int len = (int)strcspn(arg, "\r\n");
#define IS(word) (n == (int)sizeof(word) - 1 && !memcmp(p, word, sizeof(word) - 1))
        if (IS("name")) {
            len = len < (int)sizeof(v->name) - 1 ? len : (int)sizeof(v->name) - 1;
            memcpy(v->name, arg, (size_t)len);
            v->name[len] = 0;
        } else if (IS("base")) {
            for (int b = 0; b < CH_N_BODY; b++)
                if (len == (int)strlen(BASE[b]) && !memcmp(arg, BASE[b], (size_t)len))
                    v->base = b;
        } else if (IS("pitch")) {
            if (!numbers(arg, 1, PITCH, x))
                return false;
            v->body.f0 = x[0];
            seen |= 1u << 5;
        } else if (IS("body")) {
            if (!numbers(arg, 6, BODY, x))
                return false;
            v->body.scale = x[0];
            v->body.pharynx = x[1];
            v->body.tongue_radius = x[2];
            v->body.lip_width = x[3];
            v->body.fold_length = x[4];
            v->body.open_phase = x[5];
            seen |= 1u << 6;
        } else if (IS("source")) {
            if (!numbers(arg, 5, SOURCE, x))
                return false;
            v->source.pressure = x[0];
            v->source.breathiness = x[1];
            v->source.tension = x[2];
            v->source.roughness = x[3];
            v->source.brightness = x[4];
            seen |= 1u << 7;
        } else if (IS("open")) {
            if (!numbers(arg, 10, OPEN, x))
                return false;
            v->open = (ch_openings){x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7], x[8], x[9]};
        } else if (IS("air")) {
            if (!numbers(arg, 9, AIR, x))
                return false;
            v->body.noise_folds = x[0];
            v->body.noise_mouth = x[1];
            v->body.noise_teeth = x[2];
            v->body.nose_width = x[3];
            v->body.nose_length = x[4];
            v->body.ostium = x[5];
            v->body.sinus = x[6];
            v->body.parting = x[7];
            v->body.speed = x[8];
        } else if (IS("rhythm")) {
            if (!numbers(arg, 14, RHYTHM, x))
                return false;
            for (int k = 0; k < 14; k++)
                x[k] /= 1000.0;
            memcpy(v->ja.vowel, x, sizeof(v->ja.vowel));
            v->ja.n = x[5];
            v->ja.whispered = x[6];
            v->ja.tsu = x[7];
            v->ja.last = x[8];
            v->ja.before_last = x[9];
            v->ja.first = x[10];
            v->ja.before_tsu = x[11];
            v->ja.before_n = x[12];
            v->ja.alone = x[13];
        } else if (IS("hold")) {
            if (!numbers(arg, CH_JA_CONS + 1, (const double(*)[2])hold, x))
                return false;
            for (int k = 0; k < CH_JA_CONS; k++)
                v->ja.cons[k] = x[k] / 1000.0;
            v->ja.glide = x[CH_JA_CONS] / 1000.0;
        } else if (IS("melody")) {
            if (!numbers(arg, 11, MELODY, x))
                return false;
            v->ja.top = x[0];
            v->ja.low = x[1];
            v->ja.second = x[2];
            v->ja.low_accent = x[3];
            v->ja.accent = x[4];
            memcpy(v->ja.after, x + 5, sizeof(v->ja.after));
            v->ja.phrase = x[8];
            v->ja.fall = x[9];
            v->ja.end = x[10];
        } else if (IS("timing")) {
            if (!numbers(arg, 6, TIMING, x))
                return false;
            v->ja.burst_k = x[0] / 1000.0;
            v->ja.burst_t = x[1] / 1000.0;
            v->ja.vot = x[2] / 1000.0;
            v->ja.early_end = x[3] / 1000.0;
            v->ja.early_glide = x[4] / 1000.0;
            v->ja.hiss = x[5];
        } else if (IS("sound")) {
            if (!consonants(v, arg, len))
                return false;
        } else {
            for (int i = 0; i < CH_N_OWN; i++) {
                if (n != 1 || *p != "aiueo"[i])
                    continue;
                if (!numbers(arg, CH_OWN_KEYS, (const double(*)[2])limit, x))
                    return false;
                for (int k = 0; k < CH_OWN_KEYS; k++)
                    ch_patch_set(&v->vowel[i], ch_own_keys[k], x[k]);
                seen |= 1u << i;
            }
        }
#undef IS
    }
    v->body.name = v->name;
    v->source.f0 = v->body.f0;
    return seen == 0xff && v->base >= 0 && v->name[0];
}

/* ================================================================ readings.txt */

int ch_said_read(const char *line, double f0, double rate, ch_said *out, int max)
{
    char *p;
    double usual = strtod(line, &p), before = 0.0;
    int n = 0, phrase = 0;
    if (p == line || !(usual >= 40.0 && usual <= 1000.0))
        return 0;
    for (;;) {
        p += strspn(p, " ");
        if (!*p)
            return n;
        if (*p == '|') {
            phrase++;
            p++;
            continue;
        }
        if (n == max)
            return 0;
        ch_said *s = &out[n++];
        size_t len = strcspn(p, ", |");
        double x[4];
        if (!len || len >= sizeof(s->ipa) || !ch_intern(p, (int)len))
            return 0;
        memset(s, 0, sizeof(*s));
        memcpy(s->ipa, p, len);
        p += len;
        for (int i = 0; i < 4; i++) {
            char *end;
            if (*p != ',')
                return 0;
            x[i] = strtod(p + 1, &end);
            if (end == p + 1)
                return 0;
            p = end;
        }
        if (!(x[0] >= before && x[1] > x[0] && x[1] < 120e3 && x[2] >= 0.0 && x[2] < 1500.0 && x[3] >= -1.0 && x[3] < 500.0))
            return 0;
        before = x[1];
        s->t0 = x[0] / 1000.0 / rate;
        s->t1 = x[1] / 1000.0 / rate;
        s->hz = x[2] * f0 / usual;
        s->vot = x[3] < 0.0 ? -1.0 : x[3] / 1000.0 / rate;
        s->phrase = phrase;
        if (*p++ != ',')
            return 0;
        for (; *p && *p != ' ' && *p != ','; p++) {
            s->palatal |= *p == 'p';
            s->whispered |= *p == 'w';
            s->nucleus |= *p == 'n';
        }
        if (*p == ',') {
            char *end;
            s->level = strtod(p + 1, &end);
            if (end == p + 1 || !(s->level > 0.0 && s->level <= 3.0))
                return 0;
            p = end;
        }
    }
}

bool ch_plan_said(ch_plan *out, const ch_said *in, int n, int body)
{
    ch_seg *s = calloc((size_t)n + 1, sizeof(*s));
    if (!s)
        return false;
    for (int from = 0; from < n;) {
        int k = 0;
        while (from + k < n && in[from + k].phrase == in[from].phrase) {
            const ch_said *q = &in[from + k];
            s[k] = ch_seg_new(ch_intern(q->ipa, (int)strlen(q->ipa)));
            if (!s[k].ipa) {
                free(s);
                return false;
            }
            s[k].dur = q->t1 - q->t0;
            s[k].vot = q->vot;
            s[k].aspirated = q->vot >= 0.0 ? 1 : -1;
            s[k].palatalized = q->palatal;
            k++;
        }
        ch_plan_opts o = ch_plan_defaults(body, in[from].t0 - 0.06, CH_FLAT); /* it begins 60 ms after t0 */
        ch_plan_timed(out, s, k, &o, NULL);
        from += k;
    }
    free(s);
    for (int i = 0; i < out->g.n; i++)
        out->g.g[i].mask &= ~(1u << CH_F0); /* the pitches given take its place */
    for (int i = 0; i < n; i++) {
        if (in[i].nucleus && in[i].hz > 0.0) { /* from the middle of a mora to the middle of the next, without a step */
            int a = i - 1, b = i + 1;
            while (a >= 0 && in[a].phrase == in[i].phrase && !(in[a].nucleus && in[a].hz > 0.0))
                a--;
            while (b < n && in[b].phrase == in[i].phrase && !(in[b].nucleus && in[b].hz > 0.0))
                b++;
            double mid = 0.5 * (in[i].t0 + in[i].t1), ri = 0.05, ro = 0.05, t0 = in[i].t0 - 0.1, t1 = in[i].t1 + 0.1;
            if (a >= 0 && in[a].phrase == in[i].phrase) {
                t0 = mid;
                ri = mid - 0.5 * (in[a].t0 + in[a].t1);
            }
            if (b < n && in[b].phrase == in[i].phrase) {
                t1 = mid;
                ro = 0.5 * (in[b].t0 + in[b].t1) - mid;
            }
            ch_gesture *g = ch_gestures_add(&out->g, t0 - PITCH_LEAD, t1 - PITCH_LEAD, ri, ro, 6.0, "pitch");
            ch_g_set(g, CH_F0, in[i].hz);
        }
        if (in[i].nucleus && in[i].level > 0.0) { /* the same way, but not into the pauses */
            int a = i - 1, b = i + 1;
            while (a >= 0 && in[a].phrase == in[i].phrase && !in[a].nucleus)
                a--;
            while (b < n && in[b].phrase == in[i].phrase && !in[b].nucleus)
                b++;
            double mid = 0.5 * (in[i].t0 + in[i].t1), ri = 0.02, ro = 0.02, t0 = in[i].t0 - 0.05, t1 = in[i].t1;
            if (a >= 0 && in[a].phrase == in[i].phrase) {
                t0 = mid;
                ri = mid - 0.5 * (in[a].t0 + in[a].t1);
            }
            if (b < n && in[b].phrase == in[i].phrase) {
                t1 = mid;
                ro = 0.5 * (in[b].t0 + in[b].t1) - mid;
            }
            ch_g_set(ch_gestures_add(&out->g, t0, t1, ri, ro, 6.0, "level"), CH_BREATH, in[i].level);
        }
        if (in[i].whispered)
            ch_g_set(ch_gestures_add(&out->g, in[i].t0, in[i].t1, 0.02, 0.02, 6.0, "voiceless"), CH_ABDUCTION, 0.3);
    }
    return !out->g.failed;
}
