/* SDL -> CardputerOS key translation used by the emulator plugin. */
#pragma once
#include <stdint.h>

int      czb_sdl_to_cz(int32_t sdl_keycode);           /* CZ_KEY_* or 0 */
int      czb_is_modifier(int cz_code);
int      czb_is_letter(int cz_code);
uint32_t czb_us_char(int cz_code, int shift);          /* US layout char or 0 */
int      czb_skin_matrix(int32_t sdl_keycode, int *row, int *col);
int      czb_fn_layer(int cz_code);                    /* Fn layer code (or code) */
int      czb_utf8_decode(const char *s, uint32_t *cp);

/* TCA8418 matrix positions of the modifier keys */
#define CZB_MX_SYM_R   4
#define CZB_MX_SYM_C   3
#define CZB_MX_AA_R    4
#define CZB_MX_AA_C    1
#define CZB_MX_FN_R    4
#define CZB_MX_FN_C    2
#define CZB_MX_CTRL_R  3
#define CZB_MX_CTRL_C  0
#define CZB_MX_ALT_R   3
#define CZB_MX_ALT_C   1
