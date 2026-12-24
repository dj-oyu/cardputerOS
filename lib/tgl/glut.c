/* GLUT for sketches: main() registers functions, the preview's frame loop
 * calls them (__frame() in compile.c asks event() what is due), and GLUT's
 * and GLU's ready-made shapes and text.
 *
 * There is one full-screen window and no mouse.  Time is the sketch's own: it
 * stands still while the preview is paused, and a timer that fell behind runs
 * several times in a frame, so a program keeps its speed. */
#include "natives.h"
#include "teapot.h"
#include <cz/gfx.h>
#include <cz/mem.h>
#include <math.h>
#include <string.h>

#define L (&RUN->glut)
#define PI 3.14159265f

/* ---- callbacks ------------------------------------------------------------------------- */
#define FUNC(name, field) N(name) { L->field = a[0].u; }
FUNC(glutDisplayFunc, display) FUNC(glutReshapeFunc, reshape) FUNC(glutKeyboardFunc, key[0]) FUNC(glutKeyboardUpFunc, key[1])
FUNC(glutSpecialFunc, special[0]) FUNC(glutSpecialUpFunc, special[1]) FUNC(glutIdleFunc, idle) FUNC(glutVisibilityFunc, visible)
N(glutTimerFunc)
{
    for (u32 i = 0; i < CZ_ARRAY_SIZE(L->timer); i++)
        if (!L->timer[i].func) {
            L->timer[i] = (tgl_timer_t){ a[1].u, I(2), L->now + (i32)CZ_MIN(a[0].u, 1u << 30), ++L->order };
            if (a[0].u <= 20) L->quick = true;
            return;
        }
    tgl_trap(vm, "there are at most %d timers at a time", (int)CZ_ARRAY_SIZE(L->timer));
}
N(glutPostRedisplay) { L->dirty = true; }
N(glutPostWindowRedisplay) { L->dirty = true; }
N(glutLeaveMainLoop) { tgl_exit(vm); }

/* The next thing to call: 1 to 4 arguments and how many, or 0. */
static int due(tgl_vm_t *vm, u32 func, int n, int a, int b, int c)
{
    L->func = func;
    L->arg[0] = a; L->arg[1] = b; L->arg[2] = c; L->arg[3] = 0;
    (void)vm;
    return n + 1;
}
static int event(tgl_vm_t *vm)
{
    tgl_glut_t *g = L;
    if (RUN->in_begin) { tgl_trap(vm, "glEnd is missing at the end of a function that GLUT called"); return 0; }
    if (!g->started) {
        g->started = true;
        g->dirty = true;
        if (!g->display) { tgl_trap(vm, "glutDisplayFunc() is missing before glutMainLoop()"); return 0; }
        if (g->reshape) gl1_window(RUN, RUN->w, RUN->h);
        if (g->reshape) return due(vm, g->reshape, 2, RUN->w, RUN->h, 0);
    }
    if (g->visible && !g->shown) { g->shown = true; return due(vm, g->visible, 1, 1, 0, 0); }
    while (g->nkeys) {
        const u16 k = g->keys[0];           /* bit 15: special, bit 14: up    */
        memmove(g->keys, g->keys + 1, --g->nkeys * sizeof(*g->keys));
        const u32 f = (k & 0x8000 ? g->special : g->key)[k >> 14 & 1];
        if (f) return due(vm, f, 3, k & 0x3fff, 0, 0);
    }
    const i32 now = (i32)(RUN->t * 1000.f);
    tgl_timer_t *next = NULL;
    for (u32 i = 0; i < CZ_ARRAY_SIZE(g->timer); i++) {
        tgl_timer_t *t = &g->timer[i];
        if (t->func && t->at <= now && (!next || t->at < next->at || (t->at == next->at && t->order < next->order))) next = t;
    }
    if (next && g->fired < 32) {
        const u32 f = next->func;
        g->fired++;
        g->now = CZ_MAX(next->at, now - 250);           /* not after a long stop */
        next->func = 0;
        return due(vm, f, 1, next->value, 0, 0);
    }
    g->now = now;
    if (g->idle && !g->idled) { g->idled = true; return due(vm, g->idle, 0, 0, 0, 0); }
    if (g->dirty && !g->painted) { g->dirty = false; g->painted = true; return due(vm, g->display, 0, 0, 0, 0); }
    return 0;
}
N(__event) { ret->i = I(0) == 0 ? event(vm) : I(0) == 1 ? (i32)L->func : L->arg[(I(0) - 2) & 3]; }

