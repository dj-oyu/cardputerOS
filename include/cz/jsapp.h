#pragma once
#include <cz/ui.h>

/* SD launcher entries borrow the module's registry until the next scan.
 * Only the foreground launcher calls scan. No user code runs during it. */
int cz_jsapp_scan(const cz_app_t **out, int capacity);
int cz_jsapp_launch(const char *path);
int cz_jsapp_install(const char *source_path, const char *data, size_t length);
