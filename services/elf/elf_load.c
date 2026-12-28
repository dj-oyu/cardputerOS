/* ELF app loader core: see elf_load.h.  Every offset, size and index that
 * comes from the file is checked against the file or the image before use:
 * a damaged or hostile file gets an error, never a stray write. */
#include "elf_load.h"
#include <string.h>
#include <stdio.h>

#define PAGE      4096u
#define MAX_IMAGE (32u << 20)          /* no app needs more; keeps sizes sane */

static int fail(char *err, size_t n, int rc, const char *fmt, const char *a, unsigned long long b)
{
    if (err && n)
        snprintf(err, n, fmt, a, b);
    return rc;
}
#define FAIL(rc, fmt) return fail(err, errlen, rc, "%s" fmt, "", 0)
#define FAIL1(rc, fmt, v) return fail(err, errlen, rc, "%s" fmt, "", (unsigned long long)(v))

static bool in_file(size_t len, u64 off, u64 n)
{
    return off <= len && n <= len - off;
}

/* the ELF header and program headers, checked */
static int check_headers(const u8 *file, size_t len, const elf64_ehdr_t **eh_out, const elf64_phdr_t **ph_out,
                         char *err, size_t errlen)
{
    if (len < sizeof(elf64_ehdr_t) || memcmp(file, "\x7f" "ELF", 4) != 0)
        FAIL(-CZ_EINVAL, "not an ELF file");
    const elf64_ehdr_t *eh = (const elf64_ehdr_t *)file;
    if (eh->e_ident[4] != 2 || eh->e_ident[5] != 1)
        FAIL(-CZ_EINVAL, "not a 64-bit little-endian ELF");
    if (eh->e_machine != EM_AARCH64)
        FAIL1(-CZ_EINVAL, "built for machine %llu, not AArch64", eh->e_machine);
    if (eh->e_type != ET_DYN)
        FAIL1(-CZ_EINVAL, "ELF type %llu: an app must be position independent (ET_DYN, -shared -fPIC)", eh->e_type);
    if (eh->e_phentsize != sizeof(elf64_phdr_t) || !eh->e_phnum ||
        !in_file(len, eh->e_phoff, (u64)eh->e_phnum * sizeof(elf64_phdr_t)) || (eh->e_phoff & 7))
        FAIL(-CZ_EINVAL, "bad program headers");
    *eh_out = eh;
    *ph_out = (const elf64_phdr_t *)(file + eh->e_phoff);
    return 0;
}

/* vaddr -> file offset through the PT_LOAD segments (file-backed bytes only) */
static bool vaddr_to_off(const elf64_ehdr_t *eh, const elf64_phdr_t *ph, size_t len, u64 va, u64 n, u64 *off)
{
    for (int i = 0; i < eh->e_phnum; i++) {
        const elf64_phdr_t *p = &ph[i];
        if (p->p_type != PT_LOAD || va < p->p_vaddr || va - p->p_vaddr > p->p_filesz ||
            n > p->p_filesz - (va - p->p_vaddr))
            continue;
        u64 o = p->p_offset + (va - p->p_vaddr);
        if (!in_file(len, o, n))
            return false;
        *off = o;
        return true;
    }
    return false;
}

static bool in_image(const elf_image_t *im, u64 va, u64 n)
{
    return va >= im->lo && va <= im->hi && n <= im->hi - va;
}

static const char *sym_name(const elf_image_t *im, const elf64_sym_t *s)
{
    if (s->st_name >= im->strsz)
        return NULL;
    const char *p = im->strtab + s->st_name;
    if (!memchr(p, 0, (size_t)(im->strsz - s->st_name)))
        return NULL;
    return p;
}

