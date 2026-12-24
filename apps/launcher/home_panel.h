#pragma once
#include <cz/gfx.h>

#define NAVY CZ_RGB(16,23,43)
#define ICE CZ_RGB(149,237,255)
#define SOFT CZ_RGB(199,215,241)
#define SKY CZ_RGB(18,31,75)
#define SMALL (&cz_font_6x8)
typedef struct {
    const char *date1, *clock, *secs, *ampm, *net;
    int bars, bat_pct;
    bool bat_chg, net_on;
} home_status_t;

void home_panel_init(void);
int home_panel_timeout(u64 now, int limit);
bool home_panel_update(const home_status_t *status, bool refresh);
