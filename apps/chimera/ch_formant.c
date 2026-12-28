/* CHIMERA for CardputerOS: what a posture sounds like: the vocal tract's transfer function and its formants, by
 * solving the airway network per frequency as a tree of admittances.
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt). */
#include "ch_voice.h"

typedef struct {
    float r, i;
} cpx;

static inline cpx mul(cpx a, cpx b)
{
    return (cpx){a.r * b.r - a.i * b.i, a.r * b.i + a.i * b.r};
}
static inline cpx quot(cpx a, cpx b)
{
    float d = 1.0f / (b.r * b.r + b.i * b.i);
    return (cpx){(a.r * b.r + a.i * b.i) * d, (a.i * b.r - a.r * b.i) * d};
}

void ch_transfer(ch_airway *w, float f0, float df, int n, float *db)
{
    ch_net *net = &w->net;
    int16_t order[CH_MAX_NODES], parent[CH_MAX_NODES], branch[CH_MAX_NODES];
    float c[CH_MAX_NODES], l[CH_MAX_NODES], r[CH_MAX_NODES], wm[CH_MAX_NODES], wr[CH_MAX_NODES];
    float rl[CH_MAX_NODES], rg[CH_MAX_NODES];
    int count = 0;
    ch_net_derive(net);
    memset(parent, -1, sizeof(parent));
    /* the tree above the folds: from them the flow comes, whatever the pressure */
    order[count++] = (int16_t)w->pharynx.first;
    parent[w->pharynx.first] = (int16_t)w->pharynx.first;
    for (int q = 0; q < count; q++) {
        int k = order[q];
        c[k] = (float)(net->vol[k] / CH_RHO_C2);
        wm[k] = wr[k] = rl[k] = rg[k] = 0.0f;
        if (net->wall_q[k] > 0 && net->wall_f[k] > 0) {
            double sum = 1.0 / net->wall_q[k], diff = net->wall_a[k];
            wm[k] = (float)(0.5 * (sum + diff) * net->t);
            wr[k] = (float)(sum - diff);
        }
        if (net->rad_of[k] >= 0) {
            double a = ch_max(net->area[k], 1e-4);
            rl[k] = (float)((3.0 * CH_PI * sqrt(CH_PI * a)) / (8.0 * CH_RHO));
            rg[k] = (float)((9.0 * CH_PI * CH_PI * a) / (128.0 * CH_RHO * CH_C_SOUND));
        }
        for (int e = net->nbr_start[k]; e < net->nbr_start[k + 1]; e++) {
            int j = net->nbr_branch[e], m = net->nbr[e];
            if (j == w->glottis_port || net->open[j] == 0 || parent[m] >= 0)
                continue;
            parent[m] = (int16_t)k;
            branch[m] = (int16_t)j;
            l[m] = (float)net->b_l[j];
            r[m] = (float)(net->b_q[j] - net->b_l[j] * net->inv_t);
            order[count++] = (int16_t)m;
        }
    }
    (void)branch;
    for (int f = 0; f < n; f++) {
        cpx y[CH_MAX_NODES], e[CH_MAX_NODES], p[CH_MAX_NODES], wall[CH_MAX_NODES], u = {0, 0};
        float om = (float)CH_TAU * (f0 + (float)f * df), io = 1.0f / om;
        for (int q = 0; q < count; q++) {
            int k = order[q];
            y[k] = (cpx){rg[k], om * c[k] - rl[k] * io};
            wall[k] = (cpx){0, 0};
            if (wm[k] > 0.0f) {
                wall[k] = quot((cpx){(float)net->wall_f[k], 0}, (cpx){wr[k], om * wm[k] - (float)net->wall_k[k] * io});
                y[k].r += wall[k].r;
                y[k].i += wall[k].i;
            }
        }
        for (int q = count - 1; q > 0; q--) { /* Y / (1 + Z Y), from the leaves to the root */
            int k = order[q], m = parent[k];
            cpx d = mul((cpx){r[k], om * l[k]}, y[k]);
            d.r += 1.0f;
            e[k] = quot(y[k], d);
            y[m].r += e[k].r;
            y[m].i += e[k].i;
        }
        for (int q = 0; q < count; q++) {
            int k = order[q];
            if (!q) {
                p[k] = quot((cpx){1, 0}, y[k]);
            } else {
                cpx i = mul(p[parent[k]], e[k]), z = mul((cpx){r[k], om * l[k]}, i);
                p[k] = (cpx){p[parent[k]].r - z.r, p[parent[k]].i - z.i};
            }
            cpx g = {rg[k] + (float)net->wall_rad[k] * wall[k].r, -rl[k] * io + (float)net->wall_rad[k] * wall[k].i};
            g = mul(p[k], g);
            u.r += g.r;
            u.i += g.i;
        }
        db[f] = 10.0f * log10f((u.r * u.r + u.i * u.i) * om * om + 1e-30f);
    }
}

int ch_peaks(const float *db, float f0, float df, int n, float *hz, int max)
{
    int found = 0;
    for (int i = 1; i + 1 < n && found < max; i++) {
        if (!(db[i] > db[i - 1] && db[i] >= db[i + 1]) || f0 + (float)i * df < 150.0f)
            continue;
        float den = db[i - 1] - 2.0f * db[i] + db[i + 1];
        hz[found++] = f0 + df * ((float)i + (den < 0.0f ? 0.5f * (db[i - 1] - db[i + 1]) / den : 0.0f));
    }
    return found;
}
