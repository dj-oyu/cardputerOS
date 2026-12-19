/* USB mass storage gadget (owner: services/usb).
 *
 * Exports a HAL block device (normally "sd0", the whole SD card with its MBR)
 * to a PC over USB (Bulk-Only Transport, SCSI transparent command set).  The
 * PC then mounts the card's FAT partition like a USB stick.
 *
 * The caller (services/update / apps/usb) must make sure nothing else touches
 * the block device while it is exported: sync and cz_umount("/sd") before
 * cz_usb_msc_start(), and cz_mount() again only after cz_usb_msc_stop().
 */
#pragma once
#include <cz/types.h>

typedef enum {
    CZ_MSC_OFF = 0,         /* not started                                        */
    CZ_MSC_WAITING,         /* started, no host yet (cable / Slave switch?)       */
    CZ_MSC_CONNECTED,       /* host configured the device; medium available       */
    CZ_MSC_EJECTED,         /* host ejected the medium (START STOP UNIT LoEj) -
                               safe to stop and remount                           */
    CZ_MSC_DISCONNECTED,    /* host went away after being connected (cable out)  */
    CZ_MSC_ERROR,           /* the UDC failed to start                            */
} cz_msc_state_t;

typedef struct {
    cz_msc_state_t state;
    bool  read_only;
    bool  prevent_removal;  /* host holds PREVENT MEDIUM REMOVAL (it is mounted)  */
    bool  suspended;        /* bus suspended while connected: the PC is asleep, or
                               the cable was pulled on a board that cannot sense
                               VBUS.  The medium stays exported (the PC may still
                               have it mounted); data was synced.                 */
    int   speed;            /* CZ_USB_SPEED_*                                     */
    u64   blocks;           /* exported capacity, 512-byte blocks                 */
    u64   read_bytes, write_bytes;
    u32   commands, errors;
    u64   last_io_us;       /* cz_time_us() of the last READ/WRITE                */
    u32   state_seq;        /* ++ on every state change                           */
} cz_msc_info_t;

/* Start exporting blockdev ("sd0").  Powers the USB controller and connects.
 * 0, -CZ_ENODEV (no UDC / no such block device), -CZ_EBUSY (already running). */
int  cz_usb_msc_start(const char *blockdev, bool read_only);
/* Flush the block device, disconnect from the host and power USB down.  Safe
 * to call in any state. */
void cz_usb_msc_stop(void);
int  cz_usb_msc_info(cz_msc_info_t *out);
/* Block until the state differs from `seen` (state_seq) or timeout_ms passes
 * (-1 = forever).  Returns the new state_seq, or -CZ_ETIMEDOUT. */
int  cz_usb_msc_wait(u32 seen, int timeout_ms);
