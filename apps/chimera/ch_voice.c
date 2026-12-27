/* CHIMERA for CardputerOS: the human voice (see ch_voice.h).
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt). */
#include "ch_voice.h"

static inline void tiny(double *x)
{
    if (fabs(*x) < 1e-30)
        *x = 0.0;
}

/* ================================================================ vocal folds */

void ch_glottis_init(ch_glottis *g, double fs)
{
    memset(g, 0, sizeof(*g));
    g->fs = fs;
    g->p = (ch_glottis_params){.f0 = 110.0, .amplitude = 0.16, .chink = 0.006, .open_quotient = 0.62, .skew = 0.62,
                               .closure_sharpness = 0.6, .effort = 0.7, .jitter = 0.004, .shimmer = 0.03,
                               .vibrato_rate = 6.0, .drift = 6.0, .parting = 1.0};
    g->cycle_amp = g->cycle_period = g->pitch_factor = 1.0;
    g->chaos_x = 0.37;
    g->rng = ch_rng_new(777);
    g->drift = ch_drift_new(fs / 32.0, 0.3, 4242);
    g->dp_coef = 1.0 - exp(-CH_TAU * 30.0 / fs);
    g->voice_coef = 1.0 - exp(-CH_TAU * 25.0 / fs);
    g->f0_now = 110.0;
    g->threshold = 2.5 * CH_CM_H2O;
    g->sm_coef = 1.0 - exp(-1.0 / (0.004 * fs));
}

/* the area's pulse, 0..1, at a phase of the cycle */
static double pulse_shape(double ph, double oq, double skew, double sharp)
{
    if (ph >= oq)
        return 0.0;
    double t = ph / oq, s = ch_clamp(skew, 0.3, 0.9);
    if (t < s)
        return 0.5 - 0.5 * cos((CH_PI * t) / s);
    double hard = cos(0.5 * CH_PI * (t - s) / (1.0 - s));
    return hard * hard + (hard - hard * hard) * sharp; /* soft: 0.5 + 0.5 cos(pi u) */
}

double ch_glottis_next(ch_glottis *g, double dp)
{
    const ch_glottis_params *p = &g->p;
    g->dp_sm += g->dp_coef * (dp - g->dp_sm);
    if (--g->drift_counter <= 0) { /* pitch modulation is slow */
        g->drift_counter = 32;
        g->drift_value = ch_drift_step(&g->drift);
        g->vib_phase += ((p->vibrato_rate * 32.0) / g->fs) * (1.0 + 0.04 * g->drift_value);
        if (g->vib_phase > 1.0)
            g->vib_phase -= 1.0;
        g->pitch_factor =
            pow(2.0, (p->vibrato_depth * sin(CH_TAU * g->vib_phase) + p->drift * g->drift_value) / 1200.0);
    }
    double f0 = p->f0 * g->pitch_factor;
    if (p->fry > 0.0)
        f0 = f0 * (1.0 - p->fry) + ch_min(f0, 48.0) * p->fry;
    g->f0_now = f0;

    /* the folds vibrate with enough pressure, close enough together, and not held shut */
    double gate = ch_smoothstep(g->threshold * 0.8, g->threshold * 1.6, g->dp_sm) *
                  (1.0 - ch_smoothstep(0.08 * p->parting, 0.22 * p->parting, g->static_sm - p->chink)) * (1.0 - g->closure_sm);
    g->voicing += g->voice_coef * (gate - g->voicing);

    g->phase += ch_min((f0 / g->fs) / g->cycle_period, 0.5);
    if (g->phase >= 1.0) {
        g->phase -= 1.0;
        bool odd = ++g->cycle & 1;
        double cp = 0.0, ca = 0.0;
        if (p->chaos > 0.0) {
            double r = 2.9 + 1.1 * ch_min(1.0, p->chaos);
            g->chaos_x = r * g->chaos_x * (1.0 - g->chaos_x);
            if (!(g->chaos_x > 0.0 && g->chaos_x < 1.0))
                g->chaos_x = 0.37;
            cp = 0.45 * p->chaos * (g->chaos_x - 0.5);
            ca = 1.1 * p->chaos * (g->chaos_x - 0.5);
        }
        double per = 1.0 + p->jitter * ch_rng_gauss(&g->rng) + p->diplophonia * 0.08 * (odd ? 1.0 : -1.0) + cp;
        g->cycle_period = ch_clamp(per, 0.55, 1.8);
        g->cycle_amp =
            ch_max(0.12, 1.0 + p->shimmer * ch_rng_gauss(&g->rng) - p->diplophonia * 0.35 * (odd ? 1.0 : 0.0) + ca);
    }

    double oq = ch_clamp(p->open_quotient - 0.18 * (p->effort - 0.5), 0.25, 0.98);
    oq = ch_min(0.98, oq + p->open_with_abduction * ch_max(0.0, g->static_sm - p->chink));
    if (p->fry > 0.0)
        oq = oq * (1.0 - p->fry) + 0.28 * p->fry;
    double pulse = pulse_shape(g->phase, oq, p->skew, p->closure_sharpness);
    if (p->fry > 0.3 && g->phase > 0.38) /* fry's second, weaker pulse */
        pulse += 0.55 * ch_smoothstep(0.3, 0.8, p->fry) *
                 pulse_shape(g->phase - 0.38, oq * 0.8, p->skew, p->closure_sharpness);
    g->amp_sm += g->sm_coef * (p->amplitude * (0.45 + 0.75 * p->effort) - g->amp_sm);
    g->closure_sm += g->sm_coef * (p->closure - g->closure_sm);
    g->static_sm += g->sm_coef * (p->abduction + p->chink - g->static_sm);
    g->area = ch_max(0.0, g->amp_sm * g->cycle_amp * g->voicing * pulse + g->static_sm * (1.0 - 0.92 * g->closure_sm));
    return g->area;
}