/* symbol count: DT_HASH's nchain, else the SHT_DYNSYM section's size */
static u32 count_syms(const u8 *file, size_t len, const elf64_ehdr_t *eh, const elf64_phdr_t *ph, u64 hash)
{
    u64 off;
    u32 hdr[2];
    if (hash && vaddr_to_off(eh, ph, len, hash, 8, &off)) {
        memcpy(hdr, file + off, 8);
        return hdr[1];
    }
    if (eh->e_shentsize == sizeof(elf64_shdr_t) && eh->e_shnum &&
        in_file(len, eh->e_shoff, (u64)eh->e_shnum * sizeof(elf64_shdr_t)) && !(eh->e_shoff & 7)) {
        const elf64_shdr_t *sh = (const elf64_shdr_t *)(file + eh->e_shoff);
        for (int i = 0; i < eh->e_shnum; i++)
            if (sh[i].sh_type == SHT_DYNSYM && sh[i].sh_entsize == sizeof(elf64_sym_t))
                return (u32)(sh[i].sh_size / sizeof(elf64_sym_t));
    }
    return 0;
}

/* the dynamic section's entries we use */
typedef struct {
    u64 symtab, strtab, strsz, syment, hash;
    u64 rela, relasz, relaent, jmprel, pltrelsz, pltrel;
    u64 init, fini, init_array, init_arraysz, fini_array, fini_arraysz;
    u64 needed;                       /* strtab offset of the first DT_NEEDED + 1 */
} dyninfo_t;

static int read_dynamic(const elf64_dyn_t *d, size_t n, dyninfo_t *di)
{
    memset(di, 0, sizeof(*di));
    for (size_t i = 0; i < n && d[i].d_tag != DT_NULL; i++) {
        u64 v = d[i].d_val;
        switch (d[i].d_tag) {
        case DT_SYMTAB: di->symtab = v; break;
        case DT_STRTAB: di->strtab = v; break;
        case DT_STRSZ: di->strsz = v; break;
        case DT_SYMENT: di->syment = v; break;
        case DT_HASH: di->hash = v; break;
        case DT_RELA: di->rela = v; break;
        case DT_RELASZ: di->relasz = v; break;
        case DT_RELAENT: di->relaent = v; break;
        case DT_JMPREL: di->jmprel = v; break;
        case DT_PLTRELSZ: di->pltrelsz = v; break;
        case DT_PLTREL: di->pltrel = v; break;
        case DT_INIT: di->init = v; break;
        case DT_FINI: di->fini = v; break;
        case DT_INIT_ARRAY: di->init_array = v; break;
        case DT_INIT_ARRAYSZ: di->init_arraysz = v; break;
        case DT_FINI_ARRAY: di->fini_array = v; break;
        case DT_FINI_ARRAYSZ: di->fini_arraysz = v; break;
        case DT_NEEDED: if (!di->needed) di->needed = v + 1; break;
        default: break;
        }
    }
    return 0;
}

/* One range must fit in one mapped segment. A library instance can have
 * unrelated physical pages on opposite sides of a segment boundary. */
static int segment_for(const elf_image_t *im, u64 va, u64 size)
{
    if (in_image(im, va, size)) {
        u64 off = va - im->lo;
        for (int k = 0; k < im->nseg; k++)
            if (off >= im->seg[k].off && off + size <= im->seg[k].off + im->seg[k].size)
                return k;
    }
    return -1;
}

