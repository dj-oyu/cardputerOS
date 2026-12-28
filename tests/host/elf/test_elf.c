/* Host test of the ELF app loader core (services/elf/elf_load.c) on a real
 * AArch64 ELF app (fixture.c, built by run.sh with the cross compiler):
 * descriptor and icon read from the file, relocations, missing symbols,
 * damaged files, out of memory, and random corruption under ASan. */
#include "elf_load.h"
#include <cz/elfapp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c, ...)                                                        \
    do {                                                                     \
        checks++;                                                            \
        if (!(c)) {                                                          \
            failures++;                                                      \
            printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c);              \
            printf(__VA_ARGS__);                                             \
            printf("\n");                                                    \
        }                                                                    \
    } while (0)

/* fake kernel: name -> address */
static const char *const known[] = { "snprintf", "cz_gfx_fill_rect", "cz_font_6x8" };
static const char *refuse;            /* this one is "missing" */
static int resolved;

static const void *resolve(const char *name, void *ctx)
{
    (void)ctx;
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
        if (!strcmp(name, known[i]) && (!refuse || strcmp(name, refuse))) {
            resolved++;
            return (const void *)(uintptr_t)(0x10000 + 0x100 * i);
        }
    return NULL;
}
static uintptr_t fake(const char *name)
{
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
        if (!strcmp(name, known[i]))
            return 0x10000 + 0x100 * i;
    return 0;
}

static int allocs, frees;
static bool fail_alloc;
static void *t_alloc(size_t align, size_t size)
{
    if (fail_alloc)
        return NULL;
    void *p = NULL;
    if (posix_memalign(&p, align, size))
        return NULL;
    memset(p, 0xA5, size);             /* the loader must clear it */
    allocs++;
    return p;
}
static void t_free(void *p)
{
    frees++;
    free(p);
}
static const elf_env_t env = { resolve, NULL, t_alloc, t_free, NULL };
/* an image that runs elsewhere than it lies in memory */
#define RUN 0x100200000ull
static uintptr_t t_place(void *ctx, size_t size) { (void)ctx; return size < 0x100000 ? RUN : 0; }
static uintptr_t t_nowhere(void *ctx, size_t size) { (void)ctx; (void)size; return 0; }
static const elf_env_t env_run = { resolve, NULL, t_alloc, t_free, t_place };
static const elf_env_t env_nowhere = { resolve, NULL, t_alloc, t_free, t_nowhere };

static u8 *file;
static size_t flen;

static u8 *copy(void)
{
    u8 *c = malloc(flen);
    memcpy(c, file, flen);
    return c;
}

static int load_copy(u8 *c, size_t len, char *err, size_t n)
{
    elf_image_t im;
    int r = elf_load(&im, c, len, &env, err, n);
    if (r == 0)
        elf_unload(&im, &env);
    return r;
}

static void test_peek(void)
{
    cz_elf_app_info_t info;
    long n = elf_peek(file, flen, "cz_app_info", &info, sizeof info);
    CHECK(n == sizeof info, "peek size %ld", n);
    CHECK(info.magic == CZ_ELF_APP_MAGIC && info.abi == CZ_ELF_ABI, "magic %x abi %u", info.magic, info.abi);
    CHECK(!strcmp(info.id, "fixture") && !strcmp(info.title, "Fixture"), "id %s title %s", info.id, info.title);
    CHECK(info.glyph == 'F' && info.color == 0x1234 && info.order == 7, "fields");
    u16 icon[32 * 32];
    n = elf_peek(file, flen, "cz_app_icon", icon, sizeof icon);
    CHECK(n == sizeof icon && icon[0] == 0xF81F && icon[1] == 1 && icon[2] == 2 && icon[3] == 0, "icon %ld", n);
    CHECK(elf_peek(file, flen, "no_such_symbol", icon, 4) == -CZ_ENOENT, "absent symbol");
    CHECK(elf_peek(file, 64, "cz_app_info", &info, sizeof info) < 0, "truncated peek");
}