/* ================================================================ decimator */

static double bessel_i0(double x)
{
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 30; k++) {
        double q = x / (2.0 * k);
        term *= q * q;
        sum += term;
        if (term < 1e-12 * sum)
            break;
    }
    return sum;
}

void ch_decimator_init(ch_decimator *d, int factor)
{
    memset(d, 0, sizeof(*d));
    d->factor = factor;
    d->taps = factor == 1 ? 1 : factor * CH_DEC_TAPS + 1;
    d->h[0] = 1.0;
    if (factor == 1)
        return;
    double cutoff = 0.46 / factor, beta = 8.5, mid = (d->taps - 1.0) / 2.0, i0b = bessel_i0(beta), sum = 0.0;
    for (int i = 0; i < d->taps; i++) {
        double x = i - mid, r = (2.0 * i) / (d->taps - 1.0) - 1.0;
        double sinc = x == 0.0 ? 2.0 * cutoff : sin(2.0 * CH_PI * cutoff * x) / (CH_PI * x);
        d->h[i] = sinc * bessel_i0(beta * sqrt(ch_max(0.0, 1.0 - r * r))) / i0b;
        sum += d->h[i];
    }
    for (int i = 0; i < d->taps; i++)
        d->h[i] /= sum;
}

bool ch_decimator_push(ch_decimator *d, double x)
{
    int n = d->taps;
    d->buf[d->pos] = d->buf[d->pos + n] = x;
    d->pos = d->pos + 1 == n ? 0 : d->pos + 1;
    if (++d->count < d->factor)
        return false;
    d->count = 0;
    const double *b = &d->buf[d->pos]; /* the filter is symmetric */
    double acc = 0.0;
    for (int i = 0; i < n; i++)
        acc += d->h[i] * b[i];
    d->value = acc;
    return true;
}

/* ================================================================ airway */

#define LOWER_AIRWAY_R 0.8     /* what the airways below the trachea lose, male (cmH2O per L/s) */
#define LOWER_AIRWAY_L 5.2e-3  /* and their inertance (g/cm4) */
#define JET_SPREAD 0.17        /* a turbulent mixing layer's growth with distance */
#define FRICATION_FADE_AREA 0.9 /* the narrowest point's frication fades in below this area (cm2) */
#define TEETH_HIGHPASS_HZ 1200.0
#define GAIN_GLOTTIS 3.2e-6
#define GAIN_CONSTRICTION 1.364e-6
#define GAIN_TEETH 3.0e-6
#define MAX_AREA_RATE 45.0 /* cm2/s: a guard against geometric jumps, with AREA_RATE_GAIN per cm2 */
#define AREA_RATE_GAIN 40.0
#define SEAL_RATE 5.0 /* the last part of a closure is slower than a release */
#define SEAL_LO 0.03
#define SEAL_HI 0.4
#define SEAL_EASE 0.03
#define LIP_OPEN_RATE 7.0 /* lips part from a point */

