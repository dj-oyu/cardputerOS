/* drivers/usb/usbh/usbh_ecm.c, unmodified, built for the host: CZ_INIT puts
 * the init call in an ELF section, which Mach-O cannot express. */
#include <cz/kernel.h>
#undef CZ_INIT
#define CZ_INIT(fn, level) int (*const ecm_init_hook)(void) = fn
#include "../../../drivers/usb/usbh/usbh_ecm.c"
