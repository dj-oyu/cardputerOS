/* ELF app fixture for the loader's host test (tests/host/elf): uses every
 * relocation the loader handles.  Built with tools/mkelfapp.py --no-check;
 * the test binds its imports to fake addresses, nothing of it runs. */
#include <cz/elfapp.h>
#include <cz/gfx.h>
#include <stdio.h>

extern void fixture_missing_ok(void) __attribute__((weak));   /* weak, unresolved: 0 */

static char buf[16];
static int calls;

__attribute__((visibility("default"))) void fixture_fn(void) { calls++; }
/* RELATIVE: pointers to the app's own code and data */
__attribute__((visibility("default"))) void (*const fixture_table[2])(void) = { fixture_fn, fixture_fn };
__attribute__((visibility("default"))) char *fixture_bufp = buf;
/* ABS64 / GLOB_DAT: a kernel data symbol */
__attribute__((visibility("default"))) const cz_font_t *fixture_font = &cz_font_6x8;
/* the weak one */
__attribute__((visibility("default"))) void (*fixture_weak)(void) = fixture_missing_ok;

__attribute__((constructor)) static void fixture_ctor(void) { calls += 10; }

static void fixture_main(void *arg)
{
    (void)arg;
    snprintf(buf, sizeof buf, "%d", calls);                 /* JUMP_SLOT */
    cz_gfx_fill_rect(0, 0, 1, 1, 0);
    if (fixture_missing_ok)
        fixture_missing_ok();
}

CZ_ELF_APP("fixture", .title = "Fixture", .glyph = 'F', .color = 0x1234, .order = 7, .main = fixture_main);
CZ_ELF_APP_ICON = { 0xF81F, 0x0001, 0x0002 };
