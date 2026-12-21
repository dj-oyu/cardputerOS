/* Scalable fonts: FreeType 2 (third_party/freetype) behind cz/vfont.h
 * (owner: gui/font).
 *
 * Faces live in /sd/system/fonts/ and are read into RAM on first use
 * (FT_New_Memory_Face), so rendering never waits for the card.  Rendered
 * glyphs (8-bit coverage, hinted by the TrueType v40 interpreter) go to a
 * hash cache of at most font.cache_kb KiB; when it is full it is emptied
 * and refills with what is drawn next, which for a UI is a small set.
 *
 * Stack: every FreeType call that sizes, hints or rasterises runs on a
 * private 48 KiB stack (ft_run, cz_call_on_stack): the gray rasteriser
 * alone keeps a 16 KiB cell pool on the stack, more than some drawing
 * threads have (term-render 8 KiB).  It runs in the calling thread and
 * FreeType never blocks, so with cooperative threads a glyph is rendered
 * from start to end without another thread in between, and a text draw
 * never gives up the CPU half way (the window it draws into cannot go away
 * meanwhile).  Opening a face reads a file (blocks) first: vf_mx keeps two
 * threads from opening the same face twice.
 */
#include <cz/vfont.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <cz/tty.h>
#include <cz/services.h>
#include <cz/utf8.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define TAG        "font"
#define FONT_DIR   "/sd/system/fonts"
#define MAX_FACES  8
#define HASH       2048
#define MAX_PX     400

struct cz_vfont {
    char path[96];
    char name[48];
    FT_Face face;
    char *data;
    size_t len;
    int px;                     /* size set on the face */
    u8 id;
};

typedef struct gent {
    struct gent *next;
    u32 cp;
    u16 px;
    u8 face;
    u16 w, h;
    i16 left, top;
    i32 adv64;
    u32 gi;
    u8 alpha[];
} gent_t;

static FT_Library lib;
static bool lib_failed;
static struct cz_vfont faces[MAX_FACES];
static int n_faces;
static cz_vfont_t *roles[CZ_VFONT_ROLES];
static bool role_tried[CZ_VFONT_ROLES];
static cz_mutex_t vf_mx = CZ_MUTEX_INIT(vf_mx);

static gent_t *buckets[HASH];

/* ---- the render stack ----------------------------------------------------- */
#define FT_STACK  (48 * 1024)
#define FT_FILL   0xA5A5A5A5u
static u32 *ft_stack;            /* FT_STACK bytes, filled with FT_FILL */
static bool ft_busy;
static bool ft_warned;

/* fn(arg) on the render stack, synchronously: FreeType never blocks, so
 * no other thread can come in between (cooperative scheduling) and a draw
 * call that needs a new glyph stays atomic for the windows it draws in.
 * false: not run (no memory, or re-entered). */
static bool ft_run(void (*fn)(void *), void *arg)
{
    if (!ft_stack) {
        ft_stack = cz_memalign(16, FT_STACK);
        if (!ft_stack)
            return false;
        for (unsigned i = 0; i < FT_STACK / 4; i++)
            ft_stack[i] = FT_FILL;
    }
    if (ft_busy) {
        if (!ft_warned)
            CZ_LOGW(TAG, "render stack busy (a FreeType call blocked?)");
        ft_warned = true;
        return false;
    }
    ft_busy = true;
    cz_call_on_stack(fn, arg, (u8 *)ft_stack + FT_STACK);
    ft_busy = false;
    if (ft_stack[0] != FT_FILL || ft_stack[1] != FT_FILL)
        cz_panic("font: render stack overflow");
    return true;
}

/* deepest use of the render stack so far, bytes */
static unsigned ft_stack_used(void)
{
    if (!ft_stack)
        return 0;
    unsigned i = 0;
    while (i < FT_STACK / 4 && ft_stack[i] == FT_FILL)
        i++;
    return FT_STACK - i * 4;
}
static size_t cache_bytes;
static u32 n_glyphs, hits, misses, flushes;

