/* CHIMERA for CardputerOS: the beatboxer (see ch_beat.h).
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt). */
#include "ch_beat.h"

enum { KICK, HAT, OPEN_HAT, SNARE, RIMSHOT, INWARD, CLICK, LIP_POP, CRASH, HUM };

const ch_sound ch_sounds[CH_N_SOUNDS] = {
    {"B", "Kick", "lips burst on air the larynx compresses", 0.01},
    {"t", "Hi-hat", "tongue tip lets go into a short hiss", -0.005},
    {"tss", "Open hat", "the hi-hat left ringing", -0.005},
    {"Pf", "Snare", "lips burst, then hiss on the teeth", 0.018},
    {"K", "Rimshot", "back of the tongue, larynx-compressed air", -0.0165},
    {"^K", "Inward snare", "a sharp breath in past the tongue", -0.014},
    {"!", "Tongue click", "a sealed pocket hollows and pops", -0.007},
    {"P!", "Lip pop", "the jaw drops behind sealed lips", -0.001},
    {"kch", "Crash", "back of the tongue into a long hiss", -0.013},
    {"m", "Hum", "a hummed bass through the nose", 0.0056},
};

const ch_beat_preset ch_beat_presets[CH_N_PRESETS] = {
    {"Boots and cats", 96, 0.0, "B . t . | Pf . t . | B . t . | Pf . t ."},
    {"Four on the floor", 122, 0.0, "B . t . | B . tss . | B . t . | B . tss ."},
    {"Breakbeat", 94, 0.18, "B . t . | Pf . t B | . B t . | Pf . t t"},
    {"Rimshot shuffle", 88, 0.4, "B . t K | . t B . | t . K t | . B K t"},
    {"Inward snare", 100, 0.0, "B . t . | ^K . t . | B B t . | ^K . t ."},
    {"Clicks and pops", 90, 0.25, "B . ! . | P! . ! . | B ! . ! | P! . ! !"},
    {"Hum bass", 92, 0.1, "B m . m:43 | Pf . m:45 . | B m:40 . m | Pf . t kch"},
};

ch_patch ch_beat_ready(int body)
{
    ch_patch p;
    ch_vowel_artic("ə", body, &p);
    ch_patch_set(&p, CH_TBY, p.v[CH_TBY] + 0.1); /* the velar hits need the tongue a little higher */
    ch_patch_set(&p, CH_JAW, 0.4);
    ch_patch_set(&p, CH_LIP_AP, 0.25);
    ch_patch_set(&p, CH_LIP_PROT, 0.1);
    return p;
}

typedef struct {
    ch_gestures *g;
    int body;
    const char *label;
} beat;

/* a consonant's oral gestures; key k (if >= 0) aims at x instead. Returns where they start. */
static int oral(const beat *b, const char *ipa, double t0, double t1, double speed, int k, double x)
{
    ch_phoneme d;
    int start = b->g->n;
    ch_phoneme_get(ipa, b->body, &d);
    if (k >= 0)
        ch_patch_set(&d.targets, k, x);
    ch_oral(b->g, &d, &d.targets, t0, t1, speed, b->label);
    return start;
}

static void one(const beat *b, double t0, double t1, double ri, double ro, double strength, int k, double x,
                double speed)
{
    ch_g_set(ch_gestures_add(b->g, t0, t1, ri, ro, strength, b->label), k, x)->speed = speed;
}

/* beatboxers let go faster than speakers */
static void snap(const beat *b, int from, double speed, double ramp_out)
{
    for (int i = from; i < b->g->n; i++)
        if (b->g->g[i].strength >= 40.0) {
            b->g->g[i].speed = speed;
            b->g->g[i].ramp_out = ramp_out;
        }
}

/* the release's hiss begins only after the burst, or it would pry the closure open early */
static void after(const beat *b, int from)
{
    for (int i = from; i < b->g->n; i++)
        b->g->g[i].ramp_in = ch_min(b->g->g[i].ramp_in, 0.008);
}

/* the glottis sealed, and the larynx rising like a piston */
static void ejective(const beat *b, double at, double accent)
{
    one(b, at - 0.012, 0.03, 0.012, 0.03, 8.0, CH_CLOSURE, 1.0, 0.0);
    one(b, -0.05, 0.004, 0.03, 0.08, 40.0, CH_LARYNX, ch_min(1.6, 1.25 + 0.3 * accent), 3.0);
}