static void test_load(void)
{
    char err[200];
    elf_image_t im;
    resolved = 0;
    int a0 = allocs, f0 = frees;
    int r = elf_load(&im, file, flen, &env, err, sizeof err);
    CHECK(r == 0, "load: %d %s", r, err);
    if (r)
        return;
    CHECK(((uintptr_t)im.mem & 4095) == 0, "image not page aligned");
    CHECK(im.nimports >= 3 && resolved >= 3, "imports %u resolved %d", im.nimports, resolved);
    const cz_elf_app_info_t *info = elf_sym(&im, "cz_app_info");
    CHECK(info && info->magic == CZ_ELF_APP_MAGIC, "cz_app_info in the image");
    uintptr_t lo = (uintptr_t)im.mem, hi = lo + im.size;
    CHECK(info && (uintptr_t)info->main >= lo && (uintptr_t)info->main < hi, "main relocated into the image");
    void *fn = elf_sym(&im, "fixture_fn");
    void *const *table = elf_sym(&im, "fixture_table");
    CHECK(fn && table && table[0] == fn && table[1] == fn, "RELATIVE: %p %p", table ? table[0] : NULL, fn);
    char **bufp = elf_sym(&im, "fixture_bufp");
    CHECK(bufp && (uintptr_t)*bufp >= lo && (uintptr_t)*bufp < hi, "pointer to .bss");
    const void **font = elf_sym(&im, "fixture_font");
    CHECK(font && (uintptr_t)*font == fake("cz_font_6x8"), "kernel data symbol: %p", font ? *font : NULL);
    void **weak = elf_sym(&im, "fixture_weak");
    CHECK(weak && *weak == NULL, "weak unresolved symbol is 0");
    CHECK(elf_sym(&im, "no_such_symbol") == NULL, "elf_sym of an absent name");
    CHECK(im.init_arraysz >= 8, "constructor table %llu", (unsigned long long)im.init_arraysz);
    /* every JUMP_SLOT in the image now holds a fake kernel address: find snprintf's */
    bool found = false;
    for (u8 *p = im.mem; p + 8 <= im.mem + im.size; p += 8) {
        u64 v;
        memcpy(&v, p, 8);
        if (v == fake("snprintf"))
            found = true;
    }
    CHECK(found, "snprintf bound in the GOT");
    elf_unload(&im, &env);
    CHECK(allocs - a0 == 1 && frees - f0 == 1, "one allocation, freed (%d/%d)", allocs - a0, frees - f0);
}

static uintptr_t choose_mapping(void *ctx, size_t size) { (void)size; return *(uintptr_t *)ctx; }

static void test_shared_library(bool fixture)
{
    char err[200];
    int live = allocs - frees;
    elf_image_t src = {0}, a = {0}, b = {0}, full = {0};
    uintptr_t run = RUN;
    elf_env_t e = { resolve, &run, t_alloc, t_free, choose_mapping };
    const char *fn = fixture ? "fixture_fn" : "cz__ustart";
    if (elf_load(&src, file, flen, &env, err, sizeof err) < 0 ||
        elf_clone_library(&a, &src, &e, err, sizeof err) < 0)
        goto failed;
    run += 0x300000;
    if (elf_clone_library(&b, &src, &e, err, sizeof err) < 0 ||
        elf_load(&full, file, flen, &e, err, sizeof err) < 0)
        goto failed;
    printf("%s: shared=%zu private=%zu bytes, %u relocations\n",
           fixture ? "fixture" : "libcz", a.shared_bytes, a.private_bytes, a.nrela);
    CHECK(a.run != b.run && b.run == full.run, "independent load addresses");
    CHECK(a.shared_bytes && a.private_bytes && a.private_bytes < src.size, "shared=%zu private=%zu",
          a.shared_bytes, a.private_bytes);
    CHECK(elf_sym(&a, fn) == elf_sym(&b, fn) && elf_sym_run(&a, fn) != elf_sym_run(&b, fn),
          "shared code at distinct addresses");
    for (int i = 0; i < src.nseg; ++i) {
        bool shared = !(src.seg[i].prot & ELF_W) && !src.seg[i].relocated;
        CHECK(a.seg[i].shared == shared && b.seg[i].shared == shared, "permissions on %d", i);
        CHECK((a.seg[i].data == b.seg[i].data) == shared &&
              (a.seg[i].data == src.seg[i].data) == shared, "backing of segment %d", i);
        CHECK(!memcmp(b.seg[i].data, full.seg[i].data, b.seg[i].size), "relocations in segment %d", i);
    }
    if (fixture) {
        char **ap = elf_sym(&a, "fixture_bufp"), **bp = elf_sym(&b, "fixture_bufp");
        CHECK(ap && bp && (uintptr_t)*ap - a.run == (uintptr_t)*bp - b.run, "private data pointers");
        if (ap) *ap = NULL;
    }
    elf_unload(&a, &e);
    for (int i = 0; i < b.nseg; ++i)
        CHECK(!memcmp(b.seg[i].data, full.seg[i].data, b.seg[i].size), "other instance remains intact");
    elf_unload(&b, &e);
    elf_unload(&full, &e);
    fail_alloc = true;
    CHECK(elf_clone_library(&a, &src, &e, err, sizeof err) == -CZ_ENOMEM && !a.mem, "allocation failure");
    fail_alloc = false;
    if (fixture) {
        refuse = "snprintf";
        CHECK(elf_clone_library(&a, &src, &e, err, sizeof err) == -CZ_ENOENT && !a.mem, "binding failure");
        refuse = NULL;
    }
    CHECK(elf_clone_library(&a, &src, &env_nowhere, err, sizeof err) == -CZ_ENOMEM && !a.mem, "no address");
    CHECK(elf_sym(&src, fn), "template still available");
    elf_unload(&src, &env);
    CHECK(allocs - frees == live, "no private pages leaked");
    return;
failed:
    CHECK(false, "loading shared library: %s", err);
    elf_unload(&a, &e);
    elf_unload(&b, &e);
    elf_unload(&full, &e);
    elf_unload(&src, &env);
}

