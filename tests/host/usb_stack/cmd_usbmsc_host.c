/* services/usb/cmd_usbmsc.c, unmodified, built for the host: the kernel's
 * CZ_SHELL_CMD puts the command in an ELF section (".cz_shell_cmd.*"), which
 * Mach-O cannot express, so it is replaced by a plain object here.        */
#include <cz/tty.h>
#undef CZ_SHELL_CMD
#define CZ_SHELL_CMD(cmdname, helptext, func)                                 \
    int usbmsc_shell_cmd(cz_tty_t *t, int argc, char **argv);                 \
    int usbmsc_shell_cmd(cz_tty_t *t, int argc, char **argv) { return func(t, argc, argv); } \
    const cz_shell_cmd_t usbmsc_cmd_entry = { #cmdname, helptext, func, NULL }
#include "../../../services/usb/cmd_usbmsc.c"
