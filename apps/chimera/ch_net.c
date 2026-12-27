/* CHIMERA for CardputerOS: the airway network (see ch_net.h).
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt). */
#include "ch_net.h"

const ch_wall ch_wall_soft = {1.5, 1600.0, 3.0e5};
const ch_wall ch_wall_trachea = {0.6, 1000.0, 1.0e6};
const ch_wall ch_wall_nasal = {1.0, 3000.0, 1.0e6};

void ch_net_init(ch_net *w, double fs)
{
    memset(w, 0, sizeof(*w));
    w->fs = fs;
    w->t = 1.0 / fs;
    w->inv_t = fs;
    w->volume_source_hz = 60.0;
    w->squeeze_area = 0.12;
    w->rng = ch_rng_new(12345);
    w->closed_area = 2e-4;
    w->min_node_area = 0.02;
    w->viscous_scale = 1.0;
    w->viscous_omega = 2.0 * CH_PI * 700.0;
    w->noise_scale = 1.0;
    w->coarse = 1;
    memset(w->rad_of, -1, sizeof(w->rad_of));
}

static int extra(ch_net *w, int a, int b)
{
    if (w->n_extra >= CH_MAX_EXTRA) {
        w->overflow = true;
        return CH_EXTRA;
    }
    w->x_a[w->n_extra] = (int16_t)a;
    w->x_b[w->n_extra] = (int16_t)b;
    return CH_EXTRA + w->n_extra++;
}

ch_tube ch_net_tube(ch_net *w, const ch_tube_spec *s)
{
    if (w->n_tubes >= CH_MAX_TUBES || w->n_nodes + s->n > CH_MAX_NODES - 4) {
        w->overflow = true;
        return (ch_tube){0, 1, 0, 0};
    }
    ch_tube t = {w->n_tubes, s->n, w->n_nodes, w->n_nodes};
    w->tubes[w->n_tubes] = t;
    w->tube_length[w->n_tubes++] = s->length;
    w->n_nodes += s->n;
    for (int i = 0; i < s->n; i++) {
        int k = t.first + i;
        w->area[k] = w->area_target[k] = w->amin[k] = w->amin_target[k] = s->profile ? s->profile[i] : s->area;
        w->dx[k] = w->dx_target[k] = s->length / s->n;
        w->visc_f[k] = s->viscous != 0.0 ? s->viscous : 1.0;
        if (s->wall) { /* m v' + r v + k y = p, the damping centred */
            double m = s->wall->mass * w->inv_t, r = 0.5 * s->wall->resistance;
            w->wall_a[k] = (ch_real)(m - r);
            w->wall_q[k] = (ch_real)(1.0 / (m + r));
            w->wall_k[k] = (ch_real)s->wall->stiffness;
        }
        w->wall_perim[k] = (s->perimeter != 0.0 ? s->perimeter : 1.0) * 2.0 * sqrt(CH_PI);
        w->wall_rad[k] = s->wall_radiation;
        w->inside[k] = i + 1 < s->n;
    }
    return t;
}

int ch_net_connect(ch_net *w, int a, int b)
{
    return extra(w, a, b);
}

int ch_net_port(ch_net *w, int a, int b, const ch_port_spec *s)
{
    int j = extra(w, a, b), x = j - CH_EXTRA;
    w->x_port[x] = true;
    w->port_area[x] = w->port_area_target[x] = s->area;
    w->port_len[x] = s->length;
    w->port_kin[x] = s->k_entrance;
    w->port_kex[x] = s->k_exit;
    w->port_slit[x] = s->slit;
    w->port_half[x] = !s->no_half;
    w->port_r[x] = s->extra_r;
    return j;
}

int ch_net_cavity(ch_net *w, double volume, const ch_wall *wall)
{
    double len = cbrt(volume);
    return ch_net_tube(w, &(ch_tube_spec){.n = 1, .length = len, .area = volume / len, .wall = wall, .perimeter = 1.2})
        .first;
}

int ch_net_pressure_node(ch_net *w)
{
    int k = ch_net_tube(w, &(ch_tube_spec){.n = 1, .length = 1.0, .area = 100.0}).first;
    w->fixed[k] = true;
    return k;
}