static const char *const role_file[CZ_VFONT_ROLES] = {
    "DejaVuSansMono.ttf", "DejaVuSans.ttf", "DejaVuSans-Bold.ttf", NULL,
};
static const char *const role_name[CZ_VFONT_ROLES] = { "mono", "sans", "sans-bold", "cjk" };

static void lib_init_job(void *unused)
{
    (void)unused;
    FT_Error e = FT_Init_FreeType(&lib);
    if (e)
        lib = NULL;
}

static bool lib_init(void)
{
    if (lib)
        return true;
    if (lib_failed)
        return false;
    ft_run(lib_init_job, NULL);
    FT_Error e = lib ? 0 : 1;
    if (e) {
        CZ_LOGW(TAG, "FreeType init failed: %d", e);
        lib_failed = true;
        return false;
    }
    FT_Int ma, mi, pa;
    FT_Library_Version(lib, &ma, &mi, &pa);
    CZ_LOGI(TAG, "FreeType %d.%d.%d", ma, mi, pa);
    return true;
}

/* ======================================================================
 * faces
 * ====================================================================== */
typedef struct {
    struct cz_vfont *f;
    char *data;
    size_t len;
    FT_Error err;
} open_job_t;

static void open_job(void *arg)
{
    open_job_t *j = arg;
    j->err = FT_New_Memory_Face(lib, (const FT_Byte *)j->data, (FT_Long)j->len, 0, &j->f->face);
    if (!j->err)
        FT_Select_Charmap(j->f->face, FT_ENCODING_UNICODE);
}

static cz_vfont_t *open_locked(const char *path)
{
    for (int i = 0; i < n_faces; i++)
        if (!strcmp(faces[i].path, path))
            return faces[i].face ? &faces[i] : NULL;
    if (n_faces >= MAX_FACES || !lib_init())
        return NULL;
    char *data = NULL;
    size_t len = 0;
    if (cz_read_file(path, &data, &len) != 0 || !data)
        return NULL;
    struct cz_vfont *f = &faces[n_faces];
    memset(f, 0, sizeof(*f));
    strlcpy(f->path, path, sizeof(f->path));
    open_job_t j = { f, data, len, 1 };
    ft_run(open_job, &j);
    FT_Error e = j.err;
    if (e) {
        CZ_LOGW(TAG, "%s: not a usable font (%d)", path, e);
        cz_free(data);
        f->face = NULL;
        n_faces++;                       /* remember the failure */
        return NULL;
    }
    f->data = data;
    f->len = len;
    f->id = (u8)n_faces;
    snprintf(f->name, sizeof(f->name), "%s%s%s", f->face->family_name ? f->face->family_name : "?",
             f->face->style_name ? " " : "", f->face->style_name ? f->face->style_name : "");
    n_faces++;
    CZ_LOGI(TAG, "%s: %s, %ld glyphs, %u KiB", path, f->name, (long)f->face->num_glyphs, (unsigned)(len / 1024));
    return f;
}

cz_vfont_t *cz_vfont_open(const char *path)
{
    if (!path)
        return NULL;
    cz_mutex_lock(&vf_mx);
    cz_vfont_t *f = open_locked(path);
    cz_mutex_unlock(&vf_mx);
    return f;
}

static bool font_ext(const char *n)
{
    size_t l = strlen(n);
    if (l < 5)
        return false;
    const char *e = n + l - 4;
    return !strcasecmp(e, ".ttf") || !strcasecmp(e, ".otf") || !strcasecmp(e, ".ttc");
}

