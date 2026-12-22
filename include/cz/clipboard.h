/* The system clipboard: one piece of text, shared by everything on the device
 * (owner: gui/term).  The terminals' copy mode and paste, the shell's `clip`
 * and `edit` use it.
 *
 * The text is valid UTF-8 without NUL bytes: cz_clipboard_set() replaces bad
 * sequences by U+FFFD.  It may still hold control characters: who inserts it
 * somewhere filters them (cz_term_paste does).  It lives in RAM only.
 * Thread context; the calls do not block. */
#pragma once
#include <cz/types.h>

#define CZ_CLIPBOARD_MAX (64 * 1024)      /* bytes */

/* Replace the contents (n = 0 empties it).  Returns 0, -CZ_ENOSPC when it is
 * larger than CZ_CLIPBOARD_MAX, -CZ_ENOMEM; on errors the old text stays. */
int    cz_clipboard_set(const char *text, size_t n);
/* Copy at most len - 1 bytes, cut at a character boundary, and a NUL into buf.
 * Returns the bytes copied. */
size_t cz_clipboard_get(char *buf, size_t len);
/* A NUL-terminated copy to free with free() / cz_free(), or NULL when it is
 * empty or there is no memory.  *n (optional) = its length. */
char  *cz_clipboard_dup(size_t *n);
size_t cz_clipboard_len(void);
/* Changes with every cz_clipboard_set(). */
u32    cz_clipboard_seq(void);