static void test_place(void)
{
    char err[200];
    elf_image_t im;
    int r = elf_load(&im, file, flen, &env_run, err, sizeof err);
    CHECK(r == 0, "load: %d %s", r, err);
    if (r)
        return;
    const cz_elf_app_info_t *info = elf_sym(&im, "cz_app_info");
    CHECK(im.run == RUN && info && (uintptr_t)info->main >= RUN && (uintptr_t)info->main < RUN + im.size,
          "pointers are for the run address");
    CHECK(elf_sym_run(&im, "cz_app_info") == RUN + (uintptr_t)((const u8 *)info - im.mem), "elf_sym_run");
    CHECK(elf_sym_run(&im, "no_such_symbol") == 0, "elf_sym_run of an absent name");
    int x = 0, w = 0;
    size_t end = 0;
    for (int i = 0; i < im.nseg; i++) {
        CHECK((im.seg[i].prot & (ELF_W | ELF_X)) != (ELF_W | ELF_X), "segment %d is W+X", i);
        CHECK(!(im.seg[i].off & 4095) && !(im.seg[i].size & 4095) && im.seg[i].off >= end, "segment %d pages", i);
        end = (size_t)im.seg[i].off + im.seg[i].size;
        x += !!(im.seg[i].prot & ELF_X);
        w += !!(im.seg[i].prot & ELF_W);
    }
    CHECK(x == 1 && w >= 1 && end <= ((im.size + 4095) & ~4095ull), "%d code, %d data segments", x, w);
    elf_unload(&im, &env_run);
    int a0 = allocs, f0 = frees;
    CHECK(elf_load(&im, file, flen, &env_nowhere, err, sizeof err) < 0, "no room in the address space");
    CHECK(allocs - a0 == frees - f0 && !im.mem, "freed after the failure");

    /* all segments writable and executable */
    u8 *c = copy();
    elf64_phdr_t *ph = (elf64_phdr_t *)(c + ((elf64_ehdr_t *)c)->e_phoff);
    for (int i = 0; i < ((elf64_ehdr_t *)c)->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD)
            ph[i].p_flags = ELF_R | ELF_W | ELF_X;
    CHECK(load_copy(c, flen, err, sizeof err) < 0, "W+X segment taken");
    free(c);
}

static void test_missing(void)
{
    char err[200];
    refuse = "snprintf";
    int f0 = frees, a0 = allocs;
    int r = load_copy(file, flen, err, sizeof err);
    refuse = NULL;
    CHECK(r == -CZ_ENOENT && strstr(err, "snprintf") && strstr(err, "undefined"), "missing: %d %s", r, err);
    CHECK(allocs - a0 == frees - f0, "freed after the failure");
}