bool ch_airway_init(ch_airway *w, double fs, const ch_body *body)
{
    double k = body->scale, k2 = k * k, dx_min = (CH_C_SOUND / fs) / 0.93;
    w->body = *body;
    ch_tract_init(&w->tract, body);
    ch_net *net = &w->net;
    ch_net_init(net, fs);
    /* section counts from the shortest expected lengths (larynx raised, lips retracted) */
    int n_ph = (int)ch_max(8.0, floor((8.7 * k * (0.55 + 0.45 * body->pharynx) - 1.6 * k) / dx_min));
    int n_or = (int)ch_max(8.0, floor((8.3 * k - k) / dx_min));
    if (n_ph > CH_MAX_TUBE || n_or > CH_MAX_TUBE)
        return false;
    double tr_len = 12.0 * k, na_len = 11.4 * k * exp2(body->nose_length), nose = exp2(body->nose_width);
    w->trachea = ch_net_tube(net, &(ch_tube_spec){.n = (int)ch_max(6.0, floor(tr_len / ch_max(dx_min, 0.9 * k))),
                                                  .length = tr_len, .area = 2.5 * k2, .wall = &ch_wall_trachea});
    w->pharynx = ch_net_tube(net, &(ch_tube_spec){.n = n_ph, .length = 8.8 * k, .area = 3.0 * k2,
                                                  .wall = &ch_wall_soft, .wall_radiation = 0.25, .perimeter = 1.25});
    w->oral = ch_net_tube(net, &(ch_tube_spec){.n = n_or, .length = 8.3 * k, .area = 3.0 * k2, .wall = &ch_wall_soft,
                                               .wall_radiation = 0.25, .perimeter = 1.5});
    int n_na = (int)ch_max(8.0, floor(na_len / ch_max(dx_min, 0.5 * k)));
    double na[CH_MAX_TUBE];
    if (n_na > CH_MAX_TUBE)
        return false;
    for (int i = 0; i < n_na; i++) {
        double u = (i + 0.5) / n_na;
        na[i] = (u < 0.18 ? 2.6 : u < 0.75 ? 2.0 - 0.6 * (u - 0.18) : u < 0.9 ? 1.4 : 1.0) * k * k * nose;
    }
    w->nasal = ch_net_tube(net, &(ch_tube_spec){.n = n_na, .length = na_len, .profile = na, .wall = &ch_wall_nasal,
                                                .perimeter = 3.2, .viscous = 2.5});
    w->fossa = ch_net_tube(net, &(ch_tube_spec){.n = (int)ch_clamp(floor(2.0 * k / dx_min), 1.0, 3.0),
                                                .length = 2.0 * k, .area = 0.9 * k2, .wall = &ch_wall_soft,
                                                .perimeter = 1.3});
    w->lungs = ch_net_pressure_node(net);
    double tr_a = 2.5 * k2, r_ac = (0.5 * CH_RHO * CH_C_SOUND) / tr_a;
    ch_port_spec lung = CH_PORT(tr_a, 1.0);
    lung.k_entrance = lung.k_exit = 0.0;
    lung.extra_r = r_ac;
    w->lung_port = ch_net_port(net, w->lungs, w->trachea.first, &lung);
    w->lung_excess = r_ac - LOWER_AIRWAY_R * (CH_CM_H2O / 1000.0) / (k2 * k);
    w->lung_coef = 1.0 - exp((-w->lung_excess * k / LOWER_AIRWAY_L) / fs);
    ch_port_spec glottis = CH_PORT(0.0, 0.3 * k);
    glottis.k_entrance = 0.37;
    glottis.slit = 1.4 * k;
    w->glottis_port = ch_net_port(net, ch_tube_last(w->trachea), w->pharynx.first, &glottis);
    ch_net_connect(net, ch_tube_last(w->pharynx), w->oral.first);
    ch_port_spec velum = CH_PORT(0.0, 1.0 * k);
    velum.k_entrance = 0.3;
    velum.k_exit = 0.8;
    w->velum_port = ch_net_port(net, ch_tube_last(w->pharynx), w->nasal.first, &velum);
    ch_net_connect(net, w->pharynx.first + (int)ch_min(n_ph - 1, ch_round((2.6 / 8.8) * n_ph)), w->fossa.first);
    int sinus = ch_net_cavity(net, 14.0 * k2 * k * exp2(body->sinus), NULL);
    ch_port_spec ostium = CH_PORT(0.12 * k2 * exp2(body->ostium), 0.5 * k);
    ostium.k_entrance = ostium.k_exit = 0.0;
    ostium.no_half = true;
    ch_net_port(net, w->nasal.first + (int)ch_round(n_na * 0.45), sinus, &ostium);
    ch_net_radiation(net, ch_tube_last(w->oral));
    ch_net_radiation(net, ch_tube_last(w->nasal));
    ch_net_finalize(net);
    w->noise_folds = exp2(body->noise_folds);
    w->noise_mouth = exp2(body->noise_mouth);
    w->noise_teeth = exp2(body->noise_teeth);
    w->ph_len = 8.8;
    w->or_len = 8.3;
    w->dx_stable = (CH_C_SOUND / fs) / 0.97;
    return !net->overflow;
}

static int branch_of(ch_tube t, int i)
{
    return t.branch + (i < 0 ? 0 : i > t.n - 2 ? t.n - 2 : i);
}

