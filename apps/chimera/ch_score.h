/* CHIMERA for CardputerOS: the gestural score and the articulators' dynamics.
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt).
 *
 * A gesture drives some control keys toward targets over an interval, with ramps and a blending strength. At each
 * control step a key's target is the strength-weighted mean of the active gestures; the articulators follow their
 * targets as critically damped second-order systems. */
#ifndef CH_SCORE_H
#define CH_SCORE_H

#include "ch_human.h"

/* the control keys: the articulators, then the source's */
enum {
    CH_ABDUCTION = CH_N_ARTIC, /* extra glottal opening (cm2) */
    CH_CLOSURE,                /* folds held shut 0..1 */
    CH_BREATH,                 /* pressure multiplier, < 0: breathing in */
    CH_F0,                     /* Hz */
    CH_VIBRATO,                /* depth in cents */
    CH_N_CONTROL
};

#define CH_LABEL 12
typedef struct {
    double t0, t1, ramp_in, ramp_out, strength;
    double speed;        /* articulator speed while active and for release_hold after t1; 0 = 1 */
    double release_hold; /* s */
    int32_t tag;         /* open-ended gestures end with ch_score_release(tag); 0 = none */
    uint32_t mask;       /* keys with a target */
    char label[CH_LABEL];
    float v[CH_N_CONTROL];
} ch_gesture;

/* a growing list of gestures; when memory runs out, failed is set and the rest is dropped */
typedef struct {
    ch_gesture *g;
    int n, cap;
    bool failed;
} ch_gestures;

ch_gesture *ch_gestures_add(ch_gestures *l, double t0, double t1, double ramp_in, double ramp_out, double strength,
                            const char *label);
void ch_gestures_free(ch_gestures *l);

static inline bool ch_g_has(const ch_gesture *g, int k)
{
    return (g->mask >> k) & 1u;
}
static inline ch_gesture *ch_g_set(ch_gesture *g, int k, double x)
{
    g->mask |= 1u << k;
    g->v[k] = (float)x;
    return g;
}
static inline void ch_g_patch(ch_gesture *g, const ch_patch *p)
{
    for (int k = 0; k < CH_N_ARTIC; k++)
        if (ch_patch_has(p, k))
            ch_g_set(g, k, p->v[k]);
}
static inline double ch_g_end(const ch_gesture *g)
{
    return g->t1 + g->ramp_out + g->release_hold;
}

typedef struct {
    double value, weight, speed;
} ch_blend;

double ch_activation(const ch_gesture *g, double t);
void ch_score_add(ch_gestures *score, const ch_gesture *g, int n, double offset);
void ch_score_release(ch_gestures *score, int tag, double t);
void ch_score_prune(ch_gestures *score, double t);
void ch_score_blend(const ch_gestures *score, double t, ch_blend out[CH_N_CONTROL]);

typedef struct {
    double x[CH_N_ARTIC], v[CH_N_ARTIC], target[CH_N_ARTIC];
    double speed;  /* of every articulator, 1: ch_artic_specs' */
    bool tip_free; /* the tongue tip rests behind the lower incisors */
} ch_artics;

typedef struct {
    double min, max, hz;
} ch_artic_spec;
extern const ch_artic_spec ch_artic_specs[CH_N_ARTIC];

void ch_artics_init(ch_artics *b);
void ch_artics_target(ch_artics *b, const ch_patch *p);
void ch_artics_step(ch_artics *b, double dt, const ch_blend *blend /* or NULL */, double base_weight);

#endif
