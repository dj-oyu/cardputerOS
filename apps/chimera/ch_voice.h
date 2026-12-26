/* CHIMERA for CardputerOS: the human voice. Lungs, vocal folds and the articulated airway, simulated above 60 kHz
 * and decimated to the output rate.
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt). */
#ifndef CH_VOICE_H
#define CH_VOICE_H

#include "ch_net.h"
#include "ch_score.h"

/* ---- vocal folds: an area waveform that opens the glottal port; the network makes the flow */
typedef struct {
    double f0, amplitude, abduction, chink, open_quotient, open_with_abduction, skew, closure_sharpness, effort;
    double jitter, shimmer, vibrato_depth, vibrato_rate, drift, fry, diplophonia, closure, chaos, parting;
} ch_glottis_params;

typedef struct {
    double fs;
    ch_glottis_params p;
    double phase, cycle_amp, cycle_period, chaos_x, vib_phase, drift_value, pitch_factor;
    uint32_t cycle;
    int drift_counter;
    ch_rng rng;
    ch_drift drift;
    double voicing, dp_sm, dp_coef, voice_coef, area, f0_now, threshold, static_sm, closure_sm, amp_sm, sm_coef;
} ch_glottis;

void ch_glottis_init(ch_glottis *g, double fs);
double ch_glottis_next(ch_glottis *g, double dp);

/* ---- Kaiser-windowed FIR decimator */
#define CH_DEC_TAPS 24
#define CH_DEC_MAX 8
typedef struct {
    int factor, taps, pos, count;
    double h[CH_DEC_TAPS * CH_DEC_MAX + 1], buf[2 * (CH_DEC_TAPS * CH_DEC_MAX + 1)], value;
} ch_decimator;

void ch_decimator_init(ch_decimator *d, int factor);
bool ch_decimator_push(ch_decimator *d, double x);

/* ---- airway */
#define CH_MAX_TUBE 48
typedef struct {
    ch_net net;
    ch_tract tract;
    ch_body body;
    ch_frame frame;
    ch_tube trachea, pharynx, oral, nasal, fossa;
    int lungs, lung_port, glottis_port, velum_port;
    double lung_excess, lung_coef, dx_stable;
    double ph_area[CH_MAX_TUBE], ph_min[CH_MAX_TUBE], or_area[CH_MAX_TUBE], or_min[CH_MAX_TUBE];
    double base[4][CH_MAX_TUBE]; /* areas the control step started from, for the rate limits */
    double ph_len, or_len, noise_folds, noise_mouth, noise_teeth;
} ch_airway;

/* An airway by itself, to look at a posture: ch_airway_pose leaves the outlines in w->frame and the areas in ph_area
 * and or_area. */
bool ch_airway_init(ch_airway *w, double fs, const ch_body *body);
void ch_airway_pose(ch_airway *w, const double *x);
/* its transfer function (dB) at n frequencies from f0 on, df apart, and the peaks of one: the formants (Hz) */
void ch_transfer(ch_airway *w, float f0, float df, int n, float *db);
int ch_peaks(const float *db, float f0, float df, int n, float *hz, int max);

/* ---- the voice */
typedef struct {
    double f0, glide, pressure, breathiness, tension, fry, roughness, vibrato_depth, vibrato_rate, drift, brightness;
    bool voiced; /* false: whisper */
} ch_source;
extern const ch_source ch_source_default;

#define CH_BLOCK 64 /* output samples between two looks at the score */
#define CH_SCOPE_LEN 2048
#define CH_SCOPE_POINTS 128

typedef struct {
    double fs_out, fs;
    int m; /* internal samples per output sample */
    ch_airway airway;
    ch_glottis glottis;
    ch_artics artic;
    ch_source source;
    ch_decimator dec;
    int ctrl_every, ctrl_counter;
    double gate, gate_target, breath_hold, p_lung_now, p_lung_step, lung_flow, f0, gain, dc_x, dc_y, dc_coef;
    ch_gestures score;
    double clock; /* s */
    double base_abduction, bend, bend_sm;
    bool scored_f0;
    double lim_env, lim_release;
    int lim_hold, lim_hold_n;
    double last_x[CH_N_ARTIC]; /* the posture the areas were computed for */
    bool settled;
    /* for the pictures */
    ch_real rms_acc[2 * CH_MAX_TUBE + 4];
    double flow_sm[2 * CH_MAX_TUBE];
    uint32_t rms_count, sub;
    float scope_area[CH_SCOPE_LEN], scope_flow[CH_SCOPE_LEN];
    int scope_pos, cycle_starts[8], cycle_idx;
    double last_phase, out_acc;
    uint32_t out_count;
} ch_voice;

typedef struct {
    double artic[CH_N_ARTIC];
    int n_ph, n_or;
    float area[2 * CH_MAX_TUBE], pressure[2 * CH_MAX_TUBE], flow[2 * CH_MAX_TUBE];
    double ph_len, or_len, f0, voicing, p_lung, out_rms, noise_level, gate, clock;
    int noise_at; /* tract section where the loudest turbulence is, -1 = none */
    float glottal_area[CH_SCOPE_POINTS], glottal_flow[CH_SCOPE_POINTS]; /* the last two cycles */
    char label[CH_LABEL]; /* what is being said */
} ch_telemetry;

/* internal samples per output sample: the smallest factor that simulates above 60 kHz */
int ch_oversample_for(double fs_out);
/* false when the rate does not fit. Zeroes *v: free its score first when it is in use. */
bool ch_voice_init(ch_voice *v, double fs_out, const ch_body *body);
/* simulated at m times the output rate; less than 60 kHz in all is cheaper, with fewer and longer sections */
bool ch_voice_init_at(ch_voice *v, double fs_out, int m, const ch_body *body);
void ch_voice_free(ch_voice *v);
void ch_voice_apply_source(ch_voice *v); /* after a change of v->source */
void ch_voice_render(ch_voice *v, float *out, int n);
void ch_voice_schedule(ch_voice *v, const ch_gestures *g, double lead); /* times relative to now */
void ch_voice_release(ch_voice *v, int tag);
void ch_voice_cancel(ch_voice *v);
void ch_voice_telemetry(ch_voice *v, ch_telemetry *t); /* and starts the averages again */

#endif