static int apply_relocs(elf_image_t *im, u64 va, u64 size, const elf_env_t *env, char *err, size_t errlen,
                        char *missing, size_t mlen)
{
    if (!size)
        return 0;
    if (size % sizeof(elf64_rela_t) || !in_image(im, va, size) || (va & 7))
        FAIL(-CZ_EINVAL, "bad relocation table");
    const elf64_rela_t *r = (const elf64_rela_t *)(im->base + va);
    const u64 bias = (u64)im->run - im->lo;
    for (u64 i = 0; i < size / sizeof(elf64_rela_t); i++) {
        u32 type = (u32)(r[i].r_info & 0xffffffffu), si = (u32)(r[i].r_info >> 32);
        u64 off = r[i].r_offset, val;
        if (type == R_AARCH64_NONE)
            continue;
        int k = segment_for(im, off, 8);
        if (k < 0 || im->seg[k].shared)
            FAIL1(-CZ_EINVAL, "relocation outside the image at 0x%llx", off);
        im->nrela++;
        switch (type) {
        case R_AARCH64_RELATIVE:
            val = bias + (u64)r[i].r_addend;
            break;
        case R_AARCH64_ABS64:
        case R_AARCH64_GLOB_DAT:
        case R_AARCH64_JUMP_SLOT: {
            if (si >= im->nsyms)
                FAIL1(-CZ_EINVAL, "relocation with bad symbol index %llu", si);
            const elf64_sym_t *s = &im->syms[si];
            u64 sv;
            if (s->st_shndx == SHN_ABS) {
                sv = s->st_value;
            } else if (s->st_shndx != SHN_UNDEF) {
                sv = bias + s->st_value;                    /* the app's own symbol */
            } else {
                const char *name = sym_name(im, s);
                if (!name)
                    FAIL(-CZ_EINVAL, "bad symbol name");
                const void *a = env->resolve ? env->resolve(name, env->ctx) : NULL;
                im->nimports++;
                if (!a && (s->st_info >> 4) != STB_WEAK) {
                    if (!im->nmissing++ || strlen(missing) + strlen(name) + 3 < mlen) {
                        if (missing[0])
                            strcat(missing, ", ");
                        strncat(missing, name, mlen - strlen(missing) - 1);
                    }
                    continue;                               /* report them all at the end */
                }
                sv = (u64)(uintptr_t)a;
            }
            val = sv + (u64)r[i].r_addend;
            break;
        }
        default:
            FAIL1(-CZ_EINVAL, "unsupported relocation type %llu (build with -fPIC -shared)", type);
        }
        im->seg[k].relocated = true;
        memcpy(im->seg[k].data + (off - im->lo - im->seg[k].off), &val, 8);
    }
    return 0;
}

static int relocate(elf_image_t *im, const elf_env_t *env, char *err, size_t errlen)
{
    char missing[160] = "";
    im->nrela = im->nimports = im->nmissing = 0;
    for (int j = 0; j < 2; ++j) {
        int rc = apply_relocs(im, im->rela[j].va, im->rela[j].size, env, err, errlen, missing, sizeof missing);
        if (rc < 0) return rc;
    }
    if (!im->nmissing) return 0;
    if (err && errlen)
        snprintf(err, errlen, "%u undefined symbol%s: %s", im->nmissing, im->nmissing > 1 ? "s" : "", missing);
    return -CZ_ENOENT;
}

