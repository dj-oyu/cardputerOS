/* CardputerOS stand-in for ESP-IDF's sdkconfig.h, used when the vendored
 * wireguard-lwip and MicroLink sources are compiled for this OS
 * (net/tailscale). It carries only the two symbols those sources read. */
#pragma once

/* Peer-table size. MicroLink's Kconfig default is 64; the WireGuard device
 * struct allocates peers statically, so 32 keeps it around 40 KB. */
#define CONFIG_ML_MAX_PEERS 32

/* Log level: CardputerOS filters at runtime through cz_log(). Verbose stays
 * compiled out unless CZ_ML_LOG_VERBOSE is defined by the build. */
/* #define CONFIG_ML_LOG_LEVEL_VERBOSE 1 */
