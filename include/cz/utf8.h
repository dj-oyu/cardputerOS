/* UTF-8 helpers (owner: lib/libc, implemented in lib/libc/utf8.c).
 *
 * Strict decoding: overlong forms, surrogates (U+D800..DFFF) and code points
 * above U+10FFFF are invalid.  Invalid bytes decode as U+FFFD consuming one
 * byte, so loops always make progress and never read past `len`.          */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define CZ_UTF8_REPLACEMENT 0xFFFDu
#define CZ_UTF8_MAX         4          /* bytes per code point */

/* Decode the code point at s (at most len bytes available).
 * Returns the number of bytes consumed (1..4) and stores the code point in
 * *cp (U+FFFD for an invalid byte, consuming 1 byte).
 * Returns 0 if len == 0 or if s holds a valid but INCOMPLETE sequence
 * (stream decoders: wait for more bytes; *cp is set to U+FFFD). */
int      cz_utf8_decode(const char *s, size_t len, uint32_t *cp);

/* Decode the next code point of a NUL-terminated string and advance *s.
 * Returns 0 at the terminating NUL (without advancing). */
uint32_t cz_utf8_next(const char **s);

/* Encode cp into out (no NUL added).  Returns the length 1..4.  Invalid
 * code points (surrogates, > U+10FFFF) are encoded as U+FFFD (3 bytes). */
int      cz_utf8_encode(uint32_t cp, char out[CZ_UTF8_MAX]);

/* Number of code points in a NUL-terminated string (an invalid byte counts as one). */
size_t   cz_utf8_strlen(const char *s);
/* Same for a buffer of len bytes (an incomplete tail sequence counts as one). */
size_t   cz_utf8_count(const char *s, size_t len);

/* true if s[0..len) is entirely valid UTF-8 (complete sequences only). */
bool     cz_utf8_validate(const char *s, size_t len);

/* Byte offset of code point number `index` in s[0..len) (len if past the end). */
size_t   cz_utf8_offset(const char *s, size_t len, size_t index);
/* Start of the code point before byte offset pos (0 if pos == 0).  For
 * cursor movement / backspace in line editors. */
size_t   cz_utf8_prev(const char *s, size_t pos);

/* Length in bytes of the longest prefix of s[0..len) that fits in max bytes
 * without splitting a code point (for truncating labels). */
size_t   cz_utf8_truncate(const char *s, size_t len, size_t max);

/* Terminal column width of a code point: 0 for combining marks / zero width,
 * 2 for East Asian wide and fullwidth forms (CJK, Hangul, most emoji),
 * 1 otherwise; -1 for C0/C1 control characters. */
int      cz_utf8_width(uint32_t cp);
