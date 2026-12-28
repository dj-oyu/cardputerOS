/* CHIMERA for CardputerOS: Japanese text with kanji -> kana with accents (what ch_ja.h reads), with a dictionary on the card.
 * tools/dic/mkdic.py makes the dictionary. Not in the original. */
#ifndef CH_DIC_H
#define CH_DIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* n bytes at off of the dictionary; false: not all of them */
typedef bool (*ch_dic_reader)(void *ctx, uint32_t off, void *to, size_t n);

typedef struct ch_dic ch_dic;
/* NULL: no memory, or not such a file. size: of the file */
ch_dic *ch_dic_open(ch_dic_reader read, void *ctx, uint32_t size);
void ch_dic_close(ch_dic *d);

/* The text in kana with accents, e.g. "ワタシノ/コ'エ". The number of characters that have no reading and were left out; < 0:
 * no memory, the file cannot be read, or size is too small. */
int ch_dic_kana(ch_dic *d, const char *text, char *out, int size);

#endif
