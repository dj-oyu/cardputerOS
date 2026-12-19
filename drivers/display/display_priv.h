/* Private glue between the display driver files (and the host unit tests). */
#pragma once
#include <cz/types.h>
#include <cz/hal.h>
#include <cz/display_lcd.h>

/* Backend init functions (registered with CZ_INIT in the kernel build,
 * called directly by tests/host/display). */
int cz_st7789_init(void);
int cz_pv_display_init(void);

/* Per-backend statistics providers used by cz_display_get_stats(). */
void cz_st7789_get_stats(cz_display_stats_t *st);
void cz_pv_display_get_stats(cz_display_stats_t *st);
bool cz_st7789_active(void);
bool cz_pv_display_active(void);
