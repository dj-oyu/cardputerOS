/* Bambuddy 3D STL & G-code toolpath parser and ShapoGFX 3D renderer. */
#include "bb_3d.h"

#include <cz/shapo.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float rd_f32_le(const u8 *p)
{
    u32 u = (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static u32 rd_u32_le(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static void grow_bb(float v, float *lo, float *hi)
{
    if (v < *lo) *lo = v;
    if (v > *hi) *hi = v;
}

static void mesh_normalize(bb_mesh_t *m)
{
    if (!m || m->count <= 0) {
        if (m) { m->cx = m->cy = m->cz = 0.0f; m->inv_radius = 1.0f; }
        return;
    }
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, z0 = 1e9f, z1 = -1e9f;
    if (m->kind == BB_MESH_STL) {
        for (int i = 0; i < m->count; i++) {
            for (int k = 0; k < 3; k++) {
                grow_bb(m->u.tris[i].v[k][0], &x0, &x1);
                grow_bb(m->u.tris[i].v[k][1], &y0, &y1);
                grow_bb(m->u.tris[i].v[k][2], &z0, &z1);
            }
        }
    } else if (m->kind == BB_MESH_GCODE) {
        for (int i = 0; i < m->count; i++) {
            const bb_seg_t *g = &m->u.segs[i];
            grow_bb(g->x0, &x0, &x1);
            grow_bb(g->x1, &x0, &x1);
            grow_bb(g->y0, &y0, &y1);
            grow_bb(g->y1, &y0, &y1);
            grow_bb(g->z0, &z0, &z1);
            grow_bb(g->z1, &z0, &z1);
        }
    }
    m->cx = 0.5f * (x0 + x1);
    m->cy = 0.5f * (y0 + y1);
    m->cz = z0; /* keep base sitting on build plate z=0 */
    float dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
    float span = dx > dy ? dx : dy;
    if (dz > span) span = dz;
    m->inv_radius = span > 1e-4f ? (1.8f / span) : 1.0f;
}

static void tri_compute_normal(bb_tri_t *t)
{
    float ux = t->v[1][0] - t->v[0][0], uy = t->v[1][1] - t->v[0][1], uz = t->v[1][2] - t->v[0][2];
    float vx = t->v[2][0] - t->v[0][0], vy = t->v[2][1] - t->v[0][1], vz = t->v[2][2] - t->v[0][2];
    float nx = uy * vz - uz * vy;
    float ny = uz * vx - ux * vz;
    float nz = ux * vy - uy * vx;
    float l = sqrtf(nx * nx + ny * ny + nz * nz);
    if (l > 1e-6f) {
        t->n[0] = nx / l;
        t->n[1] = ny / l;
        t->n[2] = nz / l;
    } else {
        t->n[0] = 0.0f; t->n[1] = 0.0f; t->n[2] = 1.0f;
    }
}

int bb_mesh_parse_stl(const u8 *data, size_t len, const char *label, bb_mesh_t *mesh)
{
    if (!data || !mesh || len < 84u)
        return -1;
    u32 total = rd_u32_le(data + 80);
    if (total == 0 || (size_t)total > (len - 84u) / 50u)
        return -1;
    memset(mesh, 0, sizeof *mesh);
    mesh->kind = BB_MESH_STL;
    snprintf(mesh->label, sizeof mesh->label, "%s", label ? label : "model.stl");
    u32 stride = (total + (u32)BB_MAX_TRIS - 1u) / (u32)BB_MAX_TRIS;
    if (stride == 0) stride = 1;
    int out = 0;
    for (u32 i = 0; i < total && out < BB_MAX_TRIS; i += stride) {
        const u8 *p = data + 84u + (size_t)i * 50u;
        bb_tri_t *t = &mesh->u.tris[out++];
        for (int k = 0; k < 3; k++) {
            const u8 *vp = p + 12u + (size_t)k * 12u;
            t->v[k][0] = rd_f32_le(vp);
            t->v[k][1] = rd_f32_le(vp + 4);
            t->v[k][2] = rd_f32_le(vp + 8);
        }
        tri_compute_normal(t);
    }
    mesh->count = out;
    mesh_normalize(mesh);
    return out > 0 ? 0 : -1;
}

static void add_box(bb_mesh_t *m, float x0, float y0, float z0, float x1, float y1, float z1)
{
    static const float q[6][4][3] = {
        {{0,0,1},{1,0,1},{1,1,1},{0,1,1}}, /* +Z top */
        {{0,0,0},{0,1,0},{1,1,0},{1,0,0}}, /* -Z bot */
        {{0,0,0},{1,0,0},{1,0,1},{0,0,1}}, /* -Y front */
        {{1,1,0},{0,1,0},{0,1,1},{1,1,1}}, /* +Y back */
        {{1,0,0},{1,1,0},{1,1,1},{1,0,1}}, /* +X right */
        {{0,1,0},{0,0,0},{0,0,1},{0,1,1}}, /* -X left */
    };
    float bx[2] = { x0, x1 }, by[2] = { y0, y1 }, bz[2] = { z0, z1 };
    for (int f = 0; f < 6 && m->count + 2 <= BB_MAX_TRIS; f++) {
        int idx[2][3] = { {0, 1, 2}, {0, 2, 3} };
        for (int ti = 0; ti < 2; ti++) {
            bb_tri_t *t = &m->u.tris[m->count++];
            for (int k = 0; k < 3; k++) {
                int c = idx[ti][k];
                t->v[k][0] = bx[(int)q[f][c][0]];
                t->v[k][1] = by[(int)q[f][c][1]];
                t->v[k][2] = bz[(int)q[f][c][2]];
            }
            tri_compute_normal(t);
        }
    }
}

void bb_mesh_load_demo_stl(bb_mesh_t *mesh)
{
    memset(mesh, 0, sizeof *mesh);
    mesh->kind = BB_MESH_STL;
    snprintf(mesh->label, sizeof mesh->label, "3DBenchy (demo STL)");
    /* Hull + cabin + chimney + bow block (48 triangles) */
    add_box(mesh, -18.0f, -10.0f,  0.0f,  14.0f, 10.0f, 11.0f);
    add_box(mesh,  14.0f,  -7.0f,  2.0f,  23.0f,  7.0f, 12.0f);
    add_box(mesh, -10.0f,  -7.5f, 11.0f,   6.0f,  7.5f, 25.0f);
    add_box(mesh,  -5.0f,  -2.5f, 25.0f,   1.0f,  2.5f, 34.0f);
    mesh_normalize(mesh);
}

/* ---- streaming G-code 3D path extractor ---------------------------------- */
void bb_gcode_begin(bb_gcode_stream_t *st, bb_mesh_t *mesh, const char *label)
{
    memset(st, 0, sizeof *st);
    memset(mesh, 0, sizeof *mesh);
    mesh->kind = BB_MESH_GCODE;
    snprintf(mesh->label, sizeof mesh->label, "%s", label ? label : "print.gcode");
    st->mesh = mesh;
    st->stride = 1u;
}

static float fast_atof(const char *p, const char **end_out)
{
    bool neg = false;
    if (*p == '-') { neg = true; p++; }
    else if (*p == '+') { p++; }
    const char *start = p;
    float v = 0.0f;
    while (*p >= '0' && *p <= '9') { v = v * 10.0f + (float)(*p - '0'); p++; }
    if (*p == '.') {
        p++;
        float f = 0.1f;
        while (*p >= '0' && *p <= '9') { v += (float)(*p - '0') * f; f *= 0.1f; p++; }
    }
    if (end_out) *end_out = (p == start) ? NULL : p;
    return neg ? -v : v;
}

static bool parse_axis(const char *line, char axis, float *out)
{
    for (const char *p = line; *p && *p != ';'; p++) {
        if (*p == axis && (p == line || p[-1] == ' ' || p[-1] == '\t')) {
            const char *end = NULL;
            float v = fast_atof(p + 1, &end);
            if (end) {
                *out = v;
                return true;
            }
        }
    }
    return false;
}

static void gcode_decimate_half(bb_gcode_stream_t *st)
{
    bb_mesh_t *m = st->mesh;
    int dst = 0;
    for (int i = 0; i < m->count; i += 2)
        m->u.segs[dst++] = m->u.segs[i];
    m->count = dst;
    st->stride *= 2u;
}

static void gcode_record_seg(bb_gcode_stream_t *st, float nx, float ny, float nz)
{
    st->seen_extrusions++;
    if ((st->seen_extrusions % st->stride) != 0u)
        return;
    if (st->mesh->count >= BB_MAX_SEGS)
        gcode_decimate_half(st);
    bb_seg_t *g = &st->mesh->u.segs[st->mesh->count++];
    g->x0 = st->cur_x; g->y0 = st->cur_y; g->z0 = st->cur_z;
    g->x1 = nx;        g->y1 = ny;        g->z1 = nz;
    g->layer = (u16)(st->cur_layer > 0 ? st->cur_layer : 1);
    if ((int)g->layer > st->mesh->max_layer)
        st->mesh->max_layer = (int)g->layer;
}

static bool gcode_is_layer_comment(const char *ln)
{
    return strncmp(ln, "; CHANGE_LAYER", 14) == 0 || strncmp(ln, ";LAYER:", 7) == 0;
}

static bool gcode_is_move(const char *ln)
{
    return ln[0] == 'G' &&
           (ln[1] == '0' || ln[1] == '1' || ln[1] == '2' || ln[1] == '3') &&
           (ln[2] == ' ' || ln[2] == '\t');
}

static bool gcode_feature_wanted(const char *f)
{
    return strncmp(f, "Outer wall", 10) == 0 ||
           strncmp(f, "Overhang wall", 13) == 0 ||
           strncmp(f, "Top surface", 11) == 0 ||
           strncmp(f, "Bridge", 6) == 0;
}

static bool gcode_try_comment(bb_gcode_stream_t *st, const char *ln)
{
    if (strncmp(ln, "; FEATURE:", 10) == 0) {
        const char *p = ln + 10;
        while (*p == ' ' || *p == '\t') p++;
        st->seen_feature = true;
        st->want_feature = gcode_feature_wanted(p);
        return true;
    }
    if (strncmp(ln, "; Z_HEIGHT:", 11) == 0) {
        const char *p = ln + 11;
        while (*p == ' ' || *p == '\t') p++;
        st->cur_z = fast_atof(p, NULL);
        return true;
    }
    if (gcode_is_layer_comment(ln)) {
        st->cur_layer++;
        if (st->cur_layer > st->mesh->max_layer)
            st->mesh->max_layer = st->cur_layer;
        return true;
    }
    return false;
}

static void gcode_handle_line(bb_gcode_stream_t *st)
{
    const char *ln = st->line;
    while (*ln == ' ' || *ln == '\t') ln++;
    if (gcode_try_comment(st, ln) || !gcode_is_move(ln))
        return;
    float nx = st->cur_x, ny = st->cur_y, nz = st->cur_z, ne = 0.0f;
    bool gx = parse_axis(ln + 2, 'X', &nx);
    bool gy = parse_axis(ln + 2, 'Y', &ny);
    bool gz = parse_axis(ln + 2, 'Z', &nz);
    bool ge = parse_axis(ln + 2, 'E', &ne);
    if (gz && nz > st->cur_z + 0.05f && st->cur_layer == 0)
        st->cur_layer = 1;
    bool is_extrude = (ln[1] != '0') && ge && ne > 0.0f && (gx || gy);
    if (is_extrude && st->have_xy && (!st->seen_feature || st->want_feature)) {
        float dx = nx - st->cur_x, dy = ny - st->cur_y;
        /* Skip tiny sub-millimetre micro-segments so contours stay connected. */
        if (dx * dx + dy * dy >= 0.64f) {
            gcode_record_seg(st, nx, ny, nz);
            st->cur_x = nx; st->cur_y = ny; st->cur_z = nz;
        }
        return;
    }
    if (gx || gy) st->have_xy = true;
    st->cur_x = nx; st->cur_y = ny; st->cur_z = nz;
}

void bb_gcode_feed(bb_gcode_stream_t *st, const u8 *chunk, size_t len)
{
    if (!st || !chunk) return;
    for (size_t i = 0; i < len; i++) {
        char c = (char)chunk[i];
        if (c == '\n' || c == '\r') {
            if (st->llen > 0) {
                st->line[st->llen] = '\0';
                gcode_handle_line(st);
                st->llen = 0;
            }
        } else if (st->llen + 1 < (int)sizeof(st->line)) {
            st->line[st->llen++] = c;
        }
    }
}

int bb_gcode_finish(bb_gcode_stream_t *st)
{
    if (!st || !st->mesh) return -1;
    if (st->llen > 0) {
        st->line[st->llen] = '\0';
        gcode_handle_line(st);
        st->llen = 0;
    }
    mesh_normalize(st->mesh);
    return st->mesh->count > 0 ? 0 : -1;
}

/* ---- 3D projection + ShapoGFX renderer ----------------------------------- */
typedef struct {
    float cy, sy, cp, sp;
    float ox, oy, scale;
} xform3d_t;

static void xform_init(xform3d_t *xf, const bb_cam3d_t *cam, int rx, int ry, int rw, int rh)
{
    xf->cy = cosf(cam->yaw);   xf->sy = sinf(cam->yaw);
    xf->cp = cosf(cam->pitch); xf->sp = sinf(cam->pitch);
    xf->ox = (float)rx + 0.5f * (float)rw;
    xf->oy = (float)ry + 0.62f * (float)rh;
    float fit = (float)(rw < rh ? rw : rh) * 0.44f;
    xf->scale = fit * (cam->zoom > 0.2f ? cam->zoom : 1.0f);
}

static void proj_pt(const xform3d_t *xf, float x, float y, float z,
                    float *sx, float *sy, float *depth)
{
    float rx = x * xf->cy - y * xf->sy;
    float ry = x * xf->sy + y * xf->cy;
    float rz = z;
    float ty = ry * xf->cp - rz * xf->sp;
    float tz = ry * xf->sp + rz * xf->cp;
    float persp = 3.6f / (3.6f - ty * 0.45f);
    if (persp < 0.2f) persp = 0.2f;
    *sx = xf->ox + rx * xf->scale * persp;
    *sy = xf->oy - tz * xf->scale * persp;
    *depth = ty;
}

static void draw_bed_grid(cz_shapo_t *s, const xform3d_t *xf)
{
    cz_color_t gc = CZ_RGB(40, 56, 76);
    for (int i = -2; i <= 2; i++) {
        float t = (float)i * 0.55f;
        float x0, y0, x1, y1, d;
        proj_pt(xf, -1.1f, t, 0.0f, &x0, &y0, &d);
        proj_pt(xf,  1.1f, t, 0.0f, &x1, &y1, &d);
        cz_shapo_line_f(s, x0, y0, x1, y1, gc, 150);
        proj_pt(xf, t, -1.1f, 0.0f, &x0, &y0, &d);
        proj_pt(xf, t,  1.1f, 0.0f, &x1, &y1, &d);
        cz_shapo_line_f(s, x0, y0, x1, y1, gc, 150);
    }
}

static int clamp_c(int v)
{
    if (v < 12) return 12;
    if (v > 255) return 255;
    return v;
}

static cz_color_t shade_rgb565(cz_color_t base, float lit)
{
    int r = clamp_c((int)((float)((base >> 11) & 31) * 8.22f * lit));
    int g = clamp_c((int)((float)((base >> 5) & 63) * 4.05f * lit));
    int b = clamp_c((int)((float)(base & 31) * 8.22f * lit));
    return CZ_RGB(r, g, b);
}

typedef struct {
    float x[3], y[3], depth, lit;
} draw_tri_t;

static void render_stl(cz_shapo_t *s, const bb_mesh_t *m, const bb_cam3d_t *cam,
                       const xform3d_t *xf)
{
    static draw_tri_t list[BB_MAX_TRIS];
    int n = 0;
    float s0 = m->inv_radius;
    for (int i = 0; i < m->count; i++) {
        const bb_tri_t *t = &m->u.tris[i];
        draw_tri_t dt;
        float dsum = 0.0f;
        for (int k = 0; k < 3; k++) {
            float d;
            proj_pt(xf, (t->v[k][0] - m->cx) * s0, (t->v[k][1] - m->cy) * s0,
                    (t->v[k][2] - m->cz) * s0, &dt.x[k], &dt.y[k], &d);
            dsum += d;
        }
        float area = (dt.x[1] - dt.x[0]) * (dt.y[2] - dt.y[0]) -
                     (dt.y[1] - dt.y[0]) * (dt.x[2] - dt.x[0]);
        if (area >= 0.0f) continue; /* backface cull (screen Y is down) */
        /* Rotate normal by yaw/pitch for directional Lambert lighting */
        float nx = t->n[0] * xf->cy - t->n[1] * xf->sy;
        float ny = t->n[0] * xf->sy + t->n[1] * xf->cy;
        float nz = t->n[2];
        float ty = ny * xf->cp - nz * xf->sp;
        float tz = ny * xf->sp + nz * xf->cp;
        float ndl = nx * 0.45f - ty * 0.65f + tz * 0.60f;
        if (ndl < 0.0f) ndl = 0.0f;
        dt.depth = dsum * 0.3333f;
        dt.lit = 0.28f + 0.72f * ndl;
        list[n++] = dt;
    }
    /* Painter's sort (back-to-front by depth; n <= 512) */
    for (int i = 1; i < n; i++) {
        draw_tri_t key = list[i];
        int j = i - 1;
        while (j >= 0 && list[j].depth > key.depth) {
            list[j + 1] = list[j];
            j--;
        }
        list[j + 1] = key;
    }
    cz_color_t base = cam->tint ? cam->tint : CZ_RGB(60, 200, 140);
    for (int i = 0; i < n; i++) {
        cz_color_t col = shade_rgb565(base, list[i].lit);
        cz_shapo_fill_triangle_f(s, list[i].x[0], list[i].y[0],
                                 list[i].x[1], list[i].y[1],
                                 list[i].x[2], list[i].y[2], col, 255);
    }
}

static cz_color_t visible_tint(cz_color_t c)
{
    int r = ((c >> 11) & 31) * 8;
    int g = ((c >> 5) & 63) * 4;
    int b = (c & 31) * 8;
    if (r + g + b < 180)
        return CZ_RGB(130, 200, 245); /* make black/dark filament clearly visible */
    return c;
}

static void render_gcode(cz_shapo_t *s, const bb_mesh_t *m, const bb_cam3d_t *cam,
                         const xform3d_t *xf)
{
    float s0 = m->inv_radius;
    int max_l = m->max_layer > 0 ? m->max_layer : 1;
    int cut_l = (cam->progress_pct >= 0 && cam->progress_pct < 100)
                ? (max_l * cam->progress_pct / 100) : max_l;
    cz_color_t base = visible_tint(cam->tint);
    cz_color_t ghost = CZ_RGB(70, 90, 120);
    for (int i = 0; i < m->count; i++) {
        const bb_seg_t *g = &m->u.segs[i];
        float x0, y0, x1, y1, d;
        proj_pt(xf, (g->x0 - m->cx) * s0, (g->y0 - m->cy) * s0, (g->z0 - m->cz) * s0, &x0, &y0, &d);
        proj_pt(xf, (g->x1 - m->cx) * s0, (g->y1 - m->cy) * s0, (g->z1 - m->cz) * s0, &x1, &y1, &d);
        if ((int)g->layer <= cut_l) {
            float zlit = 0.45f + 0.55f * ((float)g->layer / (float)max_l);
            cz_shapo_line_f(s, x0, y0, x1, y1, shade_rgb565(base, zlit), 235);
        } else {
            cz_shapo_line_f(s, x0, y0, x1, y1, ghost, 80);
        }
    }
}

void bb_3d_render(cz_shapo_t *s, const bb_mesh_t *mesh, const bb_cam3d_t *cam,
                  int rx, int ry, int rw, int rh)
{
    if (!s || !mesh || !cam || rw <= 0 || rh <= 0)
        return;
    xform3d_t xf;
    xform_init(&xf, cam, rx, ry, rw, rh);
    draw_bed_grid(s, &xf);
    if (mesh->kind == BB_MESH_STL)
        render_stl(s, mesh, cam, &xf);
    else if (mesh->kind == BB_MESH_GCODE)
        render_gcode(s, mesh, cam, &xf);
}
