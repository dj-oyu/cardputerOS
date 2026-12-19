/* Build identity of the running kernel.
 *
 * tools/build.py replaces the 16 zeros of this marker after every link (in
 * kernel8.elf and kernel8.img) with a random id, so every link has its own
 * id.  tools/mkupdate.py and the installer read the id back from an image by
 * looking for "CZBUILDID=" + 16 hex digits + NUL.  The updater uses it to
 * recognise the trial kernel after a tryboot reboot.                        */
#include <cz/kernel.h>
#include <cz/update.h>
#include <string.h>
#include "upd_core.h"

__attribute__((used, aligned(8))) const char cz_build_id_marker[27] = "CZBUILDID=0000000000000000";

const char *cz_build_id(void)
{
    static char id[17];
    if (!id[0]) {
        /* the compiler knows the initialiser: launder the pointer so it
         * really reads the (patched) bytes of the image */
        const char *p = cz_build_id_marker;
        __asm__("" : "+r"(p));
        memcpy(id, p + UPD_MARK_LEN, 16);
        id[16] = 0;
    }
    return id;
}

const char *cz_os_version(void)
{
    static char v[33];
    if (!v[0] && !upd_short_version(cz_version_string, v, sizeof(v)))
        strcpy(v, "?");
    return v;
}
