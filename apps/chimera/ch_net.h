/* CHIMERA for CardputerOS: branched airway acoustics, a staggered-grid FDTD transmission-line network.
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt).
 *
 * Nodes carry pressure and a volume, branches carry volume velocity between two nodes, leapfrog in time.
 * The branch state is L*U, so a closing branch forgets its flow; kinetic losses are Borda-Carnot, the walls
 * yield, and open ends have a parallel R-L radiation load. The output is d/dt of the radiated flow. */
#ifndef CH_NET_H
#define CH_NET_H

#include "ch_math.h"
#include "ch_vec.h"

#define CH_MAX_NODES 128
#define CH_MAX_TUBES 24
#define CH_MAX_RAD 6
#define CH_MAX_NOISE 16

typedef struct {
    double mass, resistance, stiffness; /* per unit area */
} ch_wall;

extern const ch_wall ch_wall_soft, ch_wall_trachea, ch_wall_nasal;

typedef struct {
    int n;
    double length;
    double area;           /* uniform area, or */
    const double *profile; /* n areas */
    const ch_wall *wall;   /* NULL: rigid */
    double perimeter;      /* relative to a circle; 0 = 1 */
    double viscous;        /* multiplier on viscous resistance; 0 = 1 */
    double wall_radiation; /* share of the wall flow radiated through the skin */
} ch_tube_spec;

typedef struct {
    int index, n, first, branch;
} ch_tube;

typedef struct {
    double area, length, k_entrance, k_exit, slit, extra_r;
    bool no_half; /* leave out the half sections next to it */
} ch_port_spec;

#define CH_PORT(a, l) {.area = (a), .length = (l), .k_entrance = 0.4, .k_exit = 1.0}

typedef struct {
    int src, fwd, bwd; /* branch whose flow drives it; where it goes for each flow direction */
    double gain, lowpass_hz, highpass_hz;
} ch_noise_spec;

typedef struct {
    int src, fwd, bwd;
    double gain, hp, lp1, lp2, lp_coef, hp_coef, level;
} ch_noise;

/* Branches: the one from node k to k + 1 inside a tube has the number k; ports and connections follow from CH_EXTRA.
 * So a tube's sections are neighbours in memory, and ch_net_step takes four at a time. */
#define CH_EXTRA CH_MAX_NODES
#define CH_MAX_EXTRA 16
#define CH_BRANCHES (CH_EXTRA + CH_MAX_EXTRA)

