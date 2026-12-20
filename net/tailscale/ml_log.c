/* The runtime part of the ESP-IDF shims in net/tailscale/shim/: the log
 * level that esp_log_level_set() changes, shared by every MicroLink tag. */
#include "esp_log.h"

static int s_level = LOG_LOCAL_LEVEL;

int ml_log_level(void)
{
    return s_level;
}

void ml_log_level_set(int level)
{
    s_level = level;
}
