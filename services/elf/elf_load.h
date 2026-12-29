/* ELF app loader core (owner: services/elf).  Portable: no I/O, no cache
 * maintenance, no kernel calls (tests/host/elf builds it with the host
 * compiler).  It takes a whole ELF file in memory and makes an image of it:
 * AArch64, ELF64 little endian, ET_DYN (position independent), the PT_LOAD
 * segments copied into one 4 KiB aligned block, relocations applied at once
 * (RELATIVE, ABS64, GLOB_DAT, JUMP_SLOT), undefined symbols bound through a
 * resolver.  The image is made in kernel memory (mem) for the address the app
 * will see it at (run): the caller maps the segments there with the
 * protections in seg[], never writable and executable at once. */
#pragma once
#include <cz/types.h>
#include <stddef.h>

/* ---- ELF64 (only what the loader needs) ----------------------------------- */
typedef struct {
    u8  e_ident[16];
    u16 e_type, e_machine;
    u32 e_version;
    u64 e_entry, e_phoff, e_shoff;
    u32 e_flags;
    u16 e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} elf64_ehdr_t;

typedef struct {
    u32 p_type, p_flags;
    u64 p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} elf64_phdr_t;

typedef struct {
    u32 sh_name, sh_type;
    u64 sh_flags, sh_addr, sh_offset, sh_size;
    u32 sh_link, sh_info;
    u64 sh_addralign, sh_entsize;
} elf64_shdr_t;

typedef struct {
    i64 d_tag;
    u64 d_val;
} elf64_dyn_t;

typedef struct {
    u32 st_name;
    u8  st_info, st_other;
    u16 st_shndx;
    u64 st_value, st_size;
} elf64_sym_t;

typedef struct {
    u64 r_offset, r_info;
    i64 r_addend;
} elf64_rela_t;

enum {
    ET_DYN = 3, EM_AARCH64 = 183,
    PT_LOAD = 1, PT_DYNAMIC = 2, PT_INTERP = 3, PT_TLS = 7,
    SHT_DYNSYM = 11,
    DT_NULL = 0, DT_NEEDED = 1, DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6,
    DT_RELA = 7, DT_RELASZ = 8, DT_RELAENT = 9, DT_STRSZ = 10, DT_SYMENT = 11,
    DT_INIT = 12, DT_FINI = 13, DT_PLTREL = 20, DT_JMPREL = 23,
    DT_INIT_ARRAY = 25, DT_FINI_ARRAY = 26, DT_INIT_ARRAYSZ = 27, DT_FINI_ARRAYSZ = 28,
    STB_WEAK = 2, SHN_UNDEF = 0, SHN_ABS = 0xfff1,
    R_AARCH64_NONE = 0, R_AARCH64_ABS64 = 257, R_AARCH64_GLOB_DAT = 1025,
    R_AARCH64_JUMP_SLOT = 1026, R_AARCH64_RELATIVE = 1027,
};

/* ---- the loader ------------------------------------------------------------- */
typedef const void *(*elf_resolve_fn)(const char *name, void *ctx);

typedef struct {
    elf_resolve_fn resolve;     /* undefined symbol -> address, NULL = missing */
    void *ctx;
    void *(*alloc)(size_t align, size_t size);   /* zeroed or not: the loader clears it */
    void  (*free)(void *p);
    /* where an image of size bytes will run (4 KiB aligned; 0 = refuse);
     * NULL: where it lies in memory */
    uintptr_t (*place)(void *ctx, size_t size);
} elf_env_t;

#define ELF_MAX_SEG 8
enum { ELF_X = 1, ELF_W = 2, ELF_R = 4 };          /* p_flags */

typedef struct {
    u8       *mem;              /* owned allocation (4 KiB aligned), excludes shared segments */
    size_t    size;             /* virtual image span, including gaps */
    uintptr_t base;             /* contiguous metadata at base + vaddr, borrowed for a clone */
    uintptr_t run;              /* address of the first page at runtime */
    struct {
        u32 off, size, prot;
        u8 *data;               /* backing pages, ELF_R | W | X */
        bool relocated, shared;
    } seg[ELF_MAX_SEG];
    int       nseg;
    u64       lo, hi;           /* vaddr span of the PT_LOAD segments */
    const elf64_sym_t *syms;    /* dynamic symbols (in the image) */
    u32       nsyms;
    u64       hash;             /* DT_HASH (vaddr), 0 = none */
    const char *strtab;
    u64       strsz;
    u64       init, fini, init_array, init_arraysz, fini_array, fini_arraysz;
    /* statistics for `elf info` */
    u32       nrela, nimports, nmissing;
    size_t    shared_bytes, private_bytes;
    struct { u64 va, size; } rela[2]; /* RELA and PLT records for the embedded library */
} elf_image_t;

/* Load file[0..len) into a new image.  On failure returns -CZ_E* with a
 * message in err (the first missing symbols are named) and frees what it
 * allocated.  The file buffer is not needed afterwards. */
int  elf_load(elf_image_t *im, const u8 *file, size_t len, const elf_env_t *env, char *err, size_t errlen);
/* Instantiate the trusted embedded library at a new address. The original
 * elf_load image must remain immutable and alive until all clones unload. */
int  elf_clone_library(elf_image_t *im, const elf_image_t *src, const elf_env_t *env, char *err, size_t errlen);
void elf_unload(elf_image_t *im, const elf_env_t *env);
/* A defined dynamic symbol of a loaded image (NULL if absent). */
void *elf_sym(const elf_image_t *im, const char *name);
/* Its address when the image runs (0 if absent). */
uintptr_t elf_sym_run(const elf_image_t *im, const char *name);

/* Read a defined dynamic symbol's bytes straight from the file, without
 * loading it (the launcher's scan): copies up to n bytes of its initial
 * contents into out.  Returns the symbol's size, or -CZ_E*. */
long elf_peek(const u8 *file, size_t len, const char *name, void *out, size_t n);