/* a section of the pharynx and mouth, counted through both, as a branch */
static int tract_branch(const ch_airway *w, int i)
{
    return i < w->pharynx.n ? branch_of(w->pharynx, i) : branch_of(w->oral, i - w->pharynx.n);
}

/* Turbulence at the glottis, the narrowest point, and the teeth. Every weight is a smooth function of the geometry,
 * so a source fades instead of switching. */
static void update_noise(ch_airway *w)
{
    ch_noise_spec list[3];
    int n = 0, n_ph = w->pharynx.n, n_or = w->oral.n, tot = n_ph + n_or, min_i = -1;
    double min_a = INFINITY, k = w->body.scale, k2 = k * k;
    list[n++] = (ch_noise_spec){w->glottis_port, branch_of(w->pharynx, 1), branch_of(w->trachea, w->trachea.n - 2),
                                GAIN_GLOTTIS * w->noise_folds, 3500.0, 300.0};
    for (int i = 0; i < tot; i++) {
        double a = i < n_ph ? w->ph_min[i] : w->or_min[i - n_ph];
        if (a > 0.0 && a < min_a) {
            min_a = a;
            min_i = i;
        }
    }
    double w_area = min_i >= 0 ? 1.0 - ch_smoothstep(0.35 * k2, FRICATION_FADE_AREA * k2, min_a) : 0.0;
    if (w_area > 0.0) {
        double dx_ph = w->ph_len / n_ph, dx_or = w->or_len / n_or;
        int off = (int)ch_max(1.0, ch_round((0.9 * k) / (min_i < n_ph ? dx_ph : dx_or)));
        int src = tract_branch(w, min_i < tot - 2 ? min_i : tot - 2);
        int fwd = tract_branch(w, min_i + off < tot - 2 ? min_i + off : tot - 2);
        int bwd = tract_branch(w, min_i > off ? min_i - off : 0);
        list[n++] = (ch_noise_spec){src, fwd, bwd, GAIN_CONSTRICTION * w->noise_mouth * w_area, 2600.0, 350.0};
        /* a narrow jet striking the incisors (sibilants) */
        double s_min = min_i < n_ph ? (min_i + 0.5) * dx_ph : w->ph_len + (min_i - n_ph + 0.5) * dx_or;
        double behind = (w->frame.teeth_s - s_min) / k;
        double wt = ch_smoothstep(1.0, 1.5, behind) * (1.0 - ch_smoothstep(2.6, 4.0, behind)) *
                    (1.0 - ch_smoothstep(0.2 * k2, 0.5 * k2, min_a));
        if (wt > 1e-3) {
            int teeth = n_ph + (int)ch_clamp(ch_round((w->frame.teeth_s - w->ph_len) / dx_or), 0.0, n_or - 2);
            /* its band follows the jet's speed and size where it reaches the teeth */
            double a_jet = ch_max(w->net.branch_area[src], 1e-6), v_jet = fabs(w->net.u[src]) / a_jet;
            double d_jet = 2.0 * sqrt(a_jet / CH_PI), eddy = ch_max(d_jet, JET_SPREAD * (w->frame.teeth_s - s_min));
            double top = v_jet * d_jet / (eddy * eddy), spread = sqrt(5000.0 / ch_max(top, TEETH_HIGHPASS_HZ));
            list[n++] = (ch_noise_spec){src, tract_branch(w, teeth), bwd, GAIN_TEETH * w->noise_teeth * wt * spread, top,
                                        TEETH_HIGHPASS_HZ};
        }
    }
    ch_net_set_noise(&w->net, list, n);
}

/* how fast an area may close: eased near contact, so the seal is reached smoothly instead of as a click */
static double close_rate(double a, double k2)
{
    double seal = SEAL_RATE * k2, ease = SEAL_EASE * k2;
    if (a < ease)
        return seal * sqrt(ch_max(0.0, a) / ease);
    return seal + (MAX_AREA_RATE * k2 - seal) * ch_smoothstep(SEAL_LO * k2, SEAL_HI * k2, a);
}

static double open_rate(double a, double k2, bool lips)
{
    double full = MAX_AREA_RATE * k2;
    return lips ? ch_lerp(LIP_OPEN_RATE * k2, full, ch_smoothstep(SEAL_LO * k2, 2.0 * SEAL_LO * k2, a)) : full;
}

static double limit(double now, double old, double k2, double dt, bool lips)
{
    if (now > old)
        return ch_min(now, old + (open_rate(old, k2, lips) + AREA_RATE_GAIN * now) * dt);
    return ch_max(now, old - (close_rate(old, k2) + AREA_RATE_GAIN * old) * dt);
}

