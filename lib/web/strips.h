/* One tall JPEG out of many: files of the same width, tables and sampling, each a strip of the picture, become its restart
 * intervals (ITU T.81, F.1.1.5.2: every interval begins as a file does).  So only one strip is in memory at a time. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WEB_STRIPS_MAX 65500u            /* the format has 65535, but libjpeg opens no more than this */

typedef int (*web_strips_put_t)(void *arg, const void *p, size_t n);    /* < 0: failed */
typedef struct { web_strips_put_t put; void *arg; unsigned rows, height, n; } web_strips_t;

/* rows: of every strip but the last, a multiple of 8. */
void web_strips_start(web_strips_t *s, web_strips_put_t put, void *arg, unsigned rows, unsigned height);
/* The next strip, a baseline JPEG in one scan without subsampling.  < 0: what put() said, or -1: not such a file. */
int  web_strips_add(web_strips_t *s, const uint8_t *jpeg, size_t n);
int  web_strips_end(web_strips_t *s);