static void test_damaged(void)
{
    char err[200];
    u8 *c;
    const elf64_ehdr_t *eh = (const elf64_ehdr_t *)file;

    c = copy(); c[1] = 'X';
    CHECK(load_copy(c, flen, err, sizeof err) == -CZ_EINVAL && strstr(err, "not an ELF"), "magic: %s", err);
    free(c);
    c = copy(); ((elf64_ehdr_t *)c)->e_machine = 62;
    CHECK(load_copy(c, flen, err, sizeof err) < 0 && strstr(err, "AArch64"), "machine: %s", err);
    free(c);
    c = copy(); ((elf64_ehdr_t *)c)->e_type = 2;
    CHECK(load_copy(c, flen, err, sizeof err) < 0 && strstr(err, "position independent"), "ET_EXEC: %s", err);
    free(c);
    c = copy(); ((elf64_ehdr_t *)c)->e_phoff = flen - 8;
    CHECK(load_copy(c, flen, err, sizeof err) < 0, "phoff past the end");
    free(c);
    CHECK(load_copy(file, 100, err, sizeof err) < 0, "truncated: %s", err);
    CHECK(load_copy(file, 10, err, sizeof err) < 0, "tiny");

    /* a segment aligned to 64 KiB (the toolchain default without -z max-page-size) */
    c = copy();
    elf64_phdr_t *ph = (elf64_phdr_t *)(c + eh->e_phoff);
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD)
            ph[i].p_align = 0x10000;
    CHECK(load_copy(c, flen, err, sizeof err) < 0 && strstr(err, "max-page-size"), "align: %s", err);
    free(c);

    /* relocation tables: an unsupported type, an offset outside the image */
    elf_image_t im;
    CHECK(elf_load(&im, file, flen, &env, err, sizeof err) == 0, "load for offsets");
    u64 rela = 0, relasz = 0;
    const elf64_phdr_t *dp = NULL;
    ph = (elf64_phdr_t *)(file + eh->e_phoff);
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_DYNAMIC)
            dp = &ph[i];
    for (const elf64_dyn_t *d = (const elf64_dyn_t *)(file + dp->p_offset); d->d_tag != DT_NULL; d++) {
        if (d->d_tag == DT_RELA)
            rela = d->d_val;
        if (d->d_tag == DT_RELASZ)
            relasz = d->d_val;
    }
    elf_unload(&im, &env);
    CHECK(rela && relasz >= sizeof(elf64_rela_t), "the fixture has .rela.dyn");
    u64 off = 0;
    for (int i = 0; i < eh->e_phnum; i++)          /* .rela.dyn lives in the first segment */
        if (ph[i].p_type == PT_LOAD && rela >= ph[i].p_vaddr && rela < ph[i].p_vaddr + ph[i].p_filesz)
            off = ph[i].p_offset + (rela - ph[i].p_vaddr);
    CHECK(off, "rela in the file");
    c = copy();
    elf64_rela_t *r0 = (elf64_rela_t *)(c + off);
    r0->r_info = (r0->r_info & ~0xffffffffull) | 1024;      /* R_AARCH64_COPY */
    CHECK(load_copy(c, flen, err, sizeof err) < 0 && strstr(err, "unsupported relocation"), "type: %s", err);
    free(c);
    c = copy();
    r0 = (elf64_rela_t *)(c + off);
    r0->r_offset = 0x7fffff0;
    CHECK(load_copy(c, flen, err, sizeof err) < 0 && strstr(err, "outside"), "offset: %s", err);
    free(c);
    c = copy();
    r0 = (elf64_rela_t *)(c + off);
    r0->r_info = ((u64)0xffffff << 32) | R_AARCH64_GLOB_DAT;
    CHECK(load_copy(c, flen, err, sizeof err) < 0 && strstr(err, "symbol index"), "index: %s", err);
    free(c);

    fail_alloc = true;
    CHECK(load_copy(file, flen, err, sizeof err) == -CZ_ENOMEM, "out of memory: %s", err);
    fail_alloc = false;
}

/* random bit flips: the loader may refuse, but never read or write out of
 * bounds (ASan watches) and never leaks */
static void test_fuzz(void)
{
    char err[200];
    unsigned seed = 12345, ok = 0, refused = 0;
    int a0 = allocs, f0 = frees;
    for (int it = 0; it < 4000; it++) {
        u8 *c = copy();
        int flips = 1 + (it % 8);
        for (int k = 0; k < flips; k++) {
            seed = seed * 1103515245u + 12345u;
            size_t pos = (seed >> 8) % (it % 3 ? 1024 : flen);   /* mostly the headers */
            c[pos] ^= (u8)(1u << ((seed >> 4) & 7));
        }
        if (load_copy(c, flen, err, sizeof err) == 0)
            ok++;
        else
            refused++;
        cz_elf_app_info_t info;
        elf_peek(c, flen, "cz_app_info", &info, sizeof info);
        free(c);
    }
    CHECK(allocs - a0 == frees - f0, "fuzz leaks (%d allocs, %d frees)", allocs - a0, frees - f0);
    printf("fuzz: 4000 damaged copies, %u loaded, %u refused\n", ok, refused);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s fixture.elf\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 2;
    }
    fseek(f, 0, SEEK_END);
    flen = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    file = malloc(flen);
    if (fread(file, 1, flen, f) != flen)
        return 2;
    fclose(f);
    if (argc == 3 && !strcmp(argv[2], "--library")) {
        test_shared_library(false);
        free(file);
        return failures ? 1 : 0;
    }
    test_peek();
    test_load();
    test_shared_library(true);
    test_place();
    test_missing();
    test_damaged();
    test_fuzz();
    printf("elf: %d checks, %d failures\n", checks, failures);
    free(file);
    return failures ? 1 : 0;
}