/* breath over an open glottis, open until the breath has gone */
static void blow(const beat *b, double t0, double t1, double level, double abduction, double tail)
{
    one(b, t0, t1 + tail + 0.02, 0.02, 0.03, 6.0, CH_ABDUCTION, abduction, 0.0);
    one(b, t0 - 0.01, t1, 0.02, tail, 1.0, CH_BREATH, level, 0.0);
}

void ch_beat_build(ch_gestures *out, int sound, int body, double f0, double len, double accent)
{
    const beat b = {out, body, ch_sounds[sound].id};
    double end;
    int s;
    switch (sound) {
    case KICK:
        snap(&b, oral(&b, "p", -0.075, 0.0, 2.0, CH_JAW, 0.3), 3.5, 0.01);
        ejective(&b, -0.075, accent);
        break;
    case HAT:
        snap(&b, oral(&b, "t", -0.05, 0.0, 2.0, CH_JAW, 0.3), 3.5, 0.01);
        after(&b, oral(&b, "s", 0.012, 0.03, 1.6, -1, 0.0));
        blow(&b, -0.03, 0.026, 1.25 * accent, 0.36, 0.02);
        break;
    case OPEN_HAT:
        end = ch_max(0.09, ch_min(0.26, len * 1.6));
        snap(&b, oral(&b, "t", -0.05, 0.0, 2.0, CH_JAW, 0.3), 3.5, 0.01);
        after(&b, oral(&b, "s", 0.012, end, 1.4, -1, 0.0));
        blow(&b, -0.03, end, 1.2 * accent, 0.4, 0.09);
        break;
    case SNARE:
        snap(&b, oral(&b, "p", -0.06, 0.0, 2.0, -1, 0.0), 3.5, 0.01);
        after(&b, oral(&b, "f", 0.018, 0.08, 1.6, -1, 0.0));
        blow(&b, -0.045, 0.075, 1.7 * accent, 0.45, 0.04);
        break;
    case RIMSHOT:
        snap(&b, oral(&b, "k", -0.08, 0.0, 2.0, CH_JAW, 0.35), 4.0, 0.008);
        ejective(&b, -0.08, accent);
        break;
    case INWARD:
        snap(&b, oral(&b, "k", -0.06, 0.0, 2.0, CH_JAW, 0.35), 4.0, 0.008);
        after(&b, oral(&b, "x", 0.012, 0.085, 1.4, CH_TBY, 7.35));
        one(&b, -0.05, 0.085, 0.02, 0.04, 6.0, CH_ABDUCTION, 0.5, 0.0);
        one(&b, -0.035, 0.085, 0.015, 0.05, 2.0, CH_BREATH, -1.7 * accent, 0.0);
        break;
    case CLICK: {
        s = oral(&b, "t", -0.12, 0.0, 2.0, -1, 0.0);
        snap(&b, s, 3.5, 0.01);
        /* the tip seals without fronting the tongue's body, which would close the pocket */
        int w = s;
        for (int i = s; i < out->n; i++)
            if (!ch_g_has(&out->g[i], CH_TBX))
                out->g[w++] = out->g[i];
        out->n = w;
        ch_phoneme k;
        ch_phoneme_get("k", body, &k);
        ch_patch_set(&k.targets, CH_TBY, 7.85);
        ch_patch_set(&k.targets, CH_JAW, 0.4);
        ch_oral(out, &k, &k.targets, -0.12, 0.035, 2.0, b.label);
        one(&b, -0.03, 0.006, 0.04, 0.03, 40.0, CH_DORSUM, 1.0, 2.0);
        break;
    }
    case LIP_POP:
        snap(&b, oral(&b, "p", -0.12, 0.0, 2.0, CH_LIP_AP, -0.08), 5.0, 0.006);
        oral(&b, "k", -0.12, 0.03, 2.0, -1, 0.0);
        one(&b, -0.07, 0.004, 0.04, 0.05, 40.0, CH_JAW, 1.6, 2.0);
        if (out->n)
            ch_g_set(&out->g[out->n - 1], CH_DORSUM, 1.0);
        break;
    case CRASH:
        end = ch_max(0.14, ch_min(0.34, len * 2.0));
        snap(&b, oral(&b, "k", -0.06, 0.0, 2.0, -1, 0.0), 4.0, 0.008);
        after(&b, oral(&b, "x", 0.002, 0.045, 2.0, -1, 0.0));
        after(&b, oral(&b, "ʃ", 0.025, end, 1.4, -1, 0.0));
        blow(&b, -0.035, end, 1.75 * accent, 0.45, 0.14);
        break;
    default: /* HUM: the lips shut and the velum down before the voice starts */
        end = ch_max(0.06, len * 0.92);
        oral(&b, "m", -0.03, end, 1.6, -1, 0.0);
        one(&b, -0.02, end, 0.03, 0.03, 4.0, CH_VELUM, 0.9, 0.0);
        one(&b, -0.08, -0.03, 0.02, 0.02, 5.0, CH_ABDUCTION, 0.3, 0.0);
        one(&b, -0.01, end, 0.02, 0.04, 1.0, CH_BREATH, 0.95 * accent, 0.0);
        one(&b, -0.02, end, 0.015, 0.02, 8.0, CH_F0, f0, 0.0);
    }
}