int ch_net_radiation(ch_net *w, int node)
{
    if (w->n_rad >= CH_MAX_RAD) {
        w->overflow = true;
        return 0;
    }
    w->rad_nodes[w->n_rad] = (int16_t)node;
    w->rad_of[node] = (int8_t)w->n_rad;
    return w->n_rad++;
}

/* the ends of branch j; false: no such branch */
static bool ends(const ch_net *w, int j, int *a, int *b)
{
    if (j < CH_EXTRA) {
        *a = j;
        *b = j + 1;
        return j < w->n_nodes && w->inside[j] != 0;
    }
    j -= CH_EXTRA;
    if (j >= w->n_extra)
        return false;
    *a = w->x_a[j];
    *b = w->x_b[j];
    return true;
}

void ch_net_finalize(ch_net *w)
{
    int n = w->n_nodes, a, b;
    int16_t degree[CH_MAX_NODES] = {0}, fill[CH_MAX_NODES];
    for (int j = 0; j < CH_BRANCHES; j++)
        if (ends(w, j, &a, &b)) {
            degree[a]++;
            degree[b]++;
        }
    w->nbr_start[0] = 0;
    for (int k = 0; k < n; k++) {
        w->is_junction[k] = degree[k] >= 3;
        fill[k] = w->nbr_start[k];
        w->nbr_start[k + 1] = (int16_t)(w->nbr_start[k] + degree[k]);
    }
    for (int j = 0; j < CH_BRANCHES; j++)
        if (ends(w, j, &a, &b)) {
            w->nbr_branch[fill[a]] = w->nbr_branch[fill[b]] = (int16_t)j;
            w->nbr[fill[a]++] = (int16_t)b;
            w->nbr[fill[b]++] = (int16_t)a;
        }
    w->vol_lp_coef = 1.0 - exp((-2.0 * CH_PI * w->volume_source_hz) / w->fs);
    for (int k = 0; k < n; k++) {
        w->vol[k] = ch_max(w->area[k], w->min_node_area) * w->dx[k];
        w->inv_a[k] = 1.0 / ch_max(w->area[k], 1e-6);
    }
}

void ch_net_tube_targets(ch_net *w, ch_tube t, const double *areas, double length, const double *min_areas)
{
    for (int i = 0; i < t.n; i++) {
        double a = ch_max(0.0, areas[i]);
        w->area_target[t.first + i] = a;
        w->amin_target[t.first + i] = min_areas ? ch_max(0.0, ch_min(a, min_areas[i])) : a;
    }
    if (length > 0.0) {
        w->tube_length[t.index] = length;
        for (int i = 0; i < t.n; i++)
            w->dx_target[t.first + i] = length / t.n;
    }
}

void ch_net_node_target(ch_net *w, int node, double area)
{
    w->area_target[node] = w->amin_target[node] = ch_max(0.0, area);
}

void ch_net_port_target(ch_net *w, int branch, double area)
{
    w->port_area_target[branch - CH_EXTRA] = ch_max(0.0, area);
}

void ch_net_snap(ch_net *w)
{
    w->settled = false;
    for (int k = 0; k < w->n_nodes; k++) {
        w->area[k] = w->area_target[k];
        w->amin[k] = w->amin_target[k];
        w->dx[k] = w->dx_target[k];
        w->vol[k] = ch_max(w->area[k], w->min_node_area) * w->dx[k];
        w->inv_a[k] = 1.0 / ch_max(w->area[k], 1e-6);
        w->area_step[k] = w->amin_step[k] = w->dx_step[k] = 0.0;
    }
    for (int x = 0; x < w->n_extra; x++) {
        w->port_area[x] = w->port_area_target[x];
        w->port_area_step[x] = 0;
    }
}

/* A part of the network that has died away shrinks into the denormal range and stays there. */
#define tiny(x)                                                                                                        \
    do {                                                                                                               \
        if (fabs(*(x)) < 1e-30)                                                                                        \
            *(x) = 0;                                                                                                  \
    } while (0)

