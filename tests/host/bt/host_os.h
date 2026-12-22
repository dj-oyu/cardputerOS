#pragma once
#include <cz/types.h>
#include <cz/wireless.h>
#include "../../../drivers/bt/bt_internal.h"

extern int host_verbose, host_opens, host_closes, host_saves;
extern char host_last_notify[128];
extern const cz_hci_transport_t host_transport;
void host_init(void);
void host_advance(u32 ms);
void host_stall(u32 ms);          /* the radio sends nothing for this long: no credits come back */
void host_settings_clear(void);
extern int host_media_key, host_volume;   /* last bt_os_media / bt_os_volume, 0 / -1 none */
extern bt_media_status_t host_media;
int  host_run_hid_thread(void);           /* the same for "bt-hid" */
int  host_run_thread(void);               /* run the thread bt_os_thread was asked for; 0 none */