int elf_load(elf_image_t *im, const u8 *file, size_t len, const elf_env_t *env, char *err, size_t errlen)
{
    memset(im, 0, sizeof(*im));
    if (err && errlen)
        err[0] = 0;
    const elf64_ehdr_t *eh;
    const elf64_phdr_t *ph;
    int rc = check_headers(file, len, &eh, &ph, err, errlen);
    if (rc < 0)
        return rc;

    /* span of the loadable segments */
    u64 lo = ~0ull, hi = 0;
    const elf64_phdr_t *dynp = NULL;
    int nload = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        const elf64_phdr_t *p = &ph[i];
        if (p->p_type == PT_TLS)
            FAIL(-CZ_EINVAL, "thread-local storage is not supported");
        if (p->p_type == PT_DYNAMIC)
            dynp = p;
        if (p->p_type != PT_LOAD || !p->p_memsz)
            continue;
        if (p->p_filesz > p->p_memsz || !in_file(len, p->p_offset, p->p_filesz) ||
            p->p_vaddr > MAX_IMAGE || p->p_memsz > MAX_IMAGE)
            FAIL(-CZ_EINVAL, "bad PT_LOAD segment");
        if (p->p_align > PAGE)
            FAIL1(-CZ_EINVAL, "segments aligned to %llu bytes (link with -z max-page-size=4096)", p->p_align);
        if (nload++ == ELF_MAX_SEG)
            FAIL(-CZ_EINVAL, "too many segments");
        if ((p->p_flags & (ELF_W | ELF_X)) == (ELF_W | ELF_X))
            FAIL(-CZ_EINVAL, "a segment is writable and executable");
        if (p->p_vaddr < lo)
            lo = p->p_vaddr;
        if (p->p_vaddr + p->p_memsz > hi)
            hi = p->p_vaddr + p->p_memsz;
    }
    if (hi <= lo)
        FAIL(-CZ_EINVAL, "no loadable segment");
    if (!dynp)
        FAIL(-CZ_EINVAL, "no dynamic section (link with -shared)");
    lo &= ~(u64)(PAGE - 1);              /* ADRP works on 4 KiB pages: keep the page offsets */
    if (hi - lo > MAX_IMAGE)
        FAIL(-CZ_EINVAL, "image too large");

    im->size = (size_t)CZ_ALIGN_UP(hi - lo, (u64)PAGE);
    for (int i = 0; i < eh->e_phnum; i++) {          /* protections are per page */
        const elf64_phdr_t *p = &ph[i];
        if (p->p_type != PT_LOAD || !p->p_memsz)
            continue;
        u32 a = (u32)((p->p_vaddr & ~(u64)(PAGE - 1)) - lo);
        u32 b = (u32)CZ_ALIGN_UP(p->p_vaddr + p->p_memsz - lo, (u64)PAGE);
        for (int k = 0; k < im->nseg; k++)
            if (a < im->seg[k].off + im->seg[k].size && im->seg[k].off < b)
                FAIL(-CZ_EINVAL, "segments share a page (link with -z max-page-size=4096)");
        im->seg[im->nseg].off = a;
        im->seg[im->nseg].size = b - a;
        im->seg[im->nseg++].prot = ELF_R | (p->p_flags & (ELF_W | ELF_X));
    }
    im->mem = env->alloc(PAGE, im->size);
    if (!im->mem)
        FAIL1(-CZ_ENOMEM, "out of memory (%llu bytes)", im->size);
    memset(im->mem, 0, im->size);
    im->private_bytes = im->size;
    for (int k = 0; k < im->nseg; ++k)
        im->seg[k].data = im->mem + im->seg[k].off;
    im->lo = lo;
    im->hi = hi;
    im->base = (uintptr_t)im->mem - (uintptr_t)lo;
    im->run = env->place ? env->place(env->ctx, im->size) : (uintptr_t)im->mem;
    if (!im->run) {
        rc = fail(err, errlen, -CZ_ENOMEM, "%sno room in the address space", "", 0);
        goto out;
    }
    for (int i = 0; i < eh->e_phnum; i++) {
        const elf64_phdr_t *p = &ph[i];
        if (p->p_type == PT_LOAD && p->p_filesz)
            memcpy((void *)(im->base + p->p_vaddr), file + p->p_offset, (size_t)p->p_filesz);
    }

    /* the dynamic section, from the image */
    if (!in_image(im, dynp->p_vaddr, dynp->p_memsz) || (dynp->p_vaddr & 7)) {
        rc = fail(err, errlen, -CZ_EINVAL, "%sbad dynamic section", "", 0);
        goto out;
    }
    dyninfo_t di;
    read_dynamic((const elf64_dyn_t *)(im->base + dynp->p_vaddr), (size_t)(dynp->p_memsz / sizeof(elf64_dyn_t)), &di);
    if (!di.symtab || !di.strtab || !in_image(im, di.strtab, di.strsz) ||
        (di.syment && di.syment != sizeof(elf64_sym_t)) || (di.symtab & 7)) {
        rc = fail(err, errlen, -CZ_EINVAL, "%sbad dynamic symbol table", "", 0);
        goto out;
    }
    im->strtab = (const char *)(im->base + di.strtab);
    im->strsz = di.strsz;
    if (di.needed) {
        const char *lib = di.needed - 1 < di.strsz ? im->strtab + di.needed - 1 : "?";
        rc = fail(err, errlen, -CZ_EINVAL, "needs the shared library %s (not supported: link it in)", lib, 0);
        goto out;
    }
    im->hash = di.hash;
    im->nsyms = count_syms(file, len, eh, ph, di.hash);
    if (!in_image(im, di.symtab, (u64)im->nsyms * sizeof(elf64_sym_t))) {
        rc = fail(err, errlen, -CZ_EINVAL, "%sbad dynamic symbol table", "", 0);
        goto out;
    }
    im->syms = (const elf64_sym_t *)(im->base + di.symtab);
    if ((di.rela && di.relaent && di.relaent != sizeof(elf64_rela_t)) || (di.jmprel && di.pltrel != DT_RELA)) {
        rc = fail(err, errlen, -CZ_EINVAL, "%sunsupported relocation table format", "", 0);
        goto out;
    }

    im->rela[0].va = di.rela;
    im->rela[0].size = di.relasz;
    im->rela[1].va = di.jmprel;
    im->rela[1].size = di.pltrelsz;
    rc = relocate(im, env, err, errlen);
    if (rc < 0)
        goto out;

    im->init = di.init;
    im->fini = di.fini;
    if ((di.init && !in_image(im, di.init, 4)) || (di.fini && !in_image(im, di.fini, 4)) ||
        (di.init_arraysz && !in_image(im, di.init_array, di.init_arraysz)) ||
        (di.fini_arraysz && !in_image(im, di.fini_array, di.fini_arraysz)) ||
        ((di.init_arraysz | di.fini_arraysz | di.init_array | di.fini_array) & 7)) {
        rc = fail(err, errlen, -CZ_EINVAL, "%sbad constructor table", "", 0);
        goto out;
    }
    im->init_array = di.init_array;
    im->init_arraysz = di.init_arraysz;
    im->fini_array = di.fini_array;
    im->fini_arraysz = di.fini_arraysz;
    return 0;
