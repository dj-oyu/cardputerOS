#pragma once
#include <cz/types.h>
#include <cz/wireless.h>

extern int host_verbose, host_opens, host_closes, host_saves;
extern char host_last_notify[128];
extern const cz_hci_transport_t host_transport;
void host_init(void);
void host_advance(u32 ms);
void host_stall(u32 ms);          /* the radio sends nothing for this long: no credits come back */
void host_settings_clear(void);