/* the CJK face: font.cjk, else the first font in FONT_DIR that is not DejaVu */
static cz_vfont_t *find_cjk(void)
{
    char path[96];
    const char *set = cz_setting_get("font.cjk", "");
    if (set && set[0]) {
        if (set[0] == '/')
            strlcpy(path, set, sizeof(path));
        else
            snprintf(path, sizeof(path), "%s/%s", FONT_DIR, set);
        return open_locked(path);
    }
    cz_dir_t *d;
    if (cz_opendir(FONT_DIR, &d) != 0)
        return NULL;
    cz_dirent_t ent;
    cz_vfont_t *f = NULL;
    char best[64] = "";
    while (cz_readdir(d, &ent) == 1) {
        if (ent.is_dir || !font_ext(ent.name) || !strncasecmp(ent.name, "DejaVu", 6))
            continue;
        if (!best[0] || strcasecmp(ent.name, best) < 0)   /* the same choice every boot */
            strlcpy(best, ent.name, sizeof(best));
    }
    cz_closedir(d);
    if (best[0]) {
        snprintf(path, sizeof(path), "%s/%s", FONT_DIR, best);
        f = open_locked(path);
    }
    return f;
}

cz_vfont_t *cz_vfont_get(int role)
{
    if (role < 0 || role >= CZ_VFONT_ROLES)
        return NULL;
    if (roles[role])
        return roles[role];
    if (role_tried[role])
        return NULL;
    if (!cz_setting_get_int("font.vector", 1))
        return NULL;
    cz_mutex_lock(&vf_mx);
    if (!role_tried[role]) {
        cz_vfont_t *f = NULL;
        if (role == CZ_VFONT_CJK) {
            f = find_cjk();
        } else {
            char path[96];
            snprintf(path, sizeof(path), "%s/%s", FONT_DIR, role_file[role]);
            f = open_locked(path);
            if (!f && role == CZ_VFONT_SANS_BOLD) {          /* regular will do */
                snprintf(path, sizeof(path), "%s/%s", FONT_DIR, role_file[CZ_VFONT_SANS]);
                f = open_locked(path);
            }
        }
        roles[role] = f;
        role_tried[role] = true;
    }
    cz_mutex_unlock(&vf_mx);
    return roles[role];
}

/* the face at px; font thread only */
static bool set_px(cz_vfont_t *f, int px)
{
    if (f->px == px)
        return true;
    if (FT_Set_Pixel_Sizes(f->face, 0, (FT_UInt)px))      /* runs the 'prep' program */
        return false;
    f->px = px;
    return true;
}

typedef struct {
    cz_vfont_t *f;
    int px, a, d, l;
} metrics_job_t;

static void metrics_job(void *arg)
{
    metrics_job_t *j = arg;
    if (!set_px(j->f, j->px))
        return;
    const FT_Size_Metrics *m = &j->f->face->size->metrics;
    j->a = (int)((m->ascender + 63) >> 6);
    j->d = (int)((-m->descender + 63) >> 6);
    j->l = (int)((m->height + 63) >> 6);
}

void cz_vfont_metrics(cz_vfont_t *f, int px, int *ascent, int *descent, int *line_h)
{
    metrics_job_t j = { f, CZ_CLAMP(px, 1, MAX_PX), px, px / 4, px + px / 4 };
    if (f && f->face)
        ft_run(metrics_job, &j);
    if (ascent)
        *ascent = j.a;
    if (descent)
        *descent = j.d;
    if (line_h)
        *line_h = j.l;
}

/* ======================================================================
 * glyph cache
 * ====================================================================== */
static void cache_flush(void)
{
    for (int i = 0; i < HASH; i++) {
        gent_t *e = buckets[i];
        while (e) {
            gent_t *n = e->next;
            cz_free(e);
            e = n;
        }
        buckets[i] = NULL;
    }
    cache_bytes = 0;
    n_glyphs = 0;
    flushes++;
}

static size_t budget(void)
{
    int kb = cz_setting_get_int("font.cache_kb", 2048);
    return (size_t)CZ_CLAMP(kb, 256, 65536) * 1024;
}

typedef struct {
    cz_vfont_t *f;
    u32 cp;
    int px;
    gent_t *e;                  /* new entry, not in the cache yet */
} load_job_t;