out:
    elf_unload(im, env);
    return rc;
}

int elf_clone_library(elf_image_t *im, const elf_image_t *src, const elf_env_t *env, char *err, size_t errlen)
{
    /* Borrow the immutable symbol, string and RELA tables. All supported
     * relocations have explicit addends, so replay replaces every fixup
     * in private pages regardless of the template's original load bias. */
    *im = *src;
    im->mem = NULL;
    im->private_bytes = im->shared_bytes = 0;
    im->run = env->place ? env->place(env->ctx, im->size) : 0;
    if (!im->run)
        FAIL(-CZ_ENOMEM, "no room in the address space");
    for (int k = 0; k < im->nseg; ++k) {
        bool share = !(im->seg[k].prot & ELF_W) && !im->seg[k].relocated;
        im->seg[k].shared = share;
        if (share) im->shared_bytes += im->seg[k].size;
        else im->private_bytes += im->seg[k].size;
    }
    if (im->private_bytes) {
        im->mem = env->alloc(PAGE, im->private_bytes);
        if (!im->mem)
            FAIL1(-CZ_ENOMEM, "out of memory (%llu bytes)", im->private_bytes);
        u8 *next = im->mem;
        for (int k = 0; k < im->nseg; ++k) {
            if (im->seg[k].shared) continue;
            memcpy(next, src->seg[k].data, im->seg[k].size);
            im->seg[k].data = next;
            next += im->seg[k].size;
        }
    }
    int rc = relocate(im, env, err, errlen);
    if (rc < 0) elf_unload(im, env);
    return rc;
}

void elf_unload(elf_image_t *im, const elf_env_t *env)
{
    if (im->mem)
        env->free(im->mem);
    memset(im, 0, sizeof(*im));
}

static const elf64_sym_t *sym_match(const elf_image_t *im, u32 i, const char *name)
{
    const elf64_sym_t *s = &im->syms[i];
    if (s->st_shndx == SHN_UNDEF)
        return NULL;
    const char *n = sym_name(im, s);
    return n && !strcmp(n, name) && in_image(im, s->st_value, s->st_size ? s->st_size : 1) ? s : NULL;
}