static void limit_tube(double *area, double *mins, const double *old, const double *old_min, int n, int lips_from,
                       double k2, double dt)
{
    for (int i = 0; i < n; i++) {
        area[i] = limit(area[i], old[i], k2, dt, i >= lips_from);
        mins[i] = ch_max(0.0, ch_min(area[i], limit(mins[i], old_min[i], k2, dt, i >= lips_from)));
    }
}

/* posture -> targets of the network's next block, its areas limited against w->base when dt > 0 */
static void airway_apply(ch_airway *w, const double *x, double dt)
{
    int n_ph = w->pharynx.n, n_or = w->oral.n;
    ch_tract_compute(&w->tract, x, &w->frame);
    ch_tract_resample(&w->tract, x, &w->frame, w->ph_area, w->ph_min, n_ph, w->or_area, w->or_min, n_or);
    w->ph_len = w->frame.pharynx_length;
    w->or_len = w->frame.lip_s - w->frame.pharynx_length;
    if (dt > 0.0) {
        double k2 = w->body.scale * w->body.scale;
        int lips = (int)(n_or * (1.0 - (w->frame.lip_s - w->frame.teeth_s) / w->or_len));
        limit_tube(w->ph_area, w->ph_min, w->base[0], w->base[1], n_ph, n_ph, k2, dt);
        limit_tube(w->or_area, w->or_min, w->base[2], w->base[3], n_or, lips, k2, dt);
    }
    /* a tube shorter than the time step allows is stretched, or the airway would ring by itself */
    ch_net_tube_targets(&w->net, w->pharynx, w->ph_area, ch_max(w->ph_len, n_ph * w->dx_stable), w->ph_min);
    ch_net_tube_targets(&w->net, w->oral, w->or_area, ch_max(w->or_len, n_or * w->dx_stable), w->or_min);
    ch_net_port_target(&w->net, w->velum_port, w->frame.velum_port);
}

void ch_airway_pose(ch_airway *w, const double *x)
{
    airway_apply(w, x, 0.0);
    ch_net_snap(&w->net);
}

/* ================================================================ voice */

const ch_source ch_source_default = {.f0 = 110.0, .glide = 0.06, .pressure = 7.2, .breathiness = 0.15, .tension = 0.5,
                                     .roughness = 0.1, .vibrato_rate = 6.0, .drift = 5.0, .brightness = 0.25,
                                     .voiced = true};
#define SCORE_GLIDE 0.03     /* pitch glide while a score sings (s) */
#define MAX_PENETRATION 0.1  /* how far tissue compresses before the palate stops it (cm) */

int ch_oversample_for(double fs_out)
{
    return (int)ch_max(1.0, floor(60000.0 / fs_out) + 1.0);
}

bool ch_voice_init(ch_voice *v, double fs_out, const ch_body *body)
{
    return ch_voice_init_at(v, fs_out, ch_oversample_for(fs_out), body);
}

bool ch_voice_init_at(ch_voice *v, double fs_out, int m, const ch_body *body)
{
    memset(v, 0, sizeof(*v));
    v->fs_out = fs_out;
    v->m = m;
    if (v->m > CH_DEC_MAX)
        return false;
    v->fs = fs_out * v->m;
    if (!ch_airway_init(&v->airway, v->fs, body))
        return false;
    ch_glottis_init(&v->glottis, v->fs);
    ch_artics_init(&v->artic);
    v->artic.speed = exp2(body->speed);
    v->source = ch_source_default;
    v->f0 = v->source.f0;
    ch_decimator_init(&v->dec, v->m);
    v->ctrl_every = CH_BLOCK * v->m;
    v->dc_coef = exp((-2.0 * CH_PI * 25.0) / fs_out);
    v->lim_hold_n = (int)ch_round(0.025 * fs_out);
    v->lim_release = exp(-1.0 / (0.2 * fs_out));
    v->bend = v->bend_sm = 1.0;
    airway_apply(&v->airway, v->artic.x, 0.0);
    update_noise(&v->airway);
    ch_net_snap(&v->airway.net);
    /* a level match: smaller bodies radiate more for the same flow */
    v->gain = 5.5e-7 * ch_clamp(0.875 + 0.125 * (body->scale - 0.9) / 0.1, 0.875, 1.0);
    ch_voice_apply_source(v);
    return true;
}

void ch_voice_free(ch_voice *v)
{
    ch_gestures_free(&v->score);
}

static double effort_at(double pressure)
{
    return ch_clamp((fabs(pressure) - 2.2) / 10.0, 0.0, 1.0);
}