/* size, hint, rasterise and copy out of the glyph slot in one go: no other
 * load can come in between */
static void load_job(void *arg)
{
    load_job_t *j = arg;
    cz_vfont_t *f = j->f;
    j->e = NULL;
    if (!set_px(f, j->px))
        return;
    FT_UInt gi = FT_Get_Char_Index(f->face, j->cp);
    if (FT_Load_Glyph(f->face, gi, FT_LOAD_DEFAULT | FT_LOAD_RENDER))
        return;
    FT_GlyphSlot s = f->face->glyph;
    const FT_Bitmap *b = &s->bitmap;
    int w = (int)b->width, rows = (int)b->rows;
    if (b->pixel_mode != FT_PIXEL_MODE_GRAY && b->pixel_mode != FT_PIXEL_MODE_MONO)
        w = rows = 0;                     /* colour bitmaps: not supported */
    gent_t *e = cz_malloc(sizeof(gent_t) + (size_t)w * (size_t)rows);
    if (!e)
        return;
    e->next = NULL;
    e->cp = j->cp;
    e->px = (u16)j->px;
    e->face = f->id;
    e->w = (u16)w;
    e->h = (u16)rows;
    e->left = (i16)s->bitmap_left;
    e->top = (i16)s->bitmap_top;
    e->adv64 = (i32)s->advance.x;
    e->gi = gi;
    for (int y = 0; y < rows; y++) {
        const u8 *src = b->buffer + (b->pitch >= 0 ? y * b->pitch : (rows - 1 - y) * -b->pitch);
        u8 *dst = e->alpha + y * w;
        if (b->pixel_mode == FT_PIXEL_MODE_GRAY) {
            if (b->num_grays == 256)
                memcpy(dst, src, (size_t)w);
            else
                for (int x = 0; x < w; x++)
                    dst[x] = (u8)(src[x] * 255 / (b->num_grays - 1));
        } else {
            for (int x = 0; x < w; x++)
                dst[x] = (src[x >> 3] & (0x80 >> (x & 7))) ? 255 : 0;
        }
    }
    j->e = e;
}

static gent_t *render(cz_vfont_t *f, u32 cp, int px)
{
    u32 h = (cp * 2654435761u) ^ ((u32)px * 40503u) ^ ((u32)f->id * 0x9E37u);
    h = (h ^ (h >> 15)) & (HASH - 1);
    for (gent_t *e = buckets[h]; e; e = e->next)
        if (e->cp == cp && e->px == px && e->face == f->id) {
            hits++;
            return e;
        }
    misses++;
    load_job_t j = { f, cp, px, NULL };
    ft_run(load_job, &j);
    gent_t *e = j.e;
    if (!e)
        return NULL;
    /* another thread may have rendered the same glyph meanwhile */
    for (gent_t *o = buckets[h]; o; o = o->next)
        if (o->cp == cp && o->px == px && o->face == f->id) {
            cz_free(e);
            return o;
        }
    size_t sz = sizeof(gent_t) + (size_t)e->w * e->h;
    if (cache_bytes + sz > budget())
        cache_flush();
    e->next = buckets[h];
    buckets[h] = e;
    cache_bytes += sz;
    n_glyphs++;
    return e;
}

bool cz_vfont_glyph(cz_vfont_t *f, u32 cp, int px, cz_vglyph_t *g)
{
    memset(g, 0, sizeof(*g));
    if (!f || !f->face || px <= 0)
        return false;
    gent_t *e = render(f, cp, CZ_MIN(px, MAX_PX));
    if (!e)
        return false;
    g->alpha = e->w && e->h ? e->alpha : NULL;
    g->w = e->w;
    g->h = e->h;
    g->left = e->left;
    g->top = e->top;
    g->adv64 = e->adv64;
    g->glyph_index = e->gi;
    return e->gi != 0;
}