/* In single precision a ramp does not quite reach its target: a wall this close is put there. */
#ifdef CH_DOUBLE
#define AT_TARGET 0.0
#else
#define AT_TARGET 3e-5
#endif
static ch_real step_to(double target, ch_real *now, double inv, bool *still)
{
    double d = target - *now;
    if (fabs(d) <= AT_TARGET * fabs(target)) {
        *now = (ch_real)target;
        return 0;
    }
    *still = false;
    return (ch_real)(d * inv);
}

static void flush_state(ch_net *w)
{
    for (int k = 0; k < w->n_nodes; k++) {
        if (!w->fixed[k])
            w->p[k] = 0.0;
        w->wall_v[k] = 0.0;
        if (fabs(w->wall_y[k]) < 1e-12)
            w->wall_y[k] = 0.0;
    }
    memset(w->u, 0, sizeof(w->u));
    memset(w->mom, 0, sizeof(w->mom));
    memset(w->rad_ul, 0, sizeof(w->rad_ul));
}

void ch_net_begin_block(ch_net *w, int samples)
{
    double inv = 1.0 / (samples > 1 ? samples : 1), max_p = 0.0, max_u = 0.0;
    double inv_g = samples > w->coarse ? w->coarse * inv : 1.0;
    bool still = true, ports = true;
    for (int k = 0; k < w->n_nodes; k++) {
        w->area_step[k] = step_to(w->area_target[k], &w->area[k], inv_g, &still);
        w->amin_step[k] = step_to(w->amin_target[k], &w->amin[k], inv_g, &still);
        w->dx_step[k] = step_to(w->dx_target[k], &w->dx[k], inv_g, &still);
        if (!w->fixed[k])
            max_p = ch_max(max_p, ch_absr(w->p[k]));
    }
    w->still = still;
    w->geometry_in = 0;
    w->settled = false; /* the first step of the block derives everything again */
    for (int j = 0; j < CH_BRANCHES; j++) {
        max_u = ch_max(max_u, ch_absr(w->u[j]));
        tiny(&w->u[j]);
        tiny(&w->mom[j]);
    }
    if (max_p < 1e-9 && max_u < 1e-9)
        flush_state(w);
    for (int x = 0; x < w->n_extra; x++)
        w->port_area_step[x] = step_to(w->port_area_target[x], &w->port_area[x], inv, &ports);
    for (int k = 0; k < w->n_nodes; k++) {
        if (!w->fixed[k])
            tiny(&w->p[k]);
        tiny(&w->wall_v[k]);
        tiny(&w->wall_y[k]);
        tiny(&w->vol_src1[k]);
        tiny(&w->vol_src2[k]);
    }
    for (int r = 0; r < w->n_rad; r++) {
        tiny(&w->rad_ul[r]);
        tiny(&w->rad_u[r]);
    }
    tiny(&w->rad_prev_total);
    for (int i = 0; i < w->n_noise; i++) {
        tiny(&w->noise[i].hp);
        tiny(&w->noise[i].lp1);
        tiny(&w->noise[i].lp2);
        tiny(&w->noise[i].level);
    }
    w->visc = sqrt((CH_RHO * CH_MU * w->viscous_omega) / 2.0) * w->viscous_scale;
    w->noise_norm = w->noise_scale * sqrt(96000.0 / w->fs); /* white noise power per Hz: 96 kHz reference */
}

/* Replace the turbulence sources; one that stays (same src and fwd) keeps its filters, so nothing clicks. */
void ch_net_set_noise(ch_net *w, const ch_noise_spec *list, int n)
{
    ch_noise next[CH_MAX_NOISE];
    if (n > CH_MAX_NOISE)
        n = CH_MAX_NOISE;
    for (int i = 0; i < n; i++) {
        const ch_noise_spec *s = &list[i];
        ch_noise o = {.src = s->src, .fwd = s->fwd, .bwd = s->bwd, .gain = s->gain};
        o.lp_coef = 1.0 - exp((-2.0 * CH_PI * s->lowpass_hz) / w->fs);
        o.hp_coef = exp((-2.0 * CH_PI * s->highpass_hz) / w->fs);
        for (int j = 0; j < w->n_noise; j++)
            if (w->noise[j].src == s->src && w->noise[j].fwd == s->fwd) {
                o.hp = w->noise[j].hp;
                o.lp1 = w->noise[j].lp1;
                o.lp2 = w->noise[j].lp2;
                break;
            }
        next[i] = o;
    }
    memcpy(w->noise, next, (size_t)n * sizeof(next[0]));
    w->n_noise = n;
}

