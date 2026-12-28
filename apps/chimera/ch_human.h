/* CHIMERA for CardputerOS: the human midsagittal vocal tract.
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt).
 *
 * Head frame in cm: x forward, y up, the glottis at (0,0) for a neutral larynx. The outer wall is the pharynx,
 * velum, palate, incisors and upper lip; the inner wall is the epiglottis, tongue, lower incisors and lower lip,
 * the lower parts carried by the jaw. A grid of rays measures the gap between them, and a law per region makes
 * areas of the gaps. */
#ifndef CH_HUMAN_H
#define CH_HUMAN_H

#include "ch_math.h"

/* the articulators, in the engine's order */
enum {
    CH_JAW, CH_TBX, CH_TBY, CH_TTX, CH_TTY, CH_CURL, CH_ROOT, CH_LIP_AP, CH_LIP_PROT, CH_LIP_WIDTH, CH_LABIODENTAL,
    CH_VELUM, CH_LARYNX, CH_EPILARYNX, CH_VENTRICULAR, CH_LATERAL, CH_DORSUM,
    CH_N_ARTIC
};

typedef struct {
    double x, y;
} ch_v2;

/* some of the articulators: bit k of mask says that v[k] is set */
typedef struct {
    uint32_t mask;
    double v[CH_N_ARTIC];
} ch_patch;

static inline void ch_patch_set(ch_patch *p, int k, double x)
{
    p->mask |= 1u << k;
    p->v[k] = x;
}
static inline bool ch_patch_has(const ch_patch *p, int k)
{
    return (p->mask >> k) & 1u;
}

typedef struct {
    const char *name;
    double scale;         /* 1 = adult male */
    double pharynx;       /* extra pharynx length scale */
    double tongue_radius; /* cm, before the scale */
    double lip_width;
    double fold_length; /* 1 = adult male */
    double open_phase;  /* how much more of the cycle the folds are apart than his */
    double f0;          /* usual speaking pitch */
    /* octaves away from upstream's: the turbulence at the folds, at the narrowest point and at the teeth; the nose's
     * width and length, the opening to its sinus and that one's volume; how far the folds part until they stop (upstream's
     * does not shrink with the body, so a small one hardly gets a voiceless consonant); how fast the articulators are */
    double noise_folds, noise_mouth, noise_teeth, nose_width, nose_length, ostium, sinus, parting, speed;
} ch_body;

enum { CH_MALE, CH_FEMALE, CH_CHILD, CH_N_BODY };
extern const ch_body ch_bodies[CH_N_BODY];
extern const double ch_neutral[CH_N_ARTIC];

#define CH_POINTS 160
typedef struct {
    int n;
    ch_v2 p[CH_POINTS];
} ch_line;

typedef struct {
    ch_v2 inner, outer, mid;
    double d, area, s;
    int region; /* 1 pharynx, 2 oral, 3 teeth and lips */
} ch_grid;

/* one posture: outlines for drawing, and the grid */
typedef struct {
    ch_line outer, inner, tongue, velum, upper_lip, lower_lip;
    ch_v2 upper_teeth[5], lower_teeth[4], jaw[7], epiglottis[3];
    ch_v2 glottis, tip, tongue_center;
    double tongue_radius;
    ch_grid grid[64];
    int n_grid, split; /* the oral tube begins at grid[split] */
    double length, pharynx_length, teeth_s, lip_s, velum_port, lip_area;
} ch_frame;

typedef struct {
    ch_body body;
    double k;
    ch_line phar_wall, palate, nasal; /* fixed outlines */
    ch_v2 pns, condyle, polar_c, polar_c2;
    /* signed closest approach of the tongue tip and body to the roof, and the roof's normal there */
    double contact_tip, contact_body;
    ch_v2 contact_tip_n, contact_body_n;
    /* scratch */
    ch_line s_vel_oral, s_vel_nasal, s_root, s_arc, s_blade, s_under, s_lip, s_roof, s_out, s_tips;
    double cum[CH_POINTS];
} ch_tract;

void ch_tract_init(ch_tract *t, const ch_body *body);
/* template coordinates -> body coordinates, and back */
ch_v2 ch_tract_p(const ch_tract *t, double x, double y);
ch_v2 ch_tract_unp(const ch_tract *t, double x, double y);
void ch_tract_compute(ch_tract *t, const double a[CH_N_ARTIC], ch_frame *f);
/* the grid as two uniform tubes, glottis to velum and velum to lips: harmonic mean and minimum per section */
void ch_tract_resample(const ch_tract *t, const double a[CH_N_ARTIC], const ch_frame *f, double *ph, double *ph_min,
                       int n_ph, double *or_, double *or_min, int n_or);
/* where the tongue tip rests for this jaw and tongue body */
ch_v2 ch_rest_tip(double jaw, double tb_x, double tb_y);

#endif