void ch_voice_apply_source(ch_voice *v)
{
    const ch_source *s = &v->source;
    const ch_body *b = &v->airway.body;
    ch_glottis_params *g = &v->glottis.p;
    double k2 = b->scale * b->scale, scored = g->abduction - v->base_abduction;
    g->parting = exp2(b->parting);
    g->amplitude = s->voiced ? 0.17 * b->fold_length * b->scale : 0.0;
    v->base_abduction = (s->voiced ? 0.1 * s->breathiness * s->breathiness : 0.2 + 0.1 * s->breathiness) * k2;
    g->abduction = v->base_abduction + scored;
    g->chink = (0.008 + 0.03 * s->breathiness) * k2;
    g->open_quotient = 0.78 - 0.36 * s->tension + b->open_phase;
    g->open_with_abduction = 0.98;
    /* folds close softly; pressing hard, or brightness, makes the closure abrupt */
    double bright = s->brightness - ch_source_default.brightness;
    g->closure_sharpness =
        ch_clamp(0.4 * s->tension + 1.375 * ch_max(0.0, s->tension - 0.6) + 0.8 * bright, 0.0, 1.0);
    g->skew = 0.56 + 0.16 * s->tension + 0.2 * bright;
    g->fry = s->fry;
    g->jitter = 0.0021 + 0.0245 * s->roughness;
    g->shimmer = 0.02 + 0.22 * s->roughness;
    g->diplophonia = s->roughness > 0.5 ? (s->roughness - 0.5) * 1.4 : 0.0;
    g->vibrato_rate = s->vibrato_rate;
    g->drift = s->drift;
    if (!v->score.n) {
        g->vibrato_depth = s->vibrato_depth;
        g->effort = effort_at(s->pressure);
    }
}

/* The tongue cannot travel into the palate: past MAX_PENETRATION it is put back along the contact's normal and its
 * inward speed is taken away. */
static bool fix_contact(ch_voice *v, double d, ch_v2 n, int kx, int ky)
{
    double k = v->airway.tract.k, lim = -MAX_PENETRATION * k;
    if (!(d < lim))
        return false;
    ch_artics *a = &v->artic;
    double sx = (a->x[kx] > 0.5 ? 1.0 / 0.86 : 1.0) / k, sy = 1.0 / k;
    a->x[kx] += n.x * (lim - d) * sx;
    a->x[ky] += n.y * (lim - d) * sy;
    double vn = a->v[kx] * n.x / sx + a->v[ky] * n.y / sy;
    if (vn < 0.0) {
        a->v[kx] -= vn * n.x * sx;
        a->v[ky] -= vn * n.y * sy;
    }
    return true;
}

/* areas of the network at rest at their targets: nothing to compute while the posture holds */
static bool areas_settled(const ch_airway *w)
{
    return !memcmp(w->ph_area, w->base[0], (size_t)w->pharynx.n * sizeof(double)) &&
           !memcmp(w->ph_min, w->base[1], (size_t)w->pharynx.n * sizeof(double)) &&
           !memcmp(w->or_area, w->base[2], (size_t)w->oral.n * sizeof(double)) &&
           !memcmp(w->or_min, w->base[3], (size_t)w->oral.n * sizeof(double));
}

static void update_geometry(ch_voice *v, double dt)
{
    ch_airway *w = &v->airway;
    ch_artics *a = &v->artic;
    if (!v->settled || memcmp(a->x, v->last_x, sizeof(a->x))) {
        memcpy(w->base[0], w->ph_area, sizeof(w->base[0]));
        memcpy(w->base[1], w->ph_min, sizeof(w->base[1]));
        memcpy(w->base[2], w->or_area, sizeof(w->base[2]));
        memcpy(w->base[3], w->or_min, sizeof(w->base[3]));
        airway_apply(w, a->x, dt);
        bool tip = fix_contact(v, w->tract.contact_tip, w->tract.contact_tip_n, CH_TTX, CH_TTY);
        bool body = fix_contact(v, w->tract.contact_body, w->tract.contact_body_n, CH_TBX, CH_TBY);
        if (tip || body) /* still limited against the areas the step started from */
            airway_apply(w, a->x, dt);
        memcpy(v->last_x, a->x, sizeof(a->x));
        v->settled = areas_settled(w);
    }
    update_noise(w); /* the teeth's band follows the flow */
}