static void compute_noise(ch_net *w)
{
    const double sat = 12000.0 * 12000.0 - CH_RE_CRIT * CH_RE_CRIT;
    for (int i = 0; i < w->n_noise; i++) {
        ch_noise *s = &w->noise[i];
        double a = w->branch_area[s->src], u = w->u[s->src], amp = 0.0;
        if (a > w->closed_area) {
            double re2 = (4.0 * u * u) / (CH_NU * CH_NU * CH_PI * a); /* Re = |U| 2/(nu sqrt(pi A)), squared */
            if (re2 > CH_RE_CRIT * CH_RE_CRIT) {
                double x = re2 - CH_RE_CRIT * CH_RE_CRIT;
                amp = (s->gain * w->noise_norm * x) / (1.0 + x / sat);
            }
        }
        double v = ch_rng_bipolar(&w->rng) * 1.732;
        s->hp += (1.0 - s->hp_coef) * (v - s->hp);
        s->lp1 += s->lp_coef * (v - s->hp - s->lp1);
        s->lp2 += s->lp_coef * (s->lp1 - s->lp2);
        s->level = amp;
        if (amp == 0.0)
            continue;
        if (u >= 0.0)
            w->psrc[s->fwd] += amp * s->lp2;
        else
            w->psrc[s->bwd] -= amp * s->lp2;
    }
}

static inline bool node_open(const ch_net *w, int m)
{
    return ch_min(w->area[m], w->amin[m]) >= w->squeeze_area || w->amin_target[m] >= w->squeeze_area;
}

/* A nearly closed cell cannot hold the air its walls push: it goes to the open neighbours. raw: the volume it lost. */
static void squeeze(ch_net *w, int k, double raw)
{
    double tt = w->amin[k] / w->squeeze_area, keep = tt * tt * (3.0 - 2.0 * tt);
    w->spill[k] += (ch_real)(raw * keep);
    int open = 0;
    for (int e = w->nbr_start[k]; e < w->nbr_start[k + 1]; e++)
        open += node_open(w, w->nbr[e]);
    if (!open)
        return; /* a sealed pocket: the air leaves sideways */
    double share = raw * (1.0 - keep) / open;
    for (int e = w->nbr_start[k]; e < w->nbr_start[k + 1]; e++)
        if (node_open(w, w->nbr[e]))
            w->spill[w->nbr[e]] += (ch_real)share;
}

/* a connection between tubes, as the sections inside them */
static void join(ch_net *w, int j, int a, int b)
{
    const double half_rho = 0.5 * CH_RHO;
    double ae = ch_min(w->amin[a], w->amin[b]);
    w->branch_area[j] = (ch_real)ae;
    w->open[j] = ae >= w->closed_area;
    if (w->open[j] == 0)
        return;
    double l = half_rho * (w->half_l[a] + w->half_l[b]);
    double ef = w->inv_amin[a] - w->inv_a[b], eb = w->inv_amin[b] - w->inv_a[a];
    double jf = ef > 0.0 ? half_rho * ef * ef : 0.0, jb = eb > 0.0 ? half_rho * eb * eb : 0.0;
    w->b_kf[j] = (ch_real)(4.0 * (jf + 0.1 * jb));
    w->b_kb[j] = (ch_real)(4.0 * (jb + 0.1 * jf));
    w->b_l[j] = (ch_real)l;
    w->b_q[j] = (ch_real)(l * w->inv_t + 0.5 * w->visc * (w->half_r[a] + w->half_r[b]));
    if (l < w->l_prev[j])
        w->mom[j] = (ch_real)(l * w->u[j]);
    w->l_prev[j] = (ch_real)l;
}

