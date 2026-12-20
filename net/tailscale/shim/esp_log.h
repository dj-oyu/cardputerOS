/* ESP-IDF logging mapped onto CardputerOS logging (net/tailscale shim).
 *
 * The vendored MicroLink / wireguard-lwip sources call ESP_LOG*, read
 * LOG_LOCAL_LEVEL and ask esp_log_level_get()/set() per tag. This shim keeps
 * those calls with the same meaning, using cz_log() and one runtime level. */
#pragma once

#include "cz/kernel.h"

typedef enum {
    ESP_LOG_NONE = 0,
    ESP_LOG_ERROR,
    ESP_LOG_WARN,
    ESP_LOG_INFO,
    ESP_LOG_DEBUG,
    ESP_LOG_VERBOSE,
} esp_log_level_t;

/* Compile-time floor: Verbose is compiled out unless the build asks for it,
 * exactly like ESP-IDF's LOG_LOCAL_LEVEL. */
#if defined(CONFIG_ML_LOG_LEVEL_VERBOSE)
#define LOG_LOCAL_LEVEL ESP_LOG_VERBOSE
#else
#define LOG_LOCAL_LEVEL ESP_LOG_INFO
#endif

/* Runtime level for the Tailscale tags; esp_log_level_set() lowers it. */
int  ml_log_level(void);
void ml_log_level_set(int level);

/* Levels are compared as plain ints: CZ_LOG_* (kernel.h) and esp_log_level_t
 * are different anonymous enums, so -Wenum-compare would otherwise fire on
 * the comparison. cz_log() still receives its own enum constant. */
#define CZ_ESP_LOG(lvl, tag, fmt, ...) \
    do { \
        if ((int)(lvl) <= (int)LOG_LOCAL_LEVEL && (int)(lvl) <= ml_log_level()) \
            cz_log(lvl, tag, fmt, ##__VA_ARGS__); \
    } while (0)

#define ESP_LOGE(tag, fmt, ...) CZ_ESP_LOG(CZ_LOG_ERR,   tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) CZ_ESP_LOG(CZ_LOG_WARN,  tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) CZ_ESP_LOG(CZ_LOG_INFO,  tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) CZ_ESP_LOG(CZ_LOG_DEBUG, tag, fmt, ##__VA_ARGS__)
#define ESP_LOGV(tag, fmt, ...) CZ_ESP_LOG(CZ_LOG_DEBUG, tag, fmt, ##__VA_ARGS__)

static inline void esp_log_level_set(const char *tag, esp_log_level_t level)
{
    (void)tag;
    ml_log_level_set((int)level);
}

/* The runtime level in ESP terms; callers compare it against ESP_LOG_DEBUG. */
static inline int esp_log_level_get(const char *tag)
{
    (void)tag;
    return ml_log_level();
}