void tgl_glut_frame(tgl_run_t *r)
{
    tgl_glut_t *g = &r->glut;
    g->fired = 0;
    g->idled = g->painted = false;
}
void tgl_run_key(tgl_run_t *r, int key, bool special, bool down)
{
    tgl_glut_t *g = &r->glut;
    if (g->nkeys < CZ_ARRAY_SIZE(g->keys)) g->keys[g->nkeys++] = (u16)((key & 0x3fff) | (special ? 0x8000 : 0) | (down ? 0 : 0x4000));
}
bool tgl_run_wants_keys(const tgl_run_t *r) { return r->glut.key[0] || r->glut.key[1]; }
bool tgl_run_waiting(const tgl_run_t *r)
{
    const tgl_glut_t *g = &r->glut;
    if (!r->prog->glut || !g->started || g->dirty || g->idle || g->nkeys) return false;
    for (u32 i = 0; i < CZ_ARRAY_SIZE(g->timer); i++) if (g->timer[i].func) return false;
    return true;
}

/* ---- the window ------------------------------------------------------------------------- */
N(glutInit) { }
N(glutInitDisplayMode) { if (a[0].u & 32) tgl_trap(vm, "there is no stencil buffer (GLUT_STENCIL)"); if (a[0].u & 1) tgl_trap(vm, "there are no indexed colours: use GLUT_RGB"); }
static bool size(tgl_vm_t *vm, const tgl_cell_t *a)
{
    if (I(0) > 0 && I(1) > 0 && I(0) <= 8192 && I(1) <= 8192) return true;
    tgl_trap(vm, "bad window size");
    return false;
}
N(glutInitWindowSize) { if (size(vm, a)) { L->want[0] = I(0); L->want[1] = I(1); } }
N(glutCreateWindow)
{
    ret->i = 1;
    if (!L->window) gl1_window(RUN, L->want[0] ? L->want[0] : 300, L->want[1] ? L->want[1] : 300);
    L->window = true;
}
N(glutGetWindow) { ret->i = L->window; }
N(glutFullScreen) { gl1_window(RUN, RUN->w, RUN->h); }
N(glutReshapeWindow) { if (size(vm, a) && !L->reshape) gl1_window(RUN, I(0), I(1)); }
N(glutGetModifiers) { ret->i = 0; }
N(glutCreateMenu) { ret->i = 1; }
N(glutGet)
{
    switch (I(0)) {
    case 700: ret->i = L->now; break;
    case 102: ret->i = RUN->gl1.win[0]; break;
    case 103: ret->i = RUN->gl1.win[1]; break;
    case 200: ret->i = RUN->w; break;
    case 201: ret->i = RUN->h; break;
    case 502: ret->i = L->want[0] ? L->want[0] : 300; break;
    case 503: ret->i = L->want[1] ? L->want[1] : 300; break;
    case 106: ret->i = 24; break;
    case 115: case 400: ret->i = 1; break;
    default: ret->i = 0; break;
    }
}

/* ---- text ---------------------------------------------------------------------------------- */
static bool large(u32 font) { return font == 4 || font == 7 || font == 10; }
static bool bitmap_font(tgl_vm_t *vm, u32 f) { if (f >= 4 && f <= 10) return true; tgl_trap(vm, "use a GLUT_BITMAP_ font"); return false; }
static bool stroke_font(tgl_vm_t *vm, u32 f) { if (f == 2 || f == 3) return true; tgl_trap(vm, "use GLUT_STROKE_ROMAN or GLUT_STROKE_MONO_ROMAN"); return false; }
N(glutBitmapCharacter) { if (bitmap_font(vm, a[0].u)) gl1_glyph(vm, large(a[0].u), I(1) & 255); }
N(glutBitmapString)
{
    const char *s = tgl_text(vm, a[1].u);
    if (!s || !bitmap_font(vm, a[0].u)) return;
    const bool big = large(a[0].u);
    float x = 0;
    for (; *s && !vm->trapped; s++) {
        if (*s == '\n') { gl1_raster_move(vm, -x, big ? -16 : -9); x = 0; continue; }
        gl1_glyph(vm, big, (u8)*s);
        x += big ? 7 : 6;
    }
}
N(glutBitmapWidth) { if (bitmap_font(vm, a[0].u)) ret->i = large(a[0].u) ? 7 : 6; }
N(glutBitmapLength) { const char *s = tgl_text(vm, a[1].u); if (s && bitmap_font(vm, a[0].u)) ret->i = (int)strlen(s) * (large(a[0].u) ? 7 : 6); }
N(glutBitmapHeight) { if (bitmap_font(vm, a[0].u)) ret->i = large(a[0].u) ? 16 : 9; }