void ch_beat_hit(ch_gestures *out, ch_step step, int body, double t, double len)
{
    int from = out->n;
    ch_beat_build(out, step.sound, body, ch_midi_to_hz(step.note), len, step.accent ? 1.3 : 1.0);
    for (int i = from; i < out->n; i++) {
        out->g[i].t0 += t - ch_sounds[step.sound].latency;
        out->g[i].t1 += t - ch_sounds[step.sound].latency;
    }
}

int ch_beat_parse(const char *s, ch_step *steps, int max)
{
    int n = 0;
    while (*s && n < max) {
        if (*s == ' ' || *s == '|') {
            s++;
            continue;
        }
        int len = (int)strcspn(s, " |"), l = len;
        ch_step st = {-1, CH_BASS_NOTE, false};
        if (l > 1 && s[l - 1] == '>') {
            st.accent = true;
            l--;
        }
        const char *colon = memchr(s, ':', (size_t)l);
        if (colon && colon > s) {
            int note = 0;
            for (const char *c = colon + 1; c < s + l && *c >= '0' && *c <= '9' && note < 128; c++)
                note = note * 10 + (*c - '0');
            st.note = (uint8_t)(note > 127 ? 127 : note);
            l = (int)(colon - s);
        }
        for (int i = 0; i < CH_N_SOUNDS; i++)
            if ((int)strlen(ch_sounds[i].id) == l && !memcmp(ch_sounds[i].id, s, (size_t)l))
                st.sound = (int8_t)i;
        steps[n++] = st;
        s += len;
    }
    return n;
}

static double step_len(const ch_player *p)
{
    return 60.0 / p->bpm / 4.0;
}

void ch_player_start(ch_player *p, double clock)
{
    p->playing = true;
    p->anchor = clock + CH_BEAT_HORIZON;
    p->anchor_n = p->next = 0;
    for (int i = 0; i < CH_COUNT(p->mark_n); i++)
        p->mark_n[i] = -1;
}

void ch_player_tempo(ch_player *p, double bpm, double swing)
{
    bpm = ch_clamp(bpm, 40.0, 240.0);
    if (p->playing && bpm != p->bpm) { /* the next step keeps its time */
        p->anchor += (p->next - p->anchor_n) * step_len(p);
        p->anchor_n = p->next;
    }
    p->bpm = bpm;
    p->swing = ch_clamp(swing, 0.0, 0.6);
}

void ch_player_tick(ch_player *p, double clock, ch_gestures *out)
{
    if (!p->playing || !p->n)
        return;
    for (int guard = 0; guard < 64; guard++) {
        double d = step_len(p), t = p->anchor + (p->next - p->anchor_n) * d + (p->next & 1 ? p->swing * 0.5 * d : 0.0);
        if (t > clock + CH_BEAT_HORIZON)
            break;
        p->mark_n[p->mark_i] = p->next;
        p->mark_t[p->mark_i] = t;
        p->mark_i = (p->mark_i + 1) % CH_COUNT(p->mark_n);
        ch_step s = p->steps[p->next % p->n];
        if (t >= clock && s.sound >= 0) {
            int rests = 0; /* a sustained sound lasts until the next one */
            while (rests < p->n - 1 && p->steps[(p->next + 1 + rests) % p->n].sound < 0)
                rests++;
            ch_beat_hit(out, s, p->body, t, (1 + rests) * d);
        }
        p->next++;
    }
}

int ch_player_step(const ch_player *p, double clock)
{
    int best = -1;
    double t = -INFINITY;
    for (int i = 0; p->playing && p->n && i < CH_COUNT(p->mark_n); i++)
        if (p->mark_n[i] >= 0 && p->mark_t[i] <= clock && p->mark_t[i] > t) {
            t = p->mark_t[i];
            best = p->mark_n[i] % p->n;
        }
    return best;
}
