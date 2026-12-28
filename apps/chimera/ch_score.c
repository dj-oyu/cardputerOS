/* CHIMERA for CardputerOS: the gestural score and the articulators' dynamics (see ch_score.h).
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt). */
#include "ch_score.h"

#include <stdlib.h>

ch_gesture *ch_gestures_add(ch_gestures *l, double t0, double t1, double ramp_in, double ramp_out, double strength,
                            const char *label)
{
    static ch_gesture sink; /* where a gesture goes that has no room */
    ch_gesture *g = &sink;
    if (l->n == l->cap && !l->failed) {
        int cap = l->cap ? l->cap * 2 : 64;
        ch_gesture *p = realloc(l->g, (size_t)cap * sizeof(*p));
        if (p) {
            l->g = p;
            l->cap = cap;
        } else {
            l->failed = true;
        }
    }
    if (l->n < l->cap)
        g = &l->g[l->n++];
    memset(g, 0, sizeof(*g));
    g->t0 = t0;
    g->t1 = t1;
    g->ramp_in = ramp_in;
    g->ramp_out = ramp_out;
    g->strength = strength;
    if (label)
        strncpy(g->label, label, CH_LABEL - 1);
    return g;
}

void ch_gestures_free(ch_gestures *l)
{
    free(l->g);
    memset(l, 0, sizeof(*l));
}

double ch_activation(const ch_gesture *g, double t)
{
    if (t <= g->t0 - g->ramp_in || t >= g->t1 + g->ramp_out)
        return 0.0;
    if (t < g->t0)
        return 0.5 - 0.5 * cos(CH_PI * (t - (g->t0 - g->ramp_in)) / ch_max(1e-6, g->ramp_in));
    if (t > g->t1)
        return 0.5 + 0.5 * cos(CH_PI * (t - g->t1) / ch_max(1e-6, g->ramp_out));
    return 1.0;
}

void ch_score_add(ch_gestures *score, const ch_gesture *g, int n, double offset)
{
    for (int i = 0; i < n; i++) {
        ch_gesture *o = ch_gestures_add(score, 0, 0, 0, 0, 0, NULL);
        *o = g[i];
        o->t0 += offset;
        o->t1 += offset;
    }
}

/* End the gestures with this tag. One not yet begun is dropped; one still ramping in turns round at its present
 * activation; one at full strength starts its ramp-out. */
void ch_score_release(ch_gestures *score, int tag, double t)
{
    int n = 0;
    for (int i = 0; i < score->n; i++) {
        ch_gesture *g = &score->g[i];
        if (g->tag == tag) {
            if (t <= g->t0 - g->ramp_in)
                continue;
            if (g->t1 > t && t < g->t0) {
                double u = acos(ch_clamp(2.0 * ch_activation(g, t) - 1.0, -1.0, 1.0)) / CH_PI;
                g->t0 = g->t1 = t - u * ch_max(1e-6, g->ramp_out);
            } else if (g->t1 > t) {
                g->t1 = t;
            }
        }
        if (n != i)
            score->g[n] = *g;
        n++;
    }
    score->n = n;
}

void ch_score_prune(ch_gestures *score, double t)
{
    int n = 0;
    for (int i = 0; i < score->n; i++)
        if (ch_g_end(&score->g[i]) > t) {
            if (n != i)
                score->g[n] = score->g[i];
            n++;
        }
    score->n = n;
}

void ch_score_blend(const ch_gestures *score, double t, ch_blend out[CH_N_CONTROL])
{
    for (int k = 0; k < CH_N_CONTROL; k++)
        out[k] = (ch_blend){0.0, 0.0, 1.0};
    for (int i = 0; i < score->n; i++) {
        const ch_gesture *g = &score->g[i];
        if (t < g->t0 - g->ramp_in || t > ch_g_end(g))
            continue;
        double w = ch_activation(g, t) * g->strength;
        for (uint32_t m = g->mask; m; m &= m - 1) {
            int k = __builtin_ctz(m);
            out[k].speed = ch_max(out[k].speed, g->speed);
            out[k].weight += w;
            out[k].value += w * (double)g->v[k];
        }
    }
    for (int k = 0; k < CH_N_CONTROL; k++)
        out[k].value = out[k].weight > 0.0 ? out[k].value / out[k].weight : 0.0;
}

/* range and natural frequency of each articulator */
const ch_artic_spec ch_artic_specs[CH_N_ARTIC] = {
    {-0.1, 2.6, 10.0}, {1.0, 4.8, 12.0},  {4.8, 9.2, 12.0},   {3.5, 8.0, 13.0}, {5.0, 10.8, 13.0}, {0.0, 1.0, 9.0},
    {-1.0, 1.0, 9.0},  {-0.4, 2.4, 11.0}, {-0.2, 1.5, 11.0},  {0.0, 1.0, 11.0}, {0.0, 1.0, 10.0},  {-0.25, 1.4, 12.0},
    {-1.6, 1.6, 8.0},  {0.0, 1.0, 6.0},   {0.0, 1.0, 6.0},    {0.0, 1.0, 10.0}, {0.0, 1.0, 9.0},
};

void ch_artics_init(ch_artics *b)
{
    memset(b, 0, sizeof(*b));
    memcpy(b->x, ch_neutral, sizeof(b->x));
    b->speed = 1.0;
    ch_v2 tip = ch_rest_tip(b->x[CH_JAW], b->x[CH_TBX], b->x[CH_TBY]);
    b->x[CH_TTX] = tip.x;
    b->x[CH_TTY] = tip.y;
    memcpy(b->target, b->x, sizeof(b->target));
    b->tip_free = true;
}

void ch_artics_target(ch_artics *b, const ch_patch *p)
{
    for (int k = 0; k < CH_N_ARTIC; k++)
        if (ch_patch_has(p, k))
            b->target[k] = ch_clamp(p->v[k], ch_artic_specs[k].min, ch_artic_specs[k].max);
}

void ch_artics_step(ch_artics *b, double dt, const ch_blend *blend, double base_weight)
{
    if (b->tip_free) {
        ch_v2 tip = ch_rest_tip(b->x[CH_JAW], b->x[CH_TBX], b->x[CH_TBY]);
        b->target[CH_TTX] = tip.x;
        b->target[CH_TTY] = tip.y;
    }
    for (int k = 0; k < CH_N_ARTIC; k++) {
        double tgt = b->target[k], w = 2.0 * CH_PI * ch_artic_specs[k].hz * b->speed;
        if (blend && blend[k].weight > 0.0) {
            const ch_blend *g = &blend[k];
            if (k == CH_VELUM) /* follows its gesture's own ramps */
                tgt += ch_min(1.0, g->weight / 2.0) * (g->value - tgt);
            else
                tgt = (tgt * base_weight + g->value * g->weight) / (base_weight + g->weight);
            w *= g->speed;
        }
        tgt = ch_clamp(tgt, ch_artic_specs[k].min, ch_artic_specs[k].max);
        /* w dt over 0.83 would swing ever wider: a fast gesture takes smaller steps where dt is long */
        int n = w * dt > 0.4 ? (int)(w * dt / 0.4) + 1 : 1;
        double h = dt / n;
        for (int i = 0; i < n; i++) {
            b->v[k] += (w * w * (tgt - b->x[k]) - 2.0 * w * b->v[k]) * h;
            b->x[k] += b->v[k] * h;
        }
        /* once it is there to all purposes it is there: the geometry of a held posture is not computed again */
        if (fabs(b->v[k]) < 1e-9 && fabs(tgt - b->x[k]) < 1e-9) {
            b->v[k] = 0.0;
            b->x[k] = tgt;
        }
    }
}
