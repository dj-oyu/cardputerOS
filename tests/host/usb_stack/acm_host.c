/* services/usb/acm.c, unmodified, built for the host: CZ_INIT puts the boot
 * hook in an ELF section, which Mach-O cannot express.                    */
#include <cz/kernel.h>
#undef CZ_INIT
#define CZ_INIT(fn, level) int (*const acm_boot_hook)(void) = fn
#include "../../../services/usb/acm.c"