static void control(ch_voice *v)
{
    double dt = v->ctrl_every / v->fs, t = v->clock, act = 0.0, breath = 0.0, f0_target = v->source.f0;
    ch_glottis_params *gp = &v->glottis.p;
    v->scored_f0 = false;
    if (v->score.n) {
        ch_blend b[CH_N_CONTROL];
        double k2 = v->airway.body.scale * v->airway.body.scale;
        ch_score_blend(&v->score, t, b);
        ch_artics_step(&v->artic, dt, b, 0.05); /* the performer's posture keeps a small say */
        gp->abduction = v->base_abduction + b[CH_ABDUCTION].value * ch_min(1.0, b[CH_ABDUCTION].weight / 2.0) * k2;
        gp->closure = ch_max(0.0, b[CH_CLOSURE].value * ch_min(1.0, b[CH_CLOSURE].weight / 2.0));
        act = ch_min(1.0, b[CH_BREATH].weight);
        breath = b[CH_BREATH].value;
        gp->vibrato_depth = (v->source.vibrato_depth * 0.05 + b[CH_VIBRATO].value * b[CH_VIBRATO].weight) /
                            (0.05 + b[CH_VIBRATO].weight);
        if (b[CH_F0].weight > 0.0) {
            f0_target = (v->source.f0 * 0.02 + b[CH_F0].value * b[CH_F0].weight) / (0.02 + b[CH_F0].weight);
            v->scored_f0 = true;
        }
        if ((int)(t * 10.0) != (int)((t - dt) * 10.0))
            ch_score_prune(&v->score, t - 0.2);
    } else {
        ch_artics_step(&v->artic, dt, NULL, 1.0);
        gp->abduction = v->base_abduction;
        gp->closure = 0.0;
        gp->vibrato_depth = v->source.vibrato_depth;
    }
    v->clock += dt;
    update_geometry(v, dt);
    ch_net_begin_block(&v->airway.net, v->ctrl_every);
    v->ctrl_counter = v->ctrl_every;

    /* breath: fast attack, slow release; a score shapes its own, and a negative one (breathing in) wins */
    double sb = breath * act, goal = sb < 0.0 ? sb : ch_max(v->gate_target, sb);
    v->breath_hold = act > 0.0 ? 0.15 : ch_max(0.0, v->breath_hold - dt);
    double tau = goal > v->gate ? 0.025 : v->breath_hold > 0.0 ? 0.02 : 0.07;
    v->gate += (goal - v->gate) * (1.0 - exp(-dt / tau));
    double p_lung = v->source.pressure * CH_CM_H2O * v->gate;
    tiny(&v->gate);
    tiny(&v->glottis.dp_sm);
    tiny(&v->glottis.voicing);
    tiny(&v->glottis.amp_sm);
    tiny(&v->glottis.closure_sm);
    tiny(&v->glottis.static_sm);
    tiny(&v->dc_x);
    tiny(&v->dc_y);
    tiny(&v->lim_env);
    tiny(&v->lung_flow);
    if (p_lung == 0.0)
        tiny(&v->p_lung_now);
    v->p_lung_step = (p_lung - v->p_lung_now) / v->ctrl_every;
    gp->effort = effort_at(v->source.pressure * v->gate);

    double gl = v->scored_f0 ? SCORE_GLIDE : ch_max(0.002, v->source.glide), c = 1.0 - exp(-dt / gl);
    v->f0 *= pow(f0_target / v->f0, c);
    if (v->bend != 1.0 || v->bend_sm != 1.0)
        v->bend_sm *= pow(v->bend / v->bend_sm, c);
    gp->f0 = v->f0 * v->bend_sm;

    double a = 1.0 - exp(-dt / 0.03);
    for (int i = 0; i < v->airway.pharynx.n + v->airway.oral.n; i++) {
        v->flow_sm[i] += a * (v->airway.net.u[tract_branch(&v->airway, i)] - v->flow_sm[i]);
        tiny(&v->flow_sm[i]);
    }
}

static float output_sample(ch_voice *v)
{
    double x = v->dec.value * v->gain, y = x - v->dc_x + v->dc_coef * v->dc_y;
    v->dc_x = x;
    v->dc_y = y;
    /* limiter: a peak envelope held longer than a glottal period, then a soft clip */
    double ay = fabs(y);
    if (ay >= v->lim_env) {
        v->lim_env = ay;
        v->lim_hold = v->lim_hold_n;
    } else if (v->lim_hold > 0) {
        v->lim_hold--;
    } else {
        v->lim_env *= v->lim_release;
    }
    if (v->lim_env > 0.75)
        y *= 0.75 / v->lim_env;
    ay = fabs(y);
    if (ay > 0.85)
        y = ch_sign(y) * (0.85 + 0.15 * tanh((ay - 0.85) / 0.15));
    v->out_acc += y * y;
    v->out_count++;
    v->scope_area[v->scope_pos] = (float)v->glottis.area;
    v->scope_flow[v->scope_pos] = (float)v->airway.net.u[v->airway.glottis_port];
    if (v->glottis.phase < v->last_phase)
        v->cycle_starts[v->cycle_idx++ & 7] = v->scope_pos;
    v->last_phase = v->glottis.phase;
    v->scope_pos = (v->scope_pos + 1) % CH_SCOPE_LEN;
    return (float)y;
}