/* 1) The walls move on by a step, and everything that follows from the geometry: the volume they displace, and the
 * inertance, resistance and losses of the branches. */
CH_INLINE void geometry(ch_net *w, const bool neon)
{
    const int n = w->n_nodes;
    const ch_v4 zero = v4_all(0.0), tiny_a = v4_all(1e-6), min_a = v4_all(w->min_node_area);
    const ch_v4 inv_t = v4_all(w->inv_t), inv_g = v4_all(w->inv_t / w->coarse), sq = v4_all(w->squeeze_area), gain = v4_all(w->t * CH_RHO_C2);
    memset(w->spill, 0, sizeof(w->spill));
    for (int k = 0; k < n; k += 4) {
        ch_v4 a = v4_max(zero, v4_load(&w->area[k]) + v4_load(&w->area_step[k]), neon);
        ch_v4 am = v4_min(a, v4_max(zero, v4_load(&w->amin[k]) + v4_load(&w->amin_step[k]), neon), neon);
        ch_v4 d = v4_load(&w->dx[k]) + v4_load(&w->dx_step[k]);
        ch_v4 ia = v4_inv(v4_max(a, tiny_a, neon), neon), held = v4_max(a, min_a, neon), v = held * d;
        ch_v4 sa = v4_sqrt(held, neon), perim = v4_load(&w->wall_perim[k]);
        ch_v4 raw = (v4_load(&w->vol[k]) - v) * inv_g;
        v4_store(&w->area[k], a);
        v4_store(&w->amin[k], am);
        v4_store(&w->dx[k], d);
        v4_store(&w->inv_a[k], ia);
        v4_store(&w->inv_amin[k], v4_inv(v4_max(am, tiny_a, neon), neon));
        v4_store(&w->half_l[k], d * ia);
        v4_store(&w->half_r[k], perim * d * v4_sqrt(v4_max(a, v4_all(1e-20), neon), neon) * ia * ia * v4_load(&w->visc_f[k]));
        v4_store(&w->wall_f[k], perim * sa * d);
        v4_store(&w->vol[k], v);
        /* the unused places behind the last node have no volume */
        v4_store(&w->gain[k], gain * v4_inv(v4_max(v, v4_all(1e-12), neon), neon));
        ch_m4 narrow = am < sq;
        v4_store(&w->spill[k], v4_load(&w->spill[k]) + v4_pick(narrow, zero, raw));
        if (narrow[0] | narrow[1] | narrow[2] | narrow[3])
            for (int i = 0; i < 4 && k + i < n; i++)
                if (narrow[i] && raw[i] != 0)
                    w->flow_sum[k + i] = raw[i]; /* its neighbours must have moved too: below */
                else
                    w->flow_sum[k + i] = 0;
        else
            v4_store(&w->flow_sum[k], zero);
    }
    w->n_special = 0;
    for (int k = 0; k < n; k++) {
        if (w->flow_sum[k] != 0)
            squeeze(w, k, w->flow_sum[k]);
        if (w->fixed[k] || w->is_junction[k] || w->rad_of[k] >= 0 || w->amin[k] < w->closed_area) {
            w->gain[k] = 0;
            if (!w->fixed[k])
                w->special[w->n_special++] = (int16_t)k;
        }
    }

    const ch_v4 half_rho = v4_all(0.5 * CH_RHO), half_visc = v4_all(0.5 * w->visc), closed = v4_all(w->closed_area);
    const ch_v4 one = v4_all(1.0), tenth = v4_all(0.1), four = v4_all(4.0 * 0.5 * CH_RHO);
    for (int k = 0; k < n; k += 4) {
        ch_v4 ae = v4_min(v4_load(&w->amin[k]), v4_load(&w->amin[k + 1]), neon);
        ch_v4 l = half_rho * (v4_load(&w->half_l[k]) + v4_load(&w->half_l[k + 1]));
        ch_v4 r = half_visc * (v4_load(&w->half_r[k]) + v4_load(&w->half_r[k + 1]));
        /* the jet leaving the narrowest point of the upstream node expands into the downstream one, and a small
         * vena contracta loss on the way into a narrower node */
        ch_v4 ef = v4_max(zero, v4_load(&w->inv_amin[k]) - v4_load(&w->inv_a[k + 1]), neon);
        ch_v4 eb = v4_max(zero, v4_load(&w->inv_amin[k + 1]) - v4_load(&w->inv_a[k]), neon);
        ch_v4 jf = four * ef * ef, jb = four * eb * eb, lp = v4_load(&w->l_prev[k]);
        ch_v4 open = v4_pick(ae >= closed, v4_load(&w->inside[k]), zero);
        ch_m4 is = open > zero;
        v4_store(&w->open[k], open);
        v4_store(&w->branch_area[k], ae);
        v4_store(&w->b_kf[k], jf + tenth * jb); /* four times the loss */
        v4_store(&w->b_kb[k], jb + tenth * jf);
        v4_store(&w->b_l[k], l);
        v4_store(&w->b_q[k], v4_pick(is, l * inv_t + r, one));
        /* closing (L up) keeps the momentum, opening (L down) keeps the flow: no energy is made */
        v4_store(&w->mom[k], v4_pick(is & (l < lp), l * v4_load(&w->u[k]), v4_load(&w->mom[k])));
        v4_store(&w->l_prev[k], v4_pick(is, l, lp));
    }
    for (int x = 0; x < w->n_extra; x++)
        if (!w->x_port[x])
            join(w, CH_EXTRA + x, w->x_a[x], w->x_b[x]);
    for (int i = 0; i < w->n_special; i++)
        for (int k = w->special[i], e = w->nbr_start[k]; e < w->nbr_start[k + 1]; e++) {
            int j = w->nbr_branch[e];
            if (j < CH_EXTRA || !w->x_port[j - CH_EXTRA])
                w->inv_l[j] = w->open[j] != 0 ? 1 / w->b_l[j] : 0;
        }
}

