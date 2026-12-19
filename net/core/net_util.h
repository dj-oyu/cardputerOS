/* Portable helpers of net/core (no lwIP / kernel dependencies), also built
 * by the host unit tests in tests/host/net.                                */
#pragma once
#include <cz/types.h>

void cz_ip_to_str(u32 ip_be, char out[16]);
int  cz_ip_from_str(const char *s, u32 *ip_be);

/* "http://host[:port][/path]" (scheme optional). Returns 0 or -CZ_EINVAL
 * (-CZ_ENOSYS for https). */
typedef struct {
    char host[128];
    u16  port;
    char path[256];
} net_url_t;
int net_parse_url(const char *url, net_url_t *out);

/* Parse "HTTP/1.x NNN reason" from the start of a response. Returns the
 * status code or -1. */
int net_http_status(const char *buf, size_t len);
/* Offset of the first byte after "\r\n\r\n" or -1. */
long net_http_header_end(const char *buf, size_t len);