/* Stroke text: lines through the pixels of the 5x7 font, in GLUT's size
 * (capitals 100 high, 104.76 from one character to the next). */
#define ADVANCE 104.76f
static void stroke(tgl_vm_t *vm, int ch)
{
    const cz_font_t *f = &cz_font_5x7;
    if ((u32)ch >= f->first && (u32)ch <= f->last) {
        const u8 *bits = f->bitmap + ((u32)ch - f->first) * f->height;
        #define ON(x, y) ((x) >= 0 && (x) < 5 && (y) >= 0 && (y) < 7 && (bits[y] >> (7 - (x)) & 1))
        gl1_glBegin(vm, 1);
        for (int y = 0; y < 7 && !vm->trapped; y++)
            for (int x = 0; x < 5; x++) {
                if (!ON(x, y)) continue;
                int to[4][2], n = 0;
                if (ON(x + 1, y) && !ON(x - 1, y)) { int k = x; while (ON(k + 1, y)) k++; to[n][0] = k; to[n++][1] = y; }
                if (ON(x, y + 1) && !ON(x, y - 1)) { int k = y; while (ON(x, k + 1)) k++; to[n][0] = x; to[n++][1] = k; }
                for (int d = -1; d < 2; d += 2) if (ON(x + d, y + 1) && !ON(x + d, y) && !ON(x, y + 1)) { to[n][0] = x + d; to[n++][1] = y + 1; }
                const float px = ((float)x + .5f) * (ADVANCE / 5), py = (float)(5 - y) * 20;
                bool alone = !n;
                for (int d = 0; d < 9; d++) if (d != 4 && ON(x - 1 + d % 3, y - 1 + d / 3)) alone = false;
                if (alone) { gl1_glVertex(vm, px - 4, py, 0); gl1_glVertex(vm, px + 4, py, 0); }
                for (int i = 0; i < n; i++) { gl1_glVertex(vm, px, py, 0); gl1_glVertex(vm, ((float)to[i][0] + .5f) * (ADVANCE / 5), (float)(5 - to[i][1]) * 20, 0); }
            }
        #undef ON
        if (!vm->trapped) gl1_glEnd(vm);
    }
    if (!vm->trapped) gl1_glTranslate(vm, ADVANCE, 0, 0);
}
N(glutStrokeCharacter) { if (stroke_font(vm, a[0].u)) stroke(vm, I(1) & 255); }
N(glutStrokeString)
{
    const char *s = tgl_text(vm, a[1].u);
    if (!s || !stroke_font(vm, a[0].u)) return;
    float x = 0;
    for (; *s && !vm->trapped; s++) {
        if (*s == '\n') { gl1_glTranslate(vm, -x, -152.38f, 0); x = 0; continue; }
        stroke(vm, (u8)*s);
        x += ADVANCE;
    }
}
N(glutStrokeWidth) { if (stroke_font(vm, a[0].u)) ret->i = 105; }
N(glutStrokeLength) { const char *s = tgl_text(vm, a[1].u); if (s && stroke_font(vm, a[0].u)) ret->i = (int)((float)strlen(s) * ADVANCE + .5f); }

/* ---- surfaces of revolution ------------------------------------------------------------------ */
enum { STYLE_POINT = 100010, STYLE_LINE, STYLE_FILL, STYLE_SILHOUETTE };
#define MOST 256
typedef struct { float r, z, nr, nz; } prof_t;     /* from the top (+z) outwards and down */
typedef struct {
    const prof_t *p; int m, slices;
    float start, sweep;                 /* degrees from +y towards +x         */
    int style, normals;                 /* 0 smooth, 1 flat, 2 none           */
    bool inside, tex;
    float disk;                         /* texture as on a disk of this radius */
} turn_t;

