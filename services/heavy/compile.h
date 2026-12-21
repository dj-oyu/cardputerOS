/* The CZ_HEAVY_COMPILE workload (compile.c): private interface. */
#pragma once
#include <cz/types.h>

#define COMPILE_FILES     16            /* source files per package */
#define COMPILE_PKGS      16            /* packages at scale 1      */

typedef struct compile_mem compile_mem_t;

size_t compile_mem_size(int pkgs);
void   compile_init(void *mem, int pkgs);              /* writes the sources */
/* Units: every file, then every package (needs its files), then the program
 * (needs the packages).  core: whose arena to use. */
int    compile_units(int pkgs);
u32    compile_unit(void *mem, int pkgs, int i, int core);
int    compile_ndeps(int pkgs, int i);
int    compile_succs(int pkgs, int i, int *out);

/* For the host test. */
const char *compile_source(void *mem, int file, u32 *len);
void   compile_entry_name(int pkg, char out[32]);      /* called as f(pkg, 7) */
/* What that call returned in the last link; false if anything went wrong. */
bool   compile_value(void *mem, int pkgs, int pkg, u32 *value);