bool ch_net_neon = true;

static void step_geometry(ch_net *w)
{
    if (ch_net_neon)
        geometry(w, true);
    else
        geometry(w, false);
}

/* a port's inertance, resistance and losses: its area may change at every step (the glottis) */
static void step_port(ch_net *w, int x)
{
    const int j = CH_EXTRA + x, a = w->x_a[x], b = w->x_b[x];
    const ch_real half_rho = (ch_real)(0.5 * CH_RHO), len = w->port_len[x], s = w->port_slit[x];
    ch_real ap = w->port_area[x] + w->port_area_step[x];
    w->port_area[x] = w->branch_area[j] = ap = ap > 0 ? ap : 0;
    w->open[j] = ap >= (ch_real)w->closed_area;
    w->inv_l[j] = 0;
    if (w->open[j] == 0)
        return;
    ch_real ip = 1 / ap, l = (ch_real)CH_RHO * len * ip, r = w->port_r[x];
    if (w->port_half[x])
        l += half_rho * (w->half_l[a] + w->half_l[b]);
    if (s > 0)
        r += (ch_real)(12.0 * CH_MU) * len * s * s * ip * ip * ip;
    else
        r += (ch_real)(w->visc * 3.5449077018110318) * len * ch_sqrtr(ap) * ip * ip; /* 2 sqrt(pi) */
    ch_real xf = ip - w->inv_a[b], xb = ip - w->inv_a[a];
    ch_real kin = w->port_kin[x] * half_rho * ip * ip, kex = w->port_kex[x] * half_rho;
    w->b_kf[j] = 4 * (kin + (xf > 0 ? kex * xf * xf : 0));
    w->b_kb[j] = 4 * (kin + (xb > 0 ? kex * xb * xb : 0));
    if (l < w->l_prev[j])
        w->mom[j] = l * w->u[j];
    w->l_prev[j] = w->b_l[j] = l;
    w->b_q[j] = l * (ch_real)w->inv_t + r;
    if (w->is_junction[a] || w->is_junction[b])
        w->inv_l[j] = 1 / l;
}

