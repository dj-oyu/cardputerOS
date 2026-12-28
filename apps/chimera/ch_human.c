/* CHIMERA for CardputerOS: the human vocal tract's geometry (see ch_human.h).
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt). */
#include "ch_human.h"

const ch_body ch_bodies[CH_N_BODY] = {
    {"Male", 1.0, 1.0, 2.25, 4.6, 1.0, 0.0, 110.0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {"Female", 0.9, 0.88, 2.2, 4.4, 0.67, 0.13, 205.0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {"Child", 0.74, 0.8, 2.15, 4.0, 0.35, 0.13, 260.0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
};

const double ch_neutral[CH_N_ARTIC] = {0.6, 2.9, 6.85, 6.45, 7.3, 0, 0, 0.7, 0.2, 0.5, 0, -0.15, 0, 0, 0, 0, 0};

#define DEG (CH_PI / 180.0)
#define LAB_HANDOVER 0.5    /* labiodental value where the lips' own contact has handed over to the incisors */
#define LAB_GAP 0.3         /* how fast the lip gap opens over that handover (cm) */
#define LAB_FRONT_OPENS 0.7 /* from here the space in front of the tucked lower lip opens */
#define LAB_FRONT_RAMP 0.1
#define ARC_POINTS 32
#define MAX_CROSS 64
#define N_PHAR 12
#define N_FAN 30
#define N_FRONT 6

/* ---- geometry helpers */
static inline ch_v2 v(double x, double y)
{
    return (ch_v2){x, y};
}
static inline ch_v2 add(ch_v2 a, ch_v2 b)
{
    return v(a.x + b.x, a.y + b.y);
}
static inline ch_v2 sub(ch_v2 a, ch_v2 b)
{
    return v(a.x - b.x, a.y - b.y);
}
static inline ch_v2 mul(ch_v2 a, double s)
{
    return v(a.x * s, a.y * s);
}
static inline ch_v2 mix(ch_v2 a, ch_v2 b, double t)
{
    return v(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
}
static inline double dist(ch_v2 a, ch_v2 b)
{
    double x = a.x - b.x, y = a.y - b.y;
    return sqrt(x * x + y * y);
}
static inline double dist2(ch_v2 a, ch_v2 b)
{
    return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y);
}
static inline ch_v2 polar(ch_v2 c, double r, double ang)
{
    return v(c.x + r * cos(ang), c.y + r * sin(ang));
}
static void push(ch_line *l, ch_v2 p)
{
    if (l->n < CH_POINTS)
        l->p[l->n++] = p;
}
static void append(ch_line *l, const ch_v2 *p, int n, int from)
{
    for (int i = from; i < n; i++)
        push(l, p[i]);
}
static void append_line(ch_line *l, const ch_line *o, int from)
{
    append(l, o->p, o->n, from);
}

static void bezier3(ch_v2 p0, ch_v2 p1, ch_v2 p2, ch_v2 p3, int count, ch_line *out)
{
    out->n = 0;
    for (int i = 0; i < count; i++) {
        double t = i / (count - 1.0), u = 1.0 - t;
        double a = u * u * u, b = 3.0 * u * u * t, c = 3.0 * u * t * t, d = t * t * t;
        push(out, v(a * p0.x + b * p1.x + c * p2.x + d * p3.x, a * p0.y + b * p1.y + c * p2.y + d * p3.y));
    }
}

static void bezier2(ch_v2 p0, ch_v2 p1, ch_v2 p2, int count, ch_line *out)
{
    out->n = 0;
    for (int i = 0; i < count; i++) {
        double t = i / (count - 1.0), u = 1.0 - t;
        double a = u * u, b = 2.0 * u * t, c = t * t;
        push(out, v(a * p0.x + b * p1.x + c * p2.x, a * p0.y + b * p1.y + c * p2.y));
    }
}

static double cr1(double p0, double p1, double p2, double p3, double t)
{
    double t2 = t * t, t3 = t2 * t;
    return 0.5 * (2.0 * p1 + (-p0 + p2) * t + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 +
                  (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3);
}

static void catmull_rom(const ch_v2 *p, int n, int per, ch_line *out)
{
    out->n = 0;
    for (int i = 0; i < n - 1; i++) {
        ch_v2 a = p[i ? i - 1 : 0], b = p[i], c = p[i + 1], d = p[i + 2 < n ? i + 2 : n - 1];
        for (int k = 0; k < per; k++) {
            double t = (double)k / per;
            push(out, v(cr1(a.x, b.x, c.x, d.x, t), cr1(a.y, b.y, c.y, d.y, t)));
        }
    }
    push(out, p[n - 1]);
}

/* Crossings of the ray o + t d (t_min <= t <= t_max) with a polyline. exits (or NULL) says for each whether the ray
 * leaves the tissue on the line's right for the air. A point on the ray counts as its positive side, so passing
 * through a vertex crosses once. */
static int ray_line(ch_v2 o, ch_v2 d, const ch_line *l, double t_min, double t_max, double *ts, bool *exits)
{
    int n = 0;
    if (l->n < 2)
        return 0;
    bool sa = d.x * (l->p[0].y - o.y) - d.y * (l->p[0].x - o.x) >= 0.0;
    for (int i = 0; i + 1 < l->n; i++) {
        ch_v2 a = l->p[i], b = l->p[i + 1];
        bool sb = d.x * (b.y - o.y) - d.y * (b.x - o.x) >= 0.0;
        bool cross = sa != sb;
        sa = sb;
        if (!cross)
            continue;
        double ex = b.x - a.x, ey = b.y - a.y, den = d.x * ey - d.y * ex;
        if (fabs(den) < 1e-15)
            continue;
        double t = ((a.x - o.x) * ey - (a.y - o.y) * ex) / den;
        if (t >= t_min && t <= t_max && n < MAX_CROSS) {
            if (exits)
                exits[n] = den < 0.0;
            ts[n++] = t;
        }
    }
    return n;
}

typedef struct {
    double s, dist, sgn; /* arc position, distance, distance signed by side (negative: in the wall) */
    int seg;
} proj;

/* The squared distance from p to the segment from a to b, if it is below best; else best. at: where on it, 0..1. Divides only
 * for a segment that is nearer. */
static inline double nearer(ch_v2 a, ch_v2 b, ch_v2 p, double best, double *at)
{
    double ex = b.x - a.x, ey = b.y - a.y, l2 = ex * ex + ey * ey, px = p.x - a.x, py = p.y - a.y;
    double dot = px * ex + py * ey, d2;
    if (l2 < 1e-12 || dot <= 0.0) {
        *at = 0.0;
        d2 = px * px + py * py;
    } else if (dot >= l2) {
        *at = 1.0;
        px = p.x - b.x;
        py = p.y - b.y;
        d2 = px * px + py * py;
    } else {
        double off = ex * py - ey * px;
        if (off * off >= best * l2)
            return best;
        *at = dot / l2;
        d2 = off * off / l2;
    }
    return d2 < best ? d2 : best;
}

static proj project_on(const ch_line *l, const double *cum, ch_v2 p)
{
    proj r = {0.0, INFINITY, INFINITY, 0};
    double best = INFINITY, on = 0.0;
    for (int i = 0; i + 1 < l->n; i++) {
        double at, d2 = nearer(l->p[i], l->p[i + 1], p, best, &at);
        if (d2 < best && dist2(l->p[i], l->p[i + 1]) >= 1e-12) {
            best = d2;
            on = at;
            r.seg = i;
        }
    }
    ch_v2 a = l->p[r.seg], b = l->p[r.seg + 1];
    r.s = cum[r.seg] + on * dist(a, b);
    r.dist = sqrt(best);
    r.sgn = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x) < 0.0 ? r.dist : -r.dist;
    return r;
}

static ch_v2 point_along(const ch_line *l, const double *cum, double s)
{
    int i = 0;
    while (i + 2 < l->n && cum[i + 1] < s)
        i++;
    double len = cum[i + 1] - cum[i];
    return mix(l->p[i], l->p[i + 1], len > 1e-9 ? ch_clamp((s - cum[i]) / len, 0.0, 1.0) : 0.0);
}

/* distance to a closed polygon's edge, negative inside */
static double signed_gap(const ch_line *l, ch_v2 p)
{
    double best = INFINITY;
    bool inside = false;
    for (int i = 0; i + 1 < l->n; i++) {
        ch_v2 a = l->p[i], b = l->p[i + 1];
        double at;
        best = nearer(a, b, p, best, &at);
        if ((a.y > p.y) != (b.y > p.y) && p.x < a.x + ((p.y - a.y) * (b.x - a.x)) / (b.y - a.y))
            inside = !inside;
    }
    double d = sqrt(best);
    return inside ? -d : d;
}

static double closest_approach(const ch_line *roof, const double *cum, const ch_line *pts, ch_v2 *normal)
{
    double d = INFINITY;
    int seg = 0;
    for (int i = 0; i < pts->n; i++) {
        proj r = project_on(roof, cum, pts->p[i]);
        if (r.sgn < d) {
            d = r.sgn;
            seg = r.seg;
        }
    }
    ch_v2 e = sub(roof->p[seg + 1], roof->p[seg]);
    double l = sqrt(e.x * e.x + e.y * e.y);
    if (!(l > 0.0))
        l = 1.0;
    *normal = v(e.y / l, -e.x / l);
    return d;
}

/* ---- the tract */

/* The oral region is compressed by 0.86 so that the template gives a neutral tract of about 17.5 cm; the pharynx is
 * shortened by the body's factor. */
ch_v2 ch_tract_p(const ch_tract *t, double x, double y)
{
    double xx = x > 0.5 ? 0.5 + (x - 0.5) * 0.86 : x, yy = y < 7.0 ? 7.0 - (7.0 - y) * t->body.pharynx : y;
    return v(xx * t->k, yy * t->k);
}

ch_v2 ch_tract_unp(const ch_tract *t, double x, double y)
{
    double xx = x / t->k, yy = y / t->k;
    return v(xx > 0.5 ? 0.5 + (xx - 0.5) / 0.86 : xx, yy < 7.0 ? 7.0 - (7.0 - yy) / t->body.pharynx : yy);
}

static void spline(const ch_tract *t, const double (*pts)[2], int n, int per, ch_line *out)
{
    ch_v2 p[16];
    for (int i = 0; i < n; i++)
        p[i] = ch_tract_p(t, pts[i][0], pts[i][1]);
    catmull_rom(p, n, per, out);
}

void ch_tract_init(ch_tract *t, const ch_body *body)
{
    static const double phar[][2] = {{-1.0, -1.5}, {-1.1, 1.5},   {-1.2, 3.6},   {-1.3, 5.6}, {-1.38, 7.5},
                                     {-1.33, 8.9}, {-1.05, 10.1}, {-0.45, 10.9}, {0.4, 11.3}};
    static const double pal[][2] = {{1.0, 9.6},   {1.8, 9.92},  {2.7, 10.18}, {3.6, 10.3}, {4.4, 10.25}, {5.1, 10.05},
                                    {5.7, 9.72}, {6.15, 9.36}, {6.5, 9.05},  {6.78, 8.7}, {6.98, 8.3},  {7.12, 7.95}};
    static const double nas[][2] = {{1.0, 9.75}, {2.5, 10.8}, {5.0, 11.2}, {7.3, 10.6}, {8.0, 10.1}};
    memset(t, 0, sizeof(*t));
    t->body = *body;
    t->k = body->scale;
    t->contact_tip = t->contact_body = 1.0;
    t->contact_tip_n = t->contact_body_n = v(0.0, -1.0);
    spline(t, phar, CH_COUNT(phar), 4, &t->phar_wall);
    spline(t, pal, CH_COUNT(pal), 3, &t->palate);
    spline(t, nas, CH_COUNT(nas), 4, &t->nasal);
    t->pns = ch_tract_p(t, 1.0, 9.75);
    t->condyle = ch_tract_p(t, -2.5, 10.5);
    t->polar_c = ch_tract_p(t, 2.6, 6.95);
    t->polar_c2 = ch_tract_p(t, 5.0, 6.85);
}

ch_v2 ch_rest_tip(double jaw, double tb_x, double tb_y)
{
    double ang = -jaw / 9.84, dx = 6.45 + 2.5, dy = 7.35 - 10.5, c = cos(ang), s = sin(ang);
    return v(-2.5 + dx * c - dy * s + 0.3 * (tb_x - ch_neutral[CH_TBX]),
             10.5 + dx * s + dy * c + 0.35 * (tb_y - ch_neutral[CH_TBY]));
}

/* Where a fan ray leaves the tongue. It starts inside: the gap begins at the first way out (or, when the tongue has
 * moved off the origin, at the surface behind), and tissue the ray passes on its way to the roof is taken out. */
static double fan_inner(ch_v2 o, ch_v2 dir, const ch_line *inner, double t_out, double k)
{
    double ts[MAX_CROSS];
    bool ex[MAX_CROSS];
    int n = ray_line(o, dir, inner, 0.0, t_out + 1.5 * k, ts, ex), i = 0;
    for (int a = 1; a < n; a++) {
        double t = ts[a];
        bool e = ex[a];
        int b = a - 1;
        for (; b >= 0 && ts[b] > t; b--) {
            ts[b + 1] = ts[b];
            ex[b + 1] = ex[b];
        }
        ts[b + 1] = t;
        ex[b + 1] = e;
    }
    double t_in, tissue = 0.0;
    if (n > 0 && ex[0]) {
        t_in = ts[0];
        i = 1;
    } else {
        double back[MAX_CROSS], tb = 2.5 * k;
        int nb = ray_line(o, v(-dir.x, -dir.y), inner, 0.0, tb, back, NULL);
        for (int q = 0; q < nb; q++)
            tb = ch_min(tb, back[q]);
        t_in = -tb;
    }
    while (i < n && ts[i] < t_out) {
        if (ex[i]) {
            i++; /* a surface without its entry */
            continue;
        }
        tissue += ch_min(i + 1 < n ? ts[i + 1] : t_out + 1.5 * k, t_out) - ts[i];
        i += 2;
    }
    return t_in + tissue;
}

static bool measure(ch_v2 o, ch_v2 dir, double max_len, bool fan, const ch_line *outer, const ch_line *inner, double k,
                    ch_grid *g)
{
    double ts[MAX_CROSS], t_out = INFINITY, t_in;
    int n = ray_line(o, dir, outer, 0.0, max_len, ts, NULL);
    if (!n)
        return false;
    for (int i = 0; i < n; i++)
        t_out = ch_min(t_out, ts[i]);
    if (fan) {
        t_in = fan_inner(o, dir, inner, t_out, k);
    } else {
        n = ray_line(o, dir, inner, 0.0, t_out + 1.5 * k, ts, NULL);
        t_in = n ? 0.0 : ch_max(0.0, t_out - 3.5 * k);
        for (int i = 0; i < n; i++)
            if (ts[i] < t_out + 1.5 * k)
                t_in = ch_max(t_in, ts[i]);
    }
    g->d = ch_max(0.0, t_out - t_in);
    g->inner = add(o, mul(dir, ch_min(t_in, t_out)));
    g->outer = add(o, mul(dir, t_out));
    g->mid = mix(g->inner, g->outer, 0.5);
    g->area = g->s = 0.0;
    return true;
}

static ch_v2 dip(ch_v2 p, double x0, double x1, double depth)
{
    double u = (p.x - x0) / ch_max(1e-6, x1 - x0);
    if (u <= 0.0 || u >= 1.0)
        return p;
    double w = sin(CH_PI * pow(u, 0.8));
    return v(p.x, p.y - depth * w * w);
}

void ch_tract_compute(ch_tract *t, const double a[CH_N_ARTIC], ch_frame *f)
{
    const double k = t->k, lar = a[CH_LARYNX] * k;
#define P(x, y) ch_tract_p(t, x, y)
    ch_v2 glottis = add(P(0.0, 0.0), v(0.0, lar));

    /* ---- jaw: rotation about the condyle */
    double phi = -ch_clamp(a[CH_JAW], -0.2, 3.0) * k / dist(t->condyle, P(6.95, 7.75));
    double jc = cos(phi), js = sin(phi);
    const double jaw_pts[][2] = {{5.7, 6.15}, {6.2, 6.25},  {6.45, 6.55}, {6.72, 7.15}, {6.95, 7.75}, {7.12, 7.45},
                                 {8.1, 6.3},  {7.6, 5.6},   {7.25, 6.75}, {7.4, 5.4},   {6.4, 4.6},   {3.5, 4.4},
                                 {1.2, 5.2},  {-0.6, 7.4}, {-1.9, 9.6}};
    ch_v2 J[CH_COUNT(jaw_pts)];
    for (int i = 0; i < CH_COUNT(jaw_pts); i++) {
        ch_v2 d = sub(P(jaw_pts[i][0], jaw_pts[i][1]), t->condyle);
        J[i] = v(t->condyle.x + d.x * jc - d.y * js, t->condyle.y + d.x * js + d.y * jc);
    }

    /* ---- velum: a flap from the palate's back edge, its angle from the port's area */
    ch_line *oral = &t->s_vel_oral, *nasal = &t->s_vel_nasal;
    double v_open = ch_clamp(a[CH_VELUM] / 1.2, 0.0, 1.0), v_ang = (194.0 + 46.0 * v_open) * DEG;
    ch_v2 nrm = v(-sin(v_ang), cos(v_ang));
    oral->n = nasal->n = 0;
    for (int i = 0; i <= 10; i++) {
        double s = i / 10.0, sag = sin(s * CH_PI) * k * (0.3 * v_open - 0.12), th = (0.48 - 0.2 * s) * k;
        ch_v2 c = add(polar(t->pns, 2.8 * k * s, v_ang), v(0.0, -sag)), q = add(c, mul(nrm, th));
        double u = i / 10.0 / 0.35;
        if (u < 1.0) /* its oral side runs into the hard palate's */
            q = mix(q, t->palate.p[0], (1.0 - u) * (1.0 - u));
        push(oral, q);
        push(nasal, sub(c, mul(nrm, th)));
    }

    /* ---- outer wall: pharynx up to just below the uvula, velum, palate, incisors, upper lip */
    ch_line *outer = &f->outer, *inner = &f->inner;
    outer->n = 0;
    double uv_y = oral->p[oral->n - 1].y - 0.3 * k;
    for (int i = 0; i < t->phar_wall.n; i++) {
        ch_v2 p = t->phar_wall.p[i];
        if (p.y < uv_y) {
            push(outer, p);
            continue;
        }
        if (i > 0) { /* end exactly at that height */
            ch_v2 b = t->phar_wall.p[i - 1];
            push(outer, mix(b, p, ch_clamp((uv_y - b.y) / ch_max(1e-9, p.y - b.y), 0.0, 1.0)));
        }
        break;
    }
    int roof_start = outer->n;
    for (int i = oral->n - 1; i >= 0; i--)
        push(outer, oral->p[i]);
    append_line(outer, &t->palate, 1);
    int roof_end = outer->n;

    ch_v2 incisor = t->palate.p[t->palate.n - 1];
    double prot = ch_clamp(a[CH_LIP_PROT], -0.2, 1.6) * k, spread = ch_clamp(a[CH_LIP_WIDTH], 0.0, 1.0);
    double y_mid = (7.85 - 0.3 * a[CH_JAW]) * k, lab = ch_clamp(a[CH_LABIODENTAL], 0.0, 1.0), ap = a[CH_LIP_AP] * k;
    double front_x = P(8.15 + 0.12 * (1.0 - spread), 0.0).x + prot * 0.95;
    ch_v2 ul_edge = v(front_x - 0.15 * k, y_mid + ap * 0.35 + lab * 0.35 * k);
    ch_v2 ll_edge = v(front_x - 0.25 * k, y_mid - ap * 0.65);
    if (lab > 0.0) { /* the lower lip tucks under the upper incisors for /f v/ */
        ll_edge = mix(ll_edge, v(incisor.x + 0.05 * k, incisor.y - ch_max(ap, -0.1)), lab);
        ul_edge = mix(ul_edge, v(incisor.x + 0.55 * k, incisor.y + 0.45 * k), lab * 0.7);
    }
    ch_v2 ul_base = P(7.32, 8.35);
    bezier3(ul_base, add(ul_base, v(0.3 * k + prot * 0.4, 0.05 * k)), add(ul_edge, v(-0.35 * k, 0.12 * k)), ul_edge, 7,
            &f->upper_lip);
    append_line(outer, &f->upper_lip, 0);

    /* ---- tongue */
    double r = t->body.tongue_radius * k, th_b = 200.0 * DEG;
    ch_v2 b = P(a[CH_TBX], a[CH_TBY]), b0 = P(ch_neutral[CH_TBX], ch_neutral[CH_TBY]);
    ch_v2 vallecula =
        add(P(0.75, 3.3), v(0.45 * (b.x - b0.x) + a[CH_ROOT] * k, 0.3 * (b.y - b0.y) + 0.55 * lar));
    ch_v2 epi_base = add(P(0.3, 2.4), v(0.0, lar));
    ch_v2 epi_tip = add(P(0.0, 4.5), v(0.35 * (vallecula.x - 0.75 * k), lar * 0.8 + 0.15 * (b.y - b0.y)));
    ch_v2 p_b = polar(b, r, th_b), tan_b = v(sin(th_b), -cos(th_b));
    double h_r = dist(vallecula, p_b) / 3.0;
    ch_line *root = &t->s_root, *arc = &t->s_arc, *blade = &t->s_blade, *under = &t->s_under;
    bezier3(vallecula, add(vallecula, v(0.08 * k, h_r)), sub(p_b, mul(tan_b, h_r)), p_b, 9, root);
    ch_v2 tip = P(a[CH_TTX], a[CH_TTY]);
    double d_t = dist(tip, b);
    if (d_t < r * 1.05) { /* the tip stays outside the body's circle */
        ch_v2 d = sub(tip, b);
        tip = d_t > 0.0 ? add(b, mul(d, r * 1.05 / d_t)) : b;
        d_t = dist(tip, b);
    }
    double th_f = atan2(tip.y - b.y, tip.x - b.x) + (d_t > r * 1.0001 ? acos(r / d_t) : 0.0);
    while (th_f > th_b)
        th_f -= 2.0 * CH_PI;
    while (th_f < th_b - 2.0 * CH_PI)
        th_f += 2.0 * CH_PI;
    arc->n = 0;
    for (int i = 0; i < ARC_POINTS; i++)
        push(arc, polar(b, r, th_b + (th_f - th_b) * i / (ARC_POINTS - 1.0)));
    ch_v2 p_f = arc->p[arc->n - 1], tan_f = v(sin(th_f), -cos(th_f));
    double curl = ch_clamp(a[CH_CURL], 0.0, 1.0);
    ch_v2 ctrl = add(add(p_f, mul(tan_f, dist(p_f, tip) * 0.5)), v(0.0, (0.18 + 0.5 * curl) * k));
    bezier2(p_f, ctrl, tip, 7, blade);
    if (a[CH_DORSUM] > 0.0) { /* clicks: the tongue hollows between its back and tip contacts */
        for (int i = 0; i < arc->n; i++)
            arc->p[i] = dip(arc->p[i], b.x, tip.x, a[CH_DORSUM] * 0.9 * k);
        for (int i = 1; i < blade->n - 1; i++)
            blade->p[i] = dip(blade->p[i], b.x, tip.x, a[CH_DORSUM] * 0.9 * k);
    }
    bezier2(tip, add(tip, v(-0.3 * k - curl * 0.4 * k, -0.6 * k)), J[0], 6, under);
    bezier3(J[5], add(J[5], v(0.25 * k + prot * 0.3, -0.05 * k)), add(ll_edge, v(-0.3 * k, -0.12 * k)), ll_edge, 7,
            &f->lower_lip);

    /* ---- inner wall: the epiglottis, then the tongue from where it rises above the epiglottis' tip */
    inner->n = 0;
    push(inner, epi_base);
    push(inner, epi_tip);
    f->tongue.n = 0; /* root + arc, then the rest: the tongue's outline */
    append_line(&f->tongue, root, 0);
    append_line(&f->tongue, arc, 1);
    double y_root = epi_tip.y + 0.05 * k;
    int start = 0;
    while (start < f->tongue.n && f->tongue.p[start].y <= y_root)
        start++;
    if (start == f->tongue.n) {
        start--;
    } else if (start > 0) {
        ch_v2 p = f->tongue.p[start - 1], q = f->tongue.p[start];
        push(inner, mix(p, q, ch_clamp((y_root - p.y) / ch_max(1e-9, q.y - p.y), 0.0, 1.0)));
    }
    append(inner, f->tongue.p, f->tongue.n, start < root->n ? start : start + 1);
    append_line(inner, blade, 1);
    append_line(inner, under, 1);
    append(inner, J, 3, 1); /* floor of the mouth */
    append(inner, J, 6, 3); /* lower incisors */
    append_line(inner, &f->lower_lip, 0);
    append_line(&f->tongue, blade, 1);
    append_line(&f->tongue, under, 1);
    append(&f->tongue, J, 3, 1);

    /* ---- grid */
    ch_grid *grid = f->grid;
    int n = 0, split = -1;
    double y_epi_top = glottis.y + 2.4 * k * t->body.pharynx;
    for (int i = 0; i < N_PHAR; i++) { /* the pharynx: horizontals, looking back */
        double y = ch_lerp(y_epi_top + 0.12 * k, t->polar_c.y, i / (double)N_PHAR);
        grid[n].region = 1;
        n += measure(v(4.6 * k, y), v(-1.0, 0.0), 9.0 * k, false, outer, inner, k, &grid[n]);
    }
    for (int i = 0; i <= N_FAN; i++) { /* the mouth: a fan whose centre glides forward */
        double u = i / (double)N_FAN, deg = ch_lerp(180.0, 36.0, u), ang = deg * DEG;
        double w = u < 0.45 ? 0.0 : (u - 0.45) / 0.55;
        ch_v2 c = mix(t->polar_c, t->polar_c2, w * w * (3.0 - 2.0 * w));
        if (!measure(c, v(cos(ang), sin(ang)), 8.0 * k, true, outer, inner, k, &grid[n]))
            continue;
        if (split < 0 && deg <= 150.0 + 1e-9)
            split = n;
        grid[n++].region = split < 0 ? 1 : 2; /* behind the velum it is still the wide oropharynx */
    }
    int teeth = n;
    double x_start = incisor.x + 0.03 * k;
    double x_end = ch_max(x_start + 0.3 * k, ch_min(ul_edge.x, ll_edge.x) - 0.04 * k);
    for (int i = 0; i < N_FRONT; i++) { /* teeth to lips: verticals */
        double x = ch_lerp(x_start, x_end, i / (N_FRONT - 1.0));
        ch_grid *g = &grid[n];
        if (!measure(v(x, 4.0 * k), v(0.0, 1.0), 8.0 * k, false, outer, inner, k, g))
            continue;
        if (x > ll_edge.x) { /* in front of the tucked lower lip: its outer face, opening as the tuck completes */
            double face = ch_min(ll_edge.y - (x - ll_edge.x) * 4.0 / 3.0, g->outer.y);
            double open = ch_smoothstep(LAB_FRONT_OPENS, 1.0, lab) * ch_smoothstep(0.0, LAB_FRONT_RAMP * k, x - ll_edge.x);
            g->inner = v(x, ch_lerp(face, g->outer.y - 3.5 * k, open));
            g->d = g->outer.y - g->inner.y;
            g->mid = mix(g->inner, g->outer, 0.5);
        }
        g->region = 3;
        n++;
    }

    /* ---- soft contact: near the roof the gap is the distance to the tongue's own surface */
    ch_line *roof = &t->s_roof, *out = &t->s_out, *tips = &t->s_tips;
    double *cum = t->cum;
    roof->n = tips->n = out->n = 0;
    append(roof, outer->p, roof_end, roof_start);
    cum[0] = 0.0;
    for (int i = 1; i < roof->n; i++)
        cum[i] = cum[i - 1] + dist(roof->p[i], roof->p[i - 1]);
    append_line(tips, blade, 2);
    append(tips, under->p, 3, 1);
    t->contact_tip = closest_approach(roof, cum, tips, &t->contact_tip_n);
    t->contact_body = closest_approach(roof, cum, arc, &t->contact_body_n);
    append_line(out, &f->tongue, 0);
    push(out, root->p[0]);
    /* each ray takes the narrowest gap along +-1 mm of roof, +-2 mm while the tongue is pressed in */
    double press = 1.0 - ch_smoothstep(-0.06 * k, 0.0, ch_min(t->contact_tip, t->contact_body));
    double half = 0.1 * k * (1.0 + press), roof_len = cum[roof->n - 1];
    for (int i = 0; i < n; i++) {
        ch_grid *g = &grid[i];
        proj pr = project_on(roof, cum, g->outer);
        double on_roof = 1.0 - ch_smoothstep(0.15 * k, 0.25 * k, pr.dist);
        if (on_roof <= 0.0)
            continue;
        double dc = signed_gap(out, g->outer);
        if (dc - half - pr.dist <= 0.6 * k)
            for (int q = -2; q <= 2; q++)
                if (q)
                    dc = ch_min(dc, signed_gap(out, point_along(roof, cum, ch_clamp(pr.s + 0.5 * q * half, 0.0,
                                                                                   roof_len))));
        double w = (1.0 - ch_smoothstep(0.15 * k, 0.6 * k, dc)) * on_roof;
        double cap = (1.0 - ch_smoothstep(0.45 * k, 0.6 * k, dc)) * on_roof;
        if (w <= 0.0 && cap <= 0.0)
            continue;
        double dp = ch_max(0.0, dc), dm = g->d + (ch_min(g->d, dp) - g->d) * cap;
        g->d = dm + (dp - dm) * w;
    }

    /* lip contact: compressed lips seal over a length that grows with the compression */
    double edge_x = ch_min(ul_edge.x, ll_edge.x), lab_open = ch_smoothstep(0.0, LAB_HANDOVER, lab);
    double ap_eff = lab_open >= 1.0 ? INFINITY : ap + LAB_GAP * k * lab_open / (1.0 - lab_open);
    for (int i = 0; i < n; i++) {
        ch_grid *g = &grid[i];
        if (g->region != 3 || g->mid.x < incisor.x)
            continue;
        double dx = ch_max(0.0, edge_x - g->mid.x);
        g->d = ch_min(g->d, ch_max(0.0, ap_eff + (dx * dx) / (2.0 * 0.6 * k)));
    }

    /* ---- areas */
    double lip_w = (1.1 + (t->body.lip_width - 1.1) * spread) * k;
    for (int i = 0; i < n; i++) {
        ch_grid *g = &grid[i];
        double d14 = pow(g->d, 1.4);
        if (g->region == 1) {
            g->area = 2.0 * d14;
        } else if (g->region == 2) { /* ahead of a raised tip the space is far narrower */
            g->area = ch_lerp(2.6 * d14, 1.6 * d14, ch_smoothstep(0.0, 0.4 * k, g->mid.x - tip.x));
        } else {
            double u = ch_clamp((g->mid.x - incisor.x) / (0.45 * k), 0.0, 1.0);
            g->area = ch_lerp(2.0 * d14, (CH_PI / 4.0) * g->d * lip_w, u);
        }
    }
    for (int i = 1; i + 1 < n; i++) /* rays grazing a corner */
        grid[i].area = ch_min(grid[i].area, 1.35 * ch_max(grid[i - 1].area, grid[i + 1].area));
    if (a[CH_LATERAL] > 0.0) /* /l/: a side passage around the tip */
        for (int i = 0; i < n; i++)
            if (grid[i].region >= 2 && dist(grid[i].mid, tip) < 1.4 * k)
                grid[i].area = ch_max(grid[i].area, a[CH_LATERAL] * 0.35 * k * k);

    double s = 2.4 * k * t->body.pharynx;
    for (int i = 0; i < n; i++) {
        if (i)
            s += dist(grid[i].mid, grid[i - 1].mid);
        grid[i].s = s;
    }
    f->n_grid = n;
    f->split = split;
    f->teeth_s = grid[teeth < n ? teeth : n - 1].s;
    f->lip_s = f->length = grid[n - 1].s;
    f->pharynx_length = grid[split > 0 ? split : N_PHAR].s;
    f->lip_area = grid[n - 1].area;

    /* ---- drawing parts */
    bezier3(ul_edge, add(ul_edge, v(0.25 * k, 0.35 * k)), P(8.3, 9.6), P(7.9, 10.4), 6, &t->s_lip);
    append_line(&f->upper_lip, &t->s_lip, 1);
    bezier3(ll_edge, add(ll_edge, v(0.3 * k, -0.4 * k)), J[6], J[7], 6, &t->s_lip);
    append_line(&f->lower_lip, &t->s_lip, 1);
    memcpy(f->jaw, &J[8], sizeof(f->jaw));
    memcpy(f->lower_teeth, &J[2], sizeof(f->lower_teeth));
    f->velum.n = 0;
    append_line(&f->velum, nasal, 0);
    for (int i = oral->n - 1; i >= 0; i--)
        push(&f->velum, oral->p[i]);
    f->upper_teeth[0] = P(6.15, 9.36);
    f->upper_teeth[1] = P(6.78, 8.7);
    f->upper_teeth[2] = P(7.12, 7.95);
    f->upper_teeth[3] = P(7.38, 8.7);
    f->upper_teeth[4] = P(7.4, 9.3);
    f->epiglottis[0] = epi_base;
    f->epiglottis[1] = epi_tip;
    f->epiglottis[2] = vallecula;
    f->glottis = glottis;
    f->velum_port = ch_max(0.0, a[CH_VELUM]) * k * k;
    f->tongue_center = b;
    f->tongue_radius = r;
    f->tip = tip;
#undef P
}

/* The epilarynx: ventricle, ventricular folds, then the tube to its top. Narrowing it is the singer's formant. */
static double epi_step(double x, double vent, double top)
{
    return x < 0.3 ? 1.3 : x < 0.5 ? vent : ch_min(ch_lerp(1.2, top, (x - 0.5) / 0.5), top);
}

static double epilarynx_area(const ch_tract *t, const double *a, double s, double epi_len)
{
    const double r = 0.03;
    double u = s / epi_len, vent = 0.95 * (1.0 - 0.75 * ch_clamp(a[CH_VENTRICULAR], 0.0, 1.0));
    double top = ch_lerp(1.9, 0.35, ch_clamp(a[CH_EPILARYNX], 0.0, 1.0)), area = epi_step(u, vent, top);
    for (int i = 0; i < 2; i++) {
        double u0 = i ? 0.5 : 0.3;
        if (fabs(u - u0) < r)
            area = ch_lerp(epi_step(u0 - r, vent, top), epi_step(u0 + r, vent, top), (u - (u0 - r)) / (2.0 * r));
    }
    return area * t->k * t->k;
}

typedef struct {
    const ch_tract *t;
    const double *a;
    const ch_frame *f;
    double epi_len;
    int at; /* the grid interval of the last lookup: positions only grow */
} sampler;

static double area_at(sampler *m, double s)
{
    const ch_grid *g = m->f->grid;
    int last = m->f->n_grid - 1;
    double flare = 0.1 * m->epi_len; /* the epilarynx' top flares into the pharynx */
    if (s <= m->epi_len) {
        double e = epilarynx_area(m->t, m->a, s, m->epi_len);
        return s <= m->epi_len - flare ? e : ch_lerp(e, g[0].area, (s - (m->epi_len - flare)) / flare);
    }
    if (s <= g[0].s)
        return g[0].area;
    if (s >= g[last].s)
        return g[last].area;
    while (m->at < last - 1 && g[m->at + 1].s <= s)
        m->at++;
    int i = m->at;
    return ch_lerp(g[i].area, g[i + 1].area, (s - g[i].s) / ch_max(1e-9, g[i + 1].s - g[i].s));
}

static void fill(sampler *m, double s0, double s1, double *out, double *mins, int n)
{
    enum { SUB = 8 };
    const ch_grid *g = m->f->grid;
    double d = (s1 - s0) / n;
    int gi = 0;
    for (int i = 0; i < n; i++) {
        double inv = 0.0, mn = INFINITY;
        for (int j = 0; j < SUB; j++) {
            double area = area_at(m, s0 + d * (i + (j + 0.5) / SUB));
            mn = ch_min(mn, area);
            if (area <= 1e-5)
                break;
            inv += 1.0 / area;
        }
        /* a closure at a grid point must seal its section */
        double a0 = s0 + d * i, a1 = s0 + d * (i + 1.0) + (i == n - 1 ? 1e-6 : 0.0);
        while (gi < m->f->n_grid && g[gi].s < a0)
            gi++;
        for (int q = gi; q < m->f->n_grid && g[q].s <= a1; q++)
            mn = ch_min(mn, g[q].area);
        out[i] = mn <= 1e-5 ? 0.0 : SUB / inv;
        mins[i] = ch_min(mn <= 1e-5 ? 0.0 : mn, out[i]);
    }
}

void ch_tract_resample(const ch_tract *t, const double a[CH_N_ARTIC], const ch_frame *f, double *ph, double *ph_min, int n_ph,
                       double *or_, double *or_min, int n_or)
{
    sampler m = {t, a, f, 2.4 * t->k * t->body.pharynx, 0};
    fill(&m, 0.0, f->pharynx_length, ph, ph_min, n_ph);
    fill(&m, f->pharynx_length, f->lip_s, or_, or_min, n_or);
}