i32 cz_vfont_advance64(cz_vfont_t *f, u32 cp, int px)
{
    cz_vglyph_t g;
    return cz_vfont_glyph(f, cp, px, &g) ? g.adv64 : 0;
}

bool cz_vfont_has(cz_vfont_t *f, u32 cp)
{
    return f && f->face && FT_Get_Char_Index(f->face, cp) != 0;
}

/* ======================================================================
 * shell: font [reload | test TEXT [PX]]
 * ====================================================================== */
static void forget_all(void *unused)
{
    (void)unused;
    cache_flush();
    for (int i = 0; i < n_faces; i++) {
        if (faces[i].face)
            FT_Done_Face(faces[i].face);
        cz_free(faces[i].data);
        memset(&faces[i], 0, sizeof(faces[i]));
    }
    n_faces = 0;
    memset(roles, 0, sizeof(roles));
    memset(role_tried, 0, sizeof(role_tried));
}

static int cmd_font(cz_tty_t *tty, int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "reload")) {
        /* glyph pointers handed out earlier die here: only from the shell,
         * which is not drawing (cooperative: no app is inside a draw call).
         * On the font thread, so no glyph job is half done. */
        cz_mutex_lock(&vf_mx);
        ft_run(forget_all, NULL);
        cz_mutex_unlock(&vf_mx);
        cz_tty_printf(tty, "fonts forgotten; they are opened again when used\n");
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "test")) {
        int px = argc > 3 ? atoi(argv[3]) : 16;
        cz_vfont_t *f = cz_vfont_get(CZ_VFONT_SANS);
        if (!f) {
            cz_tty_printf(tty, "no face for 'sans' (%s/%s)\n", FONT_DIR, role_file[CZ_VFONT_SANS]);
            return 1;
        }
        int a, d, l;
        cz_vfont_metrics(f, px, &a, &d, &l);
        u64 t0 = cz_time_us();
        i32 pen = 0;
        int n = 0;
        for (const char *p = argv[2]; *p;) {
            u32 cp = cz_utf8_next(&p);
            cz_vglyph_t g;
            cz_vfont_glyph(f, cp, px, &g);
            pen += g.adv64;
            n++;
        }
        u64 us = cz_time_us() - t0;
        cz_tty_printf(tty, "%d px: ascent %d, descent %d, line %d; %d glyphs, width %d px, %llu us\n", px, a, d, l,
                      n, (int)((pen + 63) >> 6), (unsigned long long)us);
        return 0;
    }
    if (argc > 1) {
        cz_tty_printf(tty, "usage: font [reload | test TEXT [PX]]\n");
        return 1;
    }
    cz_tty_printf(tty, "vector fonts %s (font.vector), directory %s\n",
                  cz_setting_get_int("font.vector", 1) ? "on" : "off", FONT_DIR);
    for (int r = 0; r < CZ_VFONT_ROLES; r++) {
        cz_vfont_t *f = roles[r];
        cz_tty_printf(tty, "  %-10s %s\n", role_name[r],
                      f ? f->name : role_tried[r] ? "(not installed)" : "(not opened yet)");
    }
    for (int i = 0; i < n_faces; i++)
        cz_tty_printf(tty, "  face %d: %s %s (%u KiB)\n", i, faces[i].path, faces[i].face ? "" : "(failed)",
                      (unsigned)(faces[i].len / 1024));
    cz_tty_printf(tty, "glyph cache: %u glyphs, %u KiB of %u KiB; %u hits, %u misses, %u flushes\n", n_glyphs,
                  (unsigned)(cache_bytes / 1024), (unsigned)(budget() / 1024), hits, misses, flushes);
    cz_tty_printf(tty, "render stack: %u of %u KiB used\n", (ft_stack_used() + 1023) / 1024, FT_STACK / 1024);
    return 0;
}
CZ_SHELL_CMD(font, "font [reload | test TEXT [PX]] - scalable fonts (FreeType): faces, glyph cache", cmd_font);