void ch_voice_render(ch_voice *v, float *out, int n)
{
    ch_airway *w = &v->airway;
    ch_net *net = &w->net;
    const int sub = ch_tube_last(w->trachea), supra = w->pharynx.first;
    for (int i = 0; i < n;) {
        if (v->ctrl_counter <= 0)
            control(v);
        v->ctrl_counter--;
        v->p_lung_now += v->p_lung_step;
        /* below its corner the lungs give back what the port's resistance takes beyond the lower airways' own */
        v->lung_flow += w->lung_coef * (net->u[w->lung_port] - v->lung_flow);
        net->p[w->lungs] = v->p_lung_now + w->lung_excess * v->lung_flow;
        ch_net_set_port(net, w->glottis_port, ch_glottis_next(&v->glottis, net->p[sub] - net->p[supra]));
        if (ch_decimator_push(&v->dec, ch_net_step(net)))
            out[i++] = output_sample(v);
        if ((++v->sub & 3) == 0) { /* pressure for the picture; the pharynx and mouth are neighbours */
            for (int k = 0; k < w->pharynx.n + w->oral.n; k += 4) {
                ch_v4 p = v4_load(&net->p[supra + k]);
                v4_store(&v->rms_acc[k], v4_load(&v->rms_acc[k]) + p * p);
            }
            v->rms_count++;
        }
    }
}

void ch_voice_schedule(ch_voice *v, const ch_gestures *g, double lead)
{
    ch_score_add(&v->score, g->g, g->n, v->clock + lead);
}

void ch_voice_release(ch_voice *v, int tag)
{
    ch_score_release(&v->score, tag, v->clock);
}

void ch_voice_cancel(ch_voice *v)
{
    v->score.n = 0;
}

void ch_voice_telemetry(ch_voice *v, ch_telemetry *t)
{
    const ch_airway *w = &v->airway;
    int n = w->pharynx.n + w->oral.n;
    memcpy(t->artic, v->artic.x, sizeof(t->artic));
    t->n_ph = w->pharynx.n;
    t->n_or = w->oral.n;
    double c = v->rms_count ? v->rms_count : 1.0;
    for (int i = 0; i < n; i++) {
        t->area[i] = (float)(i < t->n_ph ? w->ph_area[i] : w->or_area[i - t->n_ph]);
        t->pressure[i] = (float)sqrt(v->rms_acc[i] / c);
        t->flow[i] = (float)v->flow_sm[i];
    }
    memset(v->rms_acc, 0, sizeof(v->rms_acc));
    v->rms_count = 0;
    /* the two last complete cycles of the folds */
    int start = (v->scope_pos + CH_SCOPE_LEN - 512) % CH_SCOPE_LEN, len = 512;
    if (v->cycle_idx >= 3 && v->glottis.voicing > 0.2) {
        int c2 = v->cycle_starts[(v->cycle_idx - 3) & 7], c0 = v->cycle_starts[(v->cycle_idx - 1) & 7];
        int span = (c0 + CH_SCOPE_LEN - c2) % CH_SCOPE_LEN;
        if (span > 8 && span < CH_SCOPE_LEN / 2) {
            start = c2;
            len = span;
        }
    }
    for (int i = 0; i < CH_SCOPE_POINTS; i++) {
        int k = (start + (i * len) / CH_SCOPE_POINTS) % CH_SCOPE_LEN;
        t->glottal_area[i] = v->scope_area[k];
        t->glottal_flow[i] = v->scope_flow[k];
    }
    t->noise_level = 0.0;
    t->noise_at = -1;
    for (int i = 0; i < w->net.n_noise; i++) {
        const ch_noise *s = &w->net.noise[i];
        if (s->level <= t->noise_level)
            continue;
        t->noise_level = s->level;
        t->noise_at = s->src == w->glottis_port    ? 0
                      : s->src >= w->oral.branch   ? t->n_ph + s->src - w->oral.branch
                                                   : s->src - w->pharynx.branch;
    }
    t->out_rms = sqrt(v->out_acc / (v->out_count ? v->out_count : 1.0));
    v->out_acc = 0.0;
    v->out_count = 0;
    t->ph_len = w->ph_len;
    t->or_len = w->or_len;
    t->f0 = v->glottis.f0_now;
    t->voicing = v->glottis.voicing;
    t->p_lung = v->p_lung_now / CH_CM_H2O;
    t->gate = v->gate;
    t->clock = v->clock;
    t->label[0] = 0;
    double best = 0.0;
    for (int i = 0; i < v->score.n; i++) {
        const ch_gesture *g = &v->score.g[i];
        uint32_t artics = g->mask & ((1u << CH_N_ARTIC) - 1);
        double a = ch_activation(g, v->clock) * ch_min(g->strength, 2.0);
        if (artics && artics != (1u << CH_VELUM) && g->label[0] && a >= best && a > 0.0) {
            best = a;
            memcpy(t->label, g->label, sizeof(t->label));
        }
    }
}