/* 2) branches: (L/T)U' + RU' + k|U'|U' = dp + momentum/T, solved exactly */
CH_INLINE void branches(ch_net *w, const bool neon)
{
    const ch_v4 inv_t = v4_all(w->inv_t), zero = v4_all(0.0);
    for (int k = 0; k < w->n_nodes; k += 4) {
        ch_v4 c = v4_load(&w->p[k]) - v4_load(&w->p[k + 1]) + v4_load(&w->psrc[k]) + v4_load(&w->mom[k]) * inv_t, q = v4_load(&w->b_q[k]);
        ch_v4 loss = v4_abs(c) * v4_pick(c >= zero, v4_load(&w->b_kf[k]), v4_load(&w->b_kb[k]));
        ch_v4 u = (c + c) * v4_load(&w->open[k]) * v4_inv(q + v4_sqrt(q * q + loss, neon), neon);
        v4_store(&w->u[k], u);
        v4_store(&w->u_in[k + 1], u);
        v4_store(&w->mom[k], v4_load(&w->b_l[k]) * u);
    }
}

static void step_branches(ch_net *w)
{
    if (ch_net_neon)
        branches(w, true);
    else
        branches(w, false);
    for (int x = 0; x < w->n_extra; x++) {
        const int j = CH_EXTRA + x;
        if (w->x_port[x])
            step_port(w, x);
        if (w->open[j] == 0) {
            w->u[j] = w->mom[j] = 0;
            continue;
        }
        ch_real c = w->p[w->x_a[x]] - w->p[w->x_b[x]] + w->psrc[j] + w->mom[j] * (ch_real)w->inv_t, q = w->b_q[j];
        ch_real u = (c + c) / (q + ch_sqrtr(q * q + (c >= 0 ? w->b_kf[j] * c : -w->b_kb[j] * c)));
        w->u[j] = u;
        w->mom[j] = w->b_l[j] * u;
    }
}

/* a cell that is closed, or closed at its narrowest point */
static double step_sealed(ch_net *w, int k)
{
    int r = w->rad_of[k];
    if (r >= 0) { /* a sealed aperture relaxes to the atmosphere, and its radiated flow dies away smoothly */
        w->p[k] *= (ch_real)0.98;
        w->rad_ul[r] *= (ch_real)0.995;
        return w->rad_u[r] = w->rad_ul[r];
    }
    double sum = 0.0;
    int cnt = 0;
    for (int e = w->nbr_start[k]; e < w->nbr_start[k + 1]; e++) {
        int m = w->nbr[e];
        if (w->area[m] >= w->closed_area && w->amin[m] >= w->closed_area) {
            sum += m > k ? w->p[m] - w->gain[m] * w->flow_sum[m] : w->p[m]; /* the ones behind it before their step */
            cnt++;
        }
    }
    if (cnt)
        w->p[k] += (ch_real)(0.02 * (sum / cnt - w->p[k]));
    return 0.0;
}

/* an opening: Crank-Nicolson coupling of the node and its parallel R-L load; c: the node's compliance */
static double step_opening(ch_net *w, int k, double c)
{
    int r = w->rad_of[k];
    double a = ch_max(w->area[k], 1e-4), t = w->t, inv_t = w->inv_t;
    double lr = (8.0 * CH_RHO) / (3.0 * CH_PI * sqrt(CH_PI * a));
    double rr = (128.0 * CH_RHO * CH_C_SOUND) / (9.0 * CH_PI * CH_PI * a);
    double p_old = w->p[k], lp = w->rad_l_prev[r], ul0 = w->rad_ul[r];
    if (lp > 0.0 && lr > lp)
        ul0 *= lp / lr;
    w->rad_l_prev[r] = (ch_real)lr;
    double h = t / (2.0 * lr), g = 0.5 / rr;
    double p_new = (p_old * (c * inv_t - 0.5 * h - g) + w->flow_sum[k] - ul0) / (c * inv_t + 0.5 * h + g);
    double ul = ul0 + h * (p_old + p_new);
    w->p[k] = (ch_real)p_new;
    w->rad_ul[r] = (ch_real)ul;
    double u = 0.5 * (ul0 + ul) + g * (p_new + p_old);
    w->rad_u[r] = (ch_real)u;
    return u;
}

