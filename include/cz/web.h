/* The Web app's renderer for others (kernels built with tools/build.py --web; lib/web/read.c). */
#pragma once
#include <cz/types.h>

/* The main text of the page at `url` as Markdown, without a window: its scripts run, with no cookies and nothing kept
 * of an earlier or later visit.  Blocks for seconds; ends early when the calling process is told to stop.
 * url: http or https.  Only its own host may be in a private network; the page, its files and its scripts cannot reach
 * another one there.  links: with the addresses of links.  At most `max` bytes.
 * *text (cz_free it): title, address after redirects, an empty line, the Markdown.  1 if that is only the beginning,
 * 0, or -CZ_E* with a text for people in err: -CZ_EBUSY while the Web app is open. */
int cz_web_read(const char *url, bool links, size_t max, char **text, char *err, size_t errn);
