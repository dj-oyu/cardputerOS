/* Settings app internals (owner: apps). */
#pragma once
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/services.h>
#include <cz/hal.h>
#include "appkit.h"

/* Each page: run until back (returns AK_BACK / AK_QUIT) + one-line summary
 * for the main menu. */
int  st_display_run(void);
void st_display_summary(char *out, size_t n);
int  st_wifi_run(void);
void st_wifi_summary(char *out, size_t n);
int  st_bt_run(void);
void st_bt_summary(char *out, size_t n);
/* Audio output, shared by the Bluetooth and Sound pages: the current one's
 * name, and the menu that changes it (AK_STAY / AK_QUIT). */
void st_audio_output_name(char *out, size_t n);
int  st_audio_output_pick(void);
int  st_keyboard_run(void);
void st_keyboard_summary(char *out, size_t n);
int  st_term_run(void);
void st_term_summary(char *out, size_t n);
#ifdef CZ_ZCLAW
void st_voice_row(ak_page_t *p, int id);
void st_voice_adjust(int dir);
int st_voice_menu(void);
#endif
int  st_sound_run(void);
void st_sound_summary(char *out, size_t n);
int  st_ssh_run(void);
void st_ssh_summary(char *out, size_t n);
int  st_power_run(void);
void st_power_summary(char *out, size_t n);
int  st_time_run(void);
void st_time_summary(char *out, size_t n);
int  st_storage_run(void);
void st_storage_summary(char *out, size_t n);
int  st_infer_run(void);                          /* ZClaw kernels only */
void st_infer_summary(char *out, size_t n);
int  st_update_run(void);
void st_update_summary(char *out, size_t n);
int  st_perms_run(void);
void st_perms_summary(char *out, size_t n);
int  st_about_run(void);
void st_about_summary(char *out, size_t n);

/* Choice helper: options with integer values. */
typedef struct {
    int value;
    const char *label;
} st_opt_t;
int  st_opt_index(const st_opt_t *o, int n, int value);       /* nearest >= or last */
int  st_opt_step(const st_opt_t *o, int n, int value, int dir); /* next value */
int  st_opt_menu(const char *title, const st_opt_t *o, int n, int value);  /* -> value or INT_MIN */

/* Settings persistence helpers (save debounced by the store). */
void st_set_int(const char *key, int v);
void st_set_str(const char *key, const char *v);

#define ST_HINT_LIST   "Enter: select   </>: change   Esc: back"
#define ST_HINT_NAV    "Enter: open   Esc: back"