static void turn_vertex(tgl_vm_t *vm, const turn_t *t, int i, int j, const prof_t *normal)
{
    const float u = (float)i / (float)t->slices, an = (t->start + t->sweep * u) * (PI / 180);
    const float s = sinf(an), c = cosf(an), sign = t->inside ? -1 : 1;
    const prof_t *p = &t->p[j];
    if (normal && t->normals != 2) {
        const float mid = t->normals == 1 && t->style == STYLE_FILL ? (t->start + t->sweep * ((float)i - .5f) / (float)t->slices) * (PI / 180) : an;
        gl1_glNormal(vm, sign * normal->nr * sinf(mid), sign * normal->nr * cosf(mid), sign * normal->nz);
    }
    if (t->tex) {
        if (t->disk > 0) gl1_glTexCoord(vm, p->r * s / t->disk / 2 + .5f, p->r * c / t->disk / 2 + .5f);
        else gl1_glTexCoord(vm, 1 - u, 1 - (float)j / (float)t->m);
    }
    gl1_glVertex(vm, p->r * s, p->r * c, p->z);
}
static bool busy(tgl_vm_t *vm) { if (vm->poll) vm->poll(vm); return vm->trapped; }
static void turn(tgl_vm_t *vm, const turn_t *t)
{
    if (t->style == STYLE_FILL) {
        for (int j = 0; j < t->m; j++) {
            if (busy(vm)) return;
            const prof_t *a = &t->p[j], *b = a + 1;
            prof_t flat = { 0, 0, a->nr + b->nr, a->nz + b->nz };
            const float len = sqrtf(flat.nr * flat.nr + flat.nz * flat.nz);
            if (len > 0) { flat.nr /= len; flat.nz /= len; }
            gl1_glBegin(vm, t->normals == 1 ? GL_QUADS : TGL_GL_QUAD_STRIP);
            for (int i = 0; i <= t->slices && !vm->trapped; i++) {
                const int lo = t->inside ? j : j + 1, hi = t->inside ? j + 1 : j;
                if (t->normals == 1) {          /* every quad for itself      */
                    if (!i) continue;
                    turn_vertex(vm, t, i, hi, &flat);
                    turn_vertex(vm, t, i - 1, hi, NULL);
                    turn_vertex(vm, t, i - 1, lo, NULL);
                    turn_vertex(vm, t, i, lo, NULL);
                    continue;
                }
                turn_vertex(vm, t, i, lo, &t->p[lo]);
                turn_vertex(vm, t, i, hi, &t->p[hi]);
            }
            if (vm->trapped) return;
            gl1_glEnd(vm);
        }
        return;
    }
    if (t->style == STYLE_POINT) {
        gl1_glBegin(vm, 0);
        for (int j = 0; j <= t->m && !vm->trapped; j++) for (int i = 0; i < t->slices; i++) turn_vertex(vm, t, i, j, &t->p[j]);
        if (!vm->trapped) gl1_glEnd(vm);
        return;
    }
    for (int j = 0; j <= t->m; j++) {           /* around                     */
        if (busy(vm)) return;
        if (t->p[j].r <= 0 || (t->style == STYLE_SILHOUETTE && j && j < t->m)) continue;
        gl1_glBegin(vm, 3);
        for (int i = 0; i <= t->slices && !vm->trapped; i++) turn_vertex(vm, t, i, j, &t->p[j]);
        if (!vm->trapped) gl1_glEnd(vm);
    }
    for (int i = 0; i < t->slices + (t->sweep < 360); i++) {        /* along  */
        if (busy(vm)) return;
        gl1_glBegin(vm, 3);
        for (int j = 0; j <= t->m && !vm->trapped; j++) turn_vertex(vm, t, i, j, &t->p[j]);
        if (!vm->trapped) gl1_glEnd(vm);
    }
}
static bool parts(tgl_vm_t *vm, int *slices, int *stacks, int least)
{
    if (*slices < 1 || *stacks < 1) { tgl_trap(vm, "slices and stacks must be above 0"); return false; }
    *slices = CZ_CLAMP(*slices, 3, MOST);
    *stacks = CZ_CLAMP(*stacks, least, MOST);
    return true;
}
static void sphere(tgl_vm_t *vm, turn_t *t, float r, int slices, int stacks)
{
    prof_t p[MOST + 1];
    if (!parts(vm, &slices, &stacks, 2)) return;
    for (int j = 0; j <= stacks; j++) {
        const float an = PI * (float)j / (float)stacks, s = j == stacks ? 0 : sinf(an), c = cosf(an);
        p[j] = (prof_t){ r * s, r * c, s, c };
    }
    t->p = p; t->m = stacks; t->slices = slices; t->sweep = 360;
    turn(vm, t);
}
/* From (r0, z0) to (r1, z1), top first. */
static void band(tgl_vm_t *vm, turn_t *t, float r0, float z0, float r1, float z1, int slices, int stacks)
{
    prof_t p[MOST + 1];
    if (!parts(vm, &slices, &stacks, 1)) return;
    const float len = sqrtf((r1 - r0) * (r1 - r0) + (z1 - z0) * (z1 - z0)), k = len > 0 ? 1 / len : 0;
    for (int j = 0; j <= stacks; j++) {
        const float u = (float)j / (float)stacks;
        p[j] = (prof_t){ r0 + (r1 - r0) * u, z0 + (z1 - z0) * u, (z0 - z1) * k, (r1 - r0) * k };
    }
    t->p = p; t->m = stacks; t->slices = slices;
    if (!(t->sweep != 0)) t->sweep = 360;
    turn(vm, t);
}
static turn_t plain(bool wire) { return (turn_t){ .style = wire ? STYLE_LINE : STYLE_FILL }; }
N(glutSolidSphere) { turn_t t = plain(false); sphere(vm, &t, F(0), I(1), I(2)); }
N(glutWireSphere) { turn_t t = plain(true); sphere(vm, &t, F(0), I(1), I(2)); }
static void cone(tgl_vm_t *vm, bool wire, const tgl_cell_t *a, float top)
{
    turn_t t = plain(wire);
    if (!wire && top > 0) band(vm, &t, 0, F(1), top, F(1), I(2), 1);
    band(vm, &t, top, F(1), F(0), 0, I(2), I(3));
    if (!wire) band(vm, &t, F(0), 0, 0, 0, I(2), 1);
}
N(glutSolidCone) { cone(vm, false, a, 0); }
N(glutWireCone) { cone(vm, true, a, 0); }
N(glutSolidCylinder) { cone(vm, false, a, F(0)); }
N(glutWireCylinder) { cone(vm, true, a, F(0)); }
static void torus(tgl_vm_t *vm, bool wire, float inner, float outer, int sides, int rings)
{
    prof_t p[MOST + 1];
    turn_t t = plain(wire);
    if (!parts(vm, &rings, &sides, 3)) return;
    for (int j = 0; j <= sides; j++) {
        const float an = 2 * PI * (float)(j % sides) / (float)sides + PI / 2;
        p[j] = (prof_t){ outer + inner * sinf(an), inner * cosf(an), sinf(an), cosf(an) };
    }
    t.p = p; t.m = sides; t.slices = rings; t.sweep = 360;
    turn(vm, &t);
}
N(glutSolidTorus) { torus(vm, false, F(0), F(1), I(2), I(3)); }
N(glutWireTorus) { torus(vm, true, F(0), F(1), I(2), I(3)); }

