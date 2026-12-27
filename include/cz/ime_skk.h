#pragma once
#include <cz/keys.h>

/* Each input owner starts with a NULL context and closes it on focus loss.
 * Pass-through keys retain their original terminal/control semantics.
 * Positive results are whole UTF-8 commits, never partial key sequences. */
#define CZ_IME_CAP 256
#define CZ_IME_PASS (-1)
#define CZ_IME_PREEDIT 0
typedef struct cz_ime cz_ime_t;
#ifdef CZ_IME_SKK
enum { CZ_IME_ASCII, CZ_IME_HIRA, CZ_IME_ROMAJI, CZ_IME_READING, CZ_IME_CANDIDATE, CZ_IME_KATA };
int cz_ime_mode(const cz_ime_t *context);
int cz_ime_filter(cz_ime_t **context, const cz_key_event_t *key, char out[CZ_IME_CAP]);
void cz_ime_start(cz_ime_t **context); /* hiragana, as after Ctrl+J */
void cz_ime_close(cz_ime_t **context);
/* LCD position of the insertion point, in pixels. Prefer the row above. */
void cz_ime_cursor(const cz_ime_t *owner, int x, int y, int height);
void cz_ime_overlay(const cz_ime_t *owner, const char *text);
#endif