static const elf64_sym_t *sym_find(const elf_image_t *im, const char *name)
{
    /* the hash table (nbucket, nchain, buckets, chains), when it is sane */
    const u32 *h = (const u32 *)(im->base + im->hash);
    if (im->hash && !(im->hash & 3) && in_image(im, im->hash, 8) && h[0] && h[1] == im->nsyms &&
        in_image(im, im->hash, ((u64)h[0] + h[1] + 2) * 4)) {
        u32 v = 0;
        for (const u8 *p = (const u8 *)name; *p; p++) {
            v = (v << 4) + *p;
            u32 g = v & 0xf0000000u;
            v = (v ^ (g >> 24)) & ~g;
        }
        u32 i = h[2 + v % h[0]];
        for (u32 n = 0; i && i < im->nsyms && n < im->nsyms; n++) {
            const elf64_sym_t *s = sym_match(im, i, name);
            if (s)
                return s;
            i = h[2 + h[0] + i];
        }
        return NULL;
    }
    for (u32 i = 1; i < im->nsyms; i++) {
        const elf64_sym_t *s = sym_match(im, i, name);
        if (s)
            return s;
    }
    return NULL;
}

void *elf_sym(const elf_image_t *im, const char *name)
{
    const elf64_sym_t *s = sym_find(im, name);
    if (!s) return NULL;
    int k = segment_for(im, s->st_value, s->st_size ? s->st_size : 1);
    return k < 0 ? NULL : im->seg[k].data + (s->st_value - im->lo - im->seg[k].off);
}

uintptr_t elf_sym_run(const elf_image_t *im, const char *name)
{
    const elf64_sym_t *s = sym_find(im, name);
    return s ? im->run + (uintptr_t)(s->st_value - im->lo) : 0;
}

long elf_peek(const u8 *file, size_t len, const char *name, void *out, size_t n)
{
    const elf64_ehdr_t *eh;
    const elf64_phdr_t *ph;
    if (check_headers(file, len, &eh, &ph, NULL, 0) < 0)
        return -CZ_EINVAL;
    const elf64_phdr_t *dynp = NULL;
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_DYNAMIC)
            dynp = &ph[i];
    u64 off;
    if (!dynp || !in_file(len, dynp->p_offset, dynp->p_filesz) || (dynp->p_offset & 7))
        return -CZ_EINVAL;
    dyninfo_t di;
    read_dynamic((const elf64_dyn_t *)(file + dynp->p_offset), (size_t)(dynp->p_filesz / sizeof(elf64_dyn_t)), &di);
    u64 stroff;
    if (!di.symtab || !di.strtab || !vaddr_to_off(eh, ph, len, di.strtab, di.strsz, &stroff))
        return -CZ_EINVAL;
    u32 ns = count_syms(file, len, eh, ph, di.hash);
    if (!ns || !vaddr_to_off(eh, ph, len, di.symtab, (u64)ns * sizeof(elf64_sym_t), &off) || (off & 7))
        return -CZ_EINVAL;
    const elf64_sym_t *syms = (const elf64_sym_t *)(file + off);
    const char *str = (const char *)(file + stroff);
    size_t nl = strlen(name);
    for (u32 i = 1; i < ns; i++) {
        const elf64_sym_t *s = &syms[i];
        if (s->st_shndx == SHN_UNDEF || s->st_name >= di.strsz || di.strsz - s->st_name <= nl ||
            memcmp(str + s->st_name, name, nl + 1) != 0)
            continue;
        u64 sz = s->st_size, take = sz < n ? sz : n, so;
        if (take && !vaddr_to_off(eh, ph, len, s->st_value, take, &so))
            return -CZ_EINVAL;                          /* e.g. in .bss: no initial bytes */
        if (take)
            memcpy(out, file + so, (size_t)take);
        return (long)sz;
    }
    return -CZ_ENOENT;
}
