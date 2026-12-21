/* USB serial console (owner: services/usb, acm.c).
 *
 * The device port (Cardputer Zero: USB switch on "Slave", right USB-C) shows
 * up on the PC as a CDC ACM serial port (macOS /dev/cu.usbmodem*, Linux
 * /dev/ttyACM*, Windows COMn) with a shell on it: opening the port (DTR on)
 * starts a session, closing it (DTR off) or unplugging ends it.  Reopening
 * always gives a fresh shell, even if a command of the previous session is
 * stuck (that command is left behind and its output dropped).
 *
 * Only one USB function runs at a time: starting the USB drive (mass
 * storage, cz_usb_msc_start) pauses the console, stopping the drive brings
 * it back.
 *
 * Setting usb.console=1 starts it at boot (default 0: the USB controller
 * stays powered off).  Shell: `usb console [on|off]`.                      */
#pragma once
#include <cz/types.h>

typedef struct {
    bool running;           /* controller started for the console              */
    bool paused;            /* the USB drive has the port for now              */
    bool configured;        /* a host configured the device                    */
    bool open;              /* a host program has the port open (DTR)          */
    int  speed;             /* CZ_USB_SPEED_*                                  */
    u32  baud;              /* line coding the host set (informational only)   */
    u32  sessions;          /* shell sessions started                          */
    u64  rx_bytes, tx_bytes;
    u32  tx_dropped;        /* output dropped: port closed or host not reading */
    u32  tx_restarts;       /* stalled IN transfers cancelled and sent again   */
} cz_usb_console_info_t;

int  cz_usb_console_start(void);     /* 0, -CZ_ENODEV (no USB device port), -CZ_EBUSY */
void cz_usb_console_stop(void);
int  cz_usb_console_info(cz_usb_console_info_t *out);