typedef struct {
    double fs, t, inv_t;
    int n_tubes, n_nodes, n_extra, n_rad, n_noise;
    ch_tube tubes[CH_MAX_TUBES];
    double tube_length[CH_MAX_TUBES];
    bool still, settled; /* no wall moves in this block; what follows from the geometry stands */
    bool quiet;          /* and spill is 0 */
    /* The walls move `coarse` steps at a time, 1, 2 or 4 (a divisor of the block): most of the work follows from them.
     * More than 1 is a rougher copy of upstream, for a processor that does not keep up. */
    int coarse, geometry_in;

    /* nodes */
#define CH_N(name) ch_real name[CH_MAX_NODES]
    CH_N(p);
    CH_N(area), area_target[CH_MAX_NODES], area_step[CH_MAX_NODES];
    CH_N(amin), amin_target[CH_MAX_NODES], amin_step[CH_MAX_NODES];
    CH_N(dx), dx_target[CH_MAX_NODES], dx_step[CH_MAX_NODES];
    CH_N(spill), vol_src1[CH_MAX_NODES], vol_src2[CH_MAX_NODES], vol[CH_MAX_NODES];
    CH_N(inv_a), inv_amin[CH_MAX_NODES], half_l[CH_MAX_NODES], half_r[CH_MAX_NODES];
    CH_N(x_in); /* what ports and connections bring */
    CH_N(gain), flow_sum[CH_MAX_NODES]; /* pressure per flow and step; 0 for the nodes done one by one */
    CH_N(wall_perim), wall_rad[CH_MAX_NODES], visc_f[CH_MAX_NODES];
    CH_N(wall_a), wall_q[CH_MAX_NODES], wall_k[CH_MAX_NODES], wall_f[CH_MAX_NODES];
    CH_N(wall_y), wall_v[CH_MAX_NODES];
    CH_N(inside); /* 1: joined to the next node; 0 */
#undef CH_N
    bool is_junction[CH_MAX_NODES], fixed[CH_MAX_NODES];
    int8_t rad_of[CH_MAX_NODES];
    int16_t nbr_start[CH_MAX_NODES + 1], nbr[2 * CH_BRANCHES], nbr_branch[2 * CH_BRANCHES];
    int16_t special[CH_MAX_NODES]; /* junctions, openings and sealed cells */
    int n_special;

    /* branches */
#define CH_B(name) ch_real name[CH_BRANCHES]
    CH_B(u);
    CH_B(mom), l_prev[CH_BRANCHES], psrc[CH_BRANCHES], open[CH_BRANCHES] /* 1 or 0 */;
    CH_B(b_q), b_l[CH_BRANCHES], b_kf[CH_BRANCHES], b_kb[CH_BRANCHES], branch_area[CH_BRANCHES], inv_l[CH_BRANCHES];
#undef CH_B
    ch_real u_in[CH_MAX_NODES + 4]; /* u, one further: what flows into a node from the one before */

#define CH_X(name) ch_real name[CH_MAX_EXTRA]
    CH_X(port_area);
    CH_X(port_area_target), port_area_step[CH_MAX_EXTRA];
    CH_X(port_len), port_kin[CH_MAX_EXTRA], port_kex[CH_MAX_EXTRA], port_slit[CH_MAX_EXTRA], port_r[CH_MAX_EXTRA];
#undef CH_X
    int16_t x_a[CH_MAX_EXTRA], x_b[CH_MAX_EXTRA];
    bool x_port[CH_MAX_EXTRA], port_half[CH_MAX_EXTRA];

    int16_t rad_nodes[CH_MAX_RAD];
    ch_real rad_ul[CH_MAX_RAD], rad_l_prev[CH_MAX_RAD], rad_u[CH_MAX_RAD];
    double rad_prev_total;

    ch_noise noise[CH_MAX_NOISE];
    ch_rng rng;
    double closed_area, min_node_area, viscous_scale, viscous_omega, noise_scale;
    double volume_source_hz, squeeze_area, vol_lp_coef, visc, noise_norm;
    bool overflow; /* a tube or branch did not fit: the network is not usable */
} ch_net;

void ch_net_init(ch_net *w, double fs);
ch_tube ch_net_tube(ch_net *w, const ch_tube_spec *s);
int ch_net_connect(ch_net *w, int a, int b);
int ch_net_port(ch_net *w, int a, int b, const ch_port_spec *s);
int ch_net_cavity(ch_net *w, double volume, const ch_wall *wall);
int ch_net_pressure_node(ch_net *w);
int ch_net_radiation(ch_net *w, int node);
void ch_net_finalize(ch_net *w);

void ch_net_tube_targets(ch_net *w, ch_tube t, const double *areas, double length /* <= 0: keep */,
                         const double *min_areas /* or NULL */);
void ch_net_node_target(ch_net *w, int node, double area);
void ch_net_port_target(ch_net *w, int branch, double area);
void ch_net_snap(ch_net *w);
void ch_net_begin_block(ch_net *w, int samples);
void ch_net_set_noise(ch_net *w, const ch_noise_spec *list, int n);
extern bool ch_net_neon; /* ch_vec.h: estimates instead of divisions and roots */
double ch_net_step(ch_net *w);
void ch_net_derive(ch_net *w); /* the branches of the geometry as it is, for ch_transfer */

static inline int ch_tube_node(ch_tube t, int i)
{
    return t.first + i;
}
static inline int ch_tube_last(ch_tube t)
{
    return t.first + t.n - 1;
}
static inline void ch_net_set_port(ch_net *w, int branch, double area)
{
    int x = branch - CH_EXTRA;
    w->port_area[x] = w->port_area_target[x] = (ch_real)(area < 0.0 ? 0.0 : area);
    w->port_area_step[x] = 0;
}

#endif
