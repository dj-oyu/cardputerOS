#ifdef CZ_IME_SKK
#include <cz/ime_skk.h>
#include <cz/services.h>
#include <cz/ui.h>

extern cz_ime_t *cz_skk_new(void);
extern void cz_skk_drop(cz_ime_t *state);
extern int cz_skk_feed(cz_ime_t *state, int key, char *out, char *label, size_t cap);

void cz_ime_close(cz_ime_t **ctx)
{
    if (!*ctx) return;
    cz_ime_overlay(*ctx, NULL);
    cz_skk_drop(*ctx);
    *ctx = NULL;
}

int cz_ime_filter(cz_ime_t **ctx, const cz_key_event_t *key, char out[CZ_IME_CAP])
{
    if (key->action == CZ_KEY_RELEASED || cz_key_is_modifier(key->code))
        return CZ_IME_PASS;
    unsigned mods = key->mods & (CZ_MOD_CTRL | CZ_MOD_ALT | CZ_MOD_SHIFT | CZ_MOD_FN);
    if (key->code == CZ_KEY_HENKAN ||
        (mods == CZ_MOD_CTRL && key->code == CZ_KEY_SPACE && !cz_setting_get_int("ime.alt_j", 0)) ||
        (mods == CZ_MOD_ALT && key->code == CZ_KEY_J && cz_setting_get_int("ime.alt_j", 0))) {
        if (key->action == CZ_KEY_PRESSED) {
            if (*ctx) cz_ime_close(ctx);
            else {
                *ctx = cz_skk_new();
                cz_ime_overlay(*ctx, "HIRA");
            }
        }
        return CZ_IME_PREEDIT;
    }
    if (!*ctx) return CZ_IME_PASS;
    int k;
    if (mods == CZ_MOD_CTRL && key->code == CZ_KEY_G) k = -27;
    else if (mods & (CZ_MOD_CTRL | CZ_MOD_ALT | CZ_MOD_FN)) return CZ_IME_PASS;
    else if (key->code == CZ_KEY_ENTER) k = '\n';
    else if (key->code == CZ_KEY_ESC) k = -8;
    else if (key->code == CZ_KEY_BACKSPACE) k = -15;
    else if (key->ch >= 32 && key->ch != 127) k = (int)key->ch;
    else return CZ_IME_PASS;

    char label[CZ_IME_CAP];
    int n = cz_skk_feed(*ctx, k, out, label, sizeof(label));
    if (!label[0] || cz_ui_should_quit()) cz_ime_close(ctx);
    else cz_ime_overlay(*ctx, label);
    return n;
}
#endif