/* ---- GLU's quadrics: the "pointer" is a number that is no address ---- */
static tgl_quadric_t *quadric(tgl_vm_t *vm, u32 q)
{
    if (q >= 1 && q < TGL_NULL) return &L->quad[q];
    tgl_trap(vm, "the quadric is not from gluNewQuadric()");
    return NULL;
}
N(gluNewQuadric)
{
    ret->u = 1 + L->nquad++ % (TGL_NULL - 1);
    L->quad[ret->u] = (tgl_quadric_t){ STYLE_FILL, 0, false, false };
}
N(gluQuadricDrawStyle)
{
    tgl_quadric_t *q = quadric(vm, a[0].u);
    if (q && (I(1) < STYLE_POINT || I(1) > STYLE_SILHOUETTE)) tgl_trap(vm, "use GLU_FILL, GLU_LINE, GLU_SILHOUETTE or GLU_POINT");
    else if (q) q->style = I(1);
}
N(gluQuadricNormals)
{
    tgl_quadric_t *q = quadric(vm, a[0].u);
    if (q && (I(1) < 100000 || I(1) > 100002)) tgl_trap(vm, "use GLU_SMOOTH, GLU_FLAT or GLU_NONE");
    else if (q) q->normals = I(1) - 100000;
}
N(gluQuadricOrientation) { tgl_quadric_t *q = quadric(vm, a[0].u); if (q) q->inside = I(1) == 100021; }
N(gluQuadricTexture) { tgl_quadric_t *q = quadric(vm, a[0].u); if (q) q->tex = I(1) != 0; }
static bool from_quadric(tgl_vm_t *vm, u32 id, turn_t *t)
{
    const tgl_quadric_t *q = quadric(vm, id);
    if (q) *t = (turn_t){ .style = q->style, .normals = q->normals, .inside = q->inside, .tex = q->tex };
    return q != NULL;
}
N(gluSphere) { turn_t t; if (from_quadric(vm, a[0].u, &t)) sphere(vm, &t, F(1), I(2), I(3)); }
N(gluCylinder) { turn_t t; if (from_quadric(vm, a[0].u, &t)) band(vm, &t, F(2), F(3), F(1), 0, I(4), I(5)); }
static void disk(tgl_vm_t *vm, const tgl_cell_t *a, float start, float sweep)
{
    turn_t t;
    if (!from_quadric(vm, a[0].u, &t)) return;
    if (!(F(2) > 0) || F(1) < 0 || F(1) > F(2)) { tgl_trap(vm, "the radii must be 0 <= inner <= outer"); return; }
    t.disk = F(2);
    t.start = start;
    t.sweep = sweep;
    if (sweep < 0) { t.start += sweep; t.sweep = -sweep; }
    band(vm, &t, F(1), 0, F(2), 0, I(3), I(4));
}
N(gluDisk) { disk(vm, a, 0, 360); }
N(gluPartialDisk) { if (F(6) != 0) disk(vm, a, F(5), CZ_CLAMP(F(6), -360.f, 360.f)); }

