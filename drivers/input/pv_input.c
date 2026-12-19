/* Paravirtual keyboard: drains the host->guest event ring every 10 ms.
 *   CZPV_EV_MATRIX  raw TCA8418 row/col -> cz_keyboard_matrix_event(), i.e.
 *                   exactly the hardware path (keymaps, Sym/Shift/Fn, repeat)
 *   CZPV_EV_KEY     already translated by the host keyboard: passed through
 *   CZPV_EV_BUTTON  side buttons: Esc and Tab are matrix keys on the device
 *                   ((4,0) and (4,9)) and go through the matrix path; anything
 *                   else (POWER, HOME, ...) is passed through as a key event. */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/pv_guest.h>
#include <cz/mmio.h>
#include <cz/input_kbd.h>

static void pv_input_poll(void)
{
    volatile struct czpv_input *in = CZ_PV_INPUT;
    while (in->tail != in->head) {
        CZ_DMB();
        volatile struct czpv_input_event *e = &in->ev[in->tail % CZPV_INPUT_SLOTS];
        u8 type = e->type, pressed = e->pressed;
        u16 code = e->code;
        if (type == CZPV_EV_MATRIX) {
            cz_keyboard_matrix_event(e->row, e->col, pressed);
        } else if (type == CZPV_EV_BUTTON && code == CZ_KEY_ESC) {
            cz_keyboard_matrix_event(4, 0, pressed);
        } else if (type == CZPV_EV_BUTTON && code == CZ_KEY_TAB) {
            cz_keyboard_matrix_event(4, 9, pressed);
        } else if (type == CZPV_EV_KEY || type == CZPV_EV_BUTTON) {
            cz_key_event_t ev = {
                .code = code,
                .action = pressed ? CZ_KEY_PRESSED : CZ_KEY_RELEASED,
                .mods = type == CZPV_EV_KEY ? e->mods : 0,
                .ch = (pressed && type == CZPV_EV_KEY) ? e->ch : 0,
            };
            cz_input_push(&ev);
        }
        CZ_DMB();
        in->tail++;
    }
}

static int pv_input_init(void)
{
    if (!cz_pv_present())
        return 0;
    cz_pv_set_feature(CZPV_F_INPUT);
    cz_pv_add_poller(pv_input_poll);
    return 0;
}
CZ_INIT(pv_input_init, CZ_INIT_DRIVER);