void ch_net_derive(ch_net *w)
{
    memset(w->area_step, 0, sizeof(w->area_step));
    memset(w->amin_step, 0, sizeof(w->amin_step));
    memset(w->dx_step, 0, sizeof(w->dx_step));
    memset(w->port_area_step, 0, sizeof(w->port_area_step));
    w->visc = sqrt((CH_RHO * CH_MU * w->viscous_omega) / 2.0) * w->viscous_scale;
    step_geometry(w);
    for (int x = 0; x < w->n_extra; x++)
        if (w->x_port[x])
            step_port(w, x);
}

double ch_net_step(ch_net *w)
{
    const int n = w->n_nodes;
    if (!w->settled) {
        if (w->geometry_in == 0) {
            step_geometry(w);
            w->geometry_in = w->coarse;
            w->quiet = false;
        }
        if (--w->geometry_in == 0)
            w->settled = w->still;
    } else if (!w->quiet) {
        memset(w->spill, 0, sizeof(w->spill));
        w->quiet = true;
    }
    memset(w->psrc, 0, sizeof(w->psrc));
    compute_noise(w);
    step_branches(w);

    /* 3) the air the moving walls displace (low-passed, or its steps would radiate as clicks), the yielding walls
     * and the nodes */
    const ch_v4 coef = v4_all(w->vol_lp_coef), t = v4_all(w->t);
    ch_v4 through = v4_all(0.0);
    for (int x = 0; x < w->n_extra; x++) { /* into the sum of the branch before and after */
        ch_real u = w->u[CH_EXTRA + x];
        w->x_in[w->x_a[x]] -= u;
        w->x_in[w->x_b[x]] += u;
    }
    for (int k = 0; k < n; k += 4) {
        ch_v4 s1 = v4_load(&w->vol_src1[k]), s2 = v4_load(&w->vol_src2[k]), p = v4_load(&w->p[k]);
        s1 += coef * (v4_load(&w->spill[k]) - s1);
        s2 += coef * (s1 - s2);
        ch_v4 y = v4_load(&w->wall_y[k]);
        ch_v4 v = (v4_load(&w->wall_a[k]) * v4_load(&w->wall_v[k]) + p - v4_load(&w->wall_k[k]) * y) *
                  v4_load(&w->wall_q[k]);
        ch_v4 uw = v4_load(&w->wall_f[k]) * v;
        ch_v4 sum = s2 + v4_load(&w->u_in[k]) - v4_load(&w->u[k]) + v4_load(&w->x_in[k]) - uw;
        through += uw * v4_load(&w->wall_rad[k]);
        v4_store(&w->vol_src1[k], s1);
        v4_store(&w->vol_src2[k], s2);
        v4_store(&w->wall_v[k], v);
        v4_store(&w->wall_y[k], y + t * v);
        v4_store(&w->flow_sum[k], sum);
        v4_store(&w->p[k], p + v4_load(&w->gain[k]) * sum);
    }
    double rad = v4_sum(through);
    for (int x = 0; x < w->n_extra; x++)
        w->x_in[w->x_a[x]] = w->x_in[w->x_b[x]] = 0;
    for (int i = 0; i < w->n_special; i++) {
        int k = w->special[i];
        if (w->amin[k] < w->closed_area) {
            rad += step_sealed(w, k);
            continue;
        }
        double c = w->vol[k] / CH_RHO_C2;
        if (w->is_junction[k]) { /* the local breathing mode must satisfy (T w)^2 <= 2.4 */
            double sum = 0.0;
            for (int e = w->nbr_start[k]; e < w->nbr_start[k + 1]; e++)
                sum += w->inv_l[w->nbr_branch[e]];
            c = ch_max(c, (w->t * w->t * sum) / 2.4);
        }
        if (w->rad_of[k] < 0)
            w->p[k] += (ch_real)((w->t / c) * w->flow_sum[k]);
        else
            rad += step_opening(w, k, c);
    }
    double out = (rad - w->rad_prev_total) * w->inv_t;
    w->rad_prev_total = rad;
    return out;
}