/* ---- solids with flat faces: a face is the corners farthest along its normal ------------------- */
static void solid(tgl_vm_t *vm, const float (*v)[3], int nv, const float (*normal)[3], int nn, bool wire)
{
    for (int f = 0; f < nn && !vm->trapped; f++) {
        const float *n = normal[f], len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        float far = 0, angle[8], ax[3], ay[3], mid[3] = { 0, 0, 0 };
        int at[8], k = 0;
        for (int i = 0; i < nv; i++) far = CZ_MAX(far, v[i][0] * n[0] + v[i][1] * n[1] + v[i][2] * n[2]);
        for (int i = 0; i < nv && k < 8; i++)
            if (v[i][0] * n[0] + v[i][1] * n[1] + v[i][2] * n[2] > far * .999f) { at[k++] = i; for (int c = 0; c < 3; c++) mid[c] += v[i][c]; }
        for (int c = 0; c < 3; c++) { mid[c] /= (float)k; ax[c] = v[at[0]][c] - mid[c]; }
        ay[0] = n[1] * ax[2] - n[2] * ax[1]; ay[1] = n[2] * ax[0] - n[0] * ax[2]; ay[2] = n[0] * ax[1] - n[1] * ax[0];
        for (int i = 0; i < k; i++) {
            float x = 0, y = 0;
            for (int c = 0; c < 3; c++) { x += (v[at[i]][c] - mid[c]) * ax[c]; y += (v[at[i]][c] - mid[c]) * ay[c] / len; }
            angle[i] = i ? atan2f(y, x) : 0;
            if (angle[i] < 0) angle[i] += 2 * PI;
        }
        for (int i = 1; i < k; i++)             /* counter-clockwise          */
            for (int j = i; j > 0 && angle[j] < angle[j - 1]; j--) {
                const float t = angle[j]; angle[j] = angle[j - 1]; angle[j - 1] = t;
                const int s = at[j]; at[j] = at[j - 1]; at[j - 1] = s;
            }
        gl1_glBegin(vm, wire ? 2 : GL_TRIANGLE_FAN);
        gl1_glNormal(vm, n[0] / len, n[1] / len, n[2] / len);
        for (int i = 0; i < k && !vm->trapped; i++) gl1_glVertex(vm, v[at[i]][0], v[at[i]][1], v[at[i]][2]);
        if (!vm->trapped) gl1_glEnd(vm);
    }
}
static void box(tgl_vm_t *vm, float size, bool wire)
{
    float v[8][3];
    static const float n[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    if (!(size > 0)) { tgl_trap(vm, "the size must be above 0"); return; }
    for (int i = 0; i < 8; i++) for (int c = 0; c < 3; c++) v[i][c] = i >> c & 1 ? size / 2 : -size / 2;
    solid(vm, v, 8, n, 6, wire);
}
N(glutSolidCube) { box(vm, F(0), false); }
N(glutWireCube) { box(vm, F(0), true); }
static void tetra(tgl_vm_t *vm, bool wire)
{
    static const float v[4][3] = { { 1, 0, 0 }, { -.333333333f, .942809042f, 0 }, { -.333333333f, -.471404521f, .816496581f }, { -.333333333f, -.471404521f, -.816496581f } };
    float n[4][3];
    for (int i = 0; i < 4; i++) for (int c = 0; c < 3; c++) n[i][c] = -v[i][c];
    solid(vm, v, 4, n, 4, wire);
}
N(glutSolidTetrahedron) { tetra(vm, false); }
N(glutWireTetrahedron) { tetra(vm, true); }
static void corners(float (*v)[3]) { for (int i = 0; i < 8; i++) for (int c = 0; c < 3; c++) v[i][c] = i >> c & 1 ? 1 : -1; }
static void octa(tgl_vm_t *vm, bool wire)
{
    static const float v[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    float n[8][3];
    corners(n);
    solid(vm, v, 6, n, 8, wire);
}
N(glutSolidOctahedron) { octa(vm, false); }
N(glutWireOctahedron) { octa(vm, true); }
#define PHI 1.61803399f
static void dodeca(tgl_vm_t *vm, bool wire)
{
    float v[20][3] = { { 0 } }, n[12][3] = { { 0 } };
    corners(v);
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 4; i++) {
            const float a = i & 1 ? 1 : -1, b = i & 2 ? 1 : -1;
            v[8 + k * 4 + i][(k + 1) % 3] = a * PHI;
            v[8 + k * 4 + i][(k + 2) % 3] = b / PHI;
            n[k * 4 + i][(k + 1) % 3] = a;
            n[k * 4 + i][(k + 2) % 3] = b * PHI;
        }
    solid(vm, v, 20, n, 12, wire);
}
N(glutSolidDodecahedron) { dodeca(vm, false); }
N(glutWireDodecahedron) { dodeca(vm, true); }
static void icosa(tgl_vm_t *vm, bool wire)
{
    float v[12][3], n[20][3];
    int k = 0;
    for (int i = 0; i < 12; i++) {              /* a pole at +x, five around it, and the same from -x */
        const float an = (float)(i % 6 - 1) * (2 * PI / 5), s = i < 6 ? 1 : -1;
        v[i][0] = i % 6 ? s * .447213595f : s;
        v[i][1] = i % 6 ? s * .894427191f * cosf(an) : 0;
        v[i][2] = i % 6 ? s * .894427191f * sinf(an) : 0;
    }
    #define NEAR(a, b) (v[a][0] * v[b][0] + v[a][1] * v[b][1] + v[a][2] * v[b][2] > .4f)
    for (int a = 0; a < 12; a++) for (int b = a + 1; b < 12; b++) for (int c = b + 1; c < 12; c++)
        if (NEAR(a, b) && NEAR(b, c) && NEAR(a, c) && k < 20) { for (int i = 0; i < 3; i++) n[k][i] = v[a][i] + v[b][i] + v[c][i]; k++; }
    solid(vm, v, 12, n, k, wire);
}
N(glutSolidIcosahedron) { icosa(vm, false); }
N(glutWireIcosahedron) { icosa(vm, true); }

/* ---- the teapot ---------------------------------------------------------------------------------- */
#define PATCHES 32
#define GRID 8
typedef struct { float p[3], n[3]; } corner_t;
typedef struct tgl_teapot { corner_t v[PATCHES][GRID + 1][GRID + 1]; } teapot_t;
static void bernstein(float t, float *b, float *d)
{
    const float u = 1 - t;
    b[0] = u * u * u; b[1] = 3 * t * u * u; b[2] = 3 * t * t * u; b[3] = t * t * t;
    d[0] = -3 * u * u; d[1] = 3 * u * u - 6 * t * u; d[2] = 6 * t * u - 3 * t * t; d[3] = 3 * t * t;
}
static teapot_t *teapot_make(void)
{
    teapot_t *t = cz_malloc(sizeof(*t));
    if (!t) return NULL;
    int out = 0;
    for (int k = 0; k < 10; k++)
        for (int copy = 0; copy < (k < 6 ? 4 : 2); copy++, out++)
            for (int i = 0; i <= GRID; i++)
                for (int j = 0; j <= GRID; j++) {
                    float bu[4], du[4], bv[4], dv[4], p[3] = { 0, 0, 0 }, u[3] = { 0, 0, 0 }, v[3] = { 0, 0, 0 }, n[3];
                    bernstein((float)i / GRID, bu, du);
                    bernstein((float)j / GRID, bv, dv);
                    for (int r = 0; r < 4; r++)
                        for (int c = 0; c < 4; c++) {
                            const i16 *q = teapot_point[teapot_patch[k][r * 4 + c]];
                            for (int x = 0; x < 3; x++) {
                                const float w = (float)q[x] / 8000.f;
                                p[x] += w * bu[r] * bv[c]; u[x] += w * du[r] * bv[c]; v[x] += w * bu[r] * dv[c];
                            }
                        }
                    n[0] = u[1] * v[2] - u[2] * v[1]; n[1] = u[2] * v[0] - u[0] * v[2]; n[2] = u[0] * v[1] - u[1] * v[0];
                    float len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    if (len < 1e-5f) { n[0] = n[1] = 0; n[2] = p[2] > 1 ? 1 : -1; len = 1; }
                    /* outwards: this order of the patch's points gives it, or not */
                    for (int x = 0; x < 3; x++) n[x] /= len;
                    if (k >= 6 && copy) { p[1] = -p[1]; n[1] = -n[1]; }
                    if (k < 6) for (int q = 0; q < copy; q++) {
                        const float px = p[0], nx = n[0];
                        p[0] = -p[1]; p[1] = px; n[0] = -n[1]; n[1] = nx;
                    }
                    /* z up to y up, the size GLUT gives it */
                    t->v[out][i][j] = (corner_t){ { p[0] / 2, (p[2] - 1.5f) / 2, -p[1] / 2 }, { n[0], n[2], -n[1] } };
                }
    return t;
}
static void teapot(tgl_vm_t *vm, float size, bool wire)
{
    if (!L->teapot && !(L->teapot = teapot_make())) { tgl_trap(vm, "out of memory"); return; }
    const teapot_t *t = L->teapot;
    #define CORNER(i, j) do { const corner_t *q = &t->v[k][i][j]; gl1_glNormal(vm, q->n[0], q->n[1], q->n[2]); \
                              gl1_glVertex(vm, q->p[0] * size, q->p[1] * size, q->p[2] * size); } while (0)
    for (int k = 0; k < PATCHES; k++) {
        if (busy(vm)) return;
        if (wire) {
            for (int way = 0; way < 2; way++)
                for (int i = 0; i <= GRID; i++) {
                    gl1_glBegin(vm, 3);
                    for (int j = 0; j <= GRID && !vm->trapped; j++) { if (way) CORNER(j, i); else CORNER(i, j); }
                    if (vm->trapped) return;
                    gl1_glEnd(vm);
                }
            continue;
        }
        /* Which way round: programs set glFrontFace(GL_CW) for the original
         * teapot, whose faces turn that way, and others never do.  Both get
         * what they expect.  A mirrored patch turns the other way. */
        const bool ccw = RUN->gl1.s.poly.front == 0x0901, mirrored = k >= 24 && (k & 1);
        for (int i = 0; i < GRID; i++) {
            const int first = i + (ccw != mirrored), second = i + (ccw == mirrored);
            gl1_glBegin(vm, GL_TRIANGLE_STRIP);
            for (int j = 0; j <= GRID && !vm->trapped; j++) { CORNER(first, j); CORNER(second, j); }
            if (vm->trapped) return;
            gl1_glEnd(vm);
        }
    }
}
N(glutSolidTeapot) { teapot(vm, F(0), false); }
N(glutWireTeapot) { teapot(vm, F(0), true); }
void tgl_glut_close(tgl_run_t *r) { cz_free(r->glut.teapot); r->glut.teapot = NULL; }
