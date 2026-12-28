/* Settings store extras (owner: fs/settings.c).  The core API
 * (cz_setting_get/get_int/set/set_int, cz_settings_save) is declared in
 * cz/services.h.  Storage: /sd/system/settings.ini, "key=value" lines;
 * "[section]" headers are accepted when reading (key -> "section.key").
 * Changes are kept in RAM and written back 2 s after the last change.     */
#pragma once
#include <cz/types.h>

#define CZ_SETTINGS_PATH     "/sd/system/settings.ini"
#define CZ_SETTING_KEY_MAX   64      /* incl. NUL */
#define CZ_SETTING_VALUE_MAX 256     /* incl. NUL */

int  cz_setting_unset(const char *key);
/* Enumerate: idx 0..; returns 1 and fills key/value, 0 past the end. */
int  cz_setting_at(int idx, const char **key, const char **value);
bool cz_settings_dirty(void);        /* unsaved changes pending */
/* Re-read the file; values changed in RAM since the last save win. */
int  cz_settings_reload(void);

/* The settings belong to the card they were loaded from (its CID, size and
 * volume serial number).  With another card in the slot they stay in RAM, and
 * cz_settings_save / _reload return -CZ_EPERM, so that card's settings.ini is
 * not overwritten.  adopt makes the present card the settings' own and writes
 * them there; a restart uses the settings of the card instead. */
int  cz_settings_adopt(void);
