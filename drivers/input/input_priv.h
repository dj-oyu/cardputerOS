/* Internal interface between the keyboard glue (keyboard.c) and the TCA8418
 * driver (tca8418.c).  Not a public API. */
#pragma once
#include <cz/types.h>
#include <cz/input_kbd.h>

/* keyboard.c */
void kbd_notify(void);                                 /* [IRQ-safe] wake the "kbd" thread */
void kbd_feed_matrix(int row, int col, bool pressed);  /* kbd thread only */
void kbd_feed_reset(void);                             /* kbd thread only */
extern cz_kbd_stats_t kbd_stats;

/* tca8418.c (hardware only) */
int  tca8418_probe(void);      /* boot thread: reset + configure; 0 if found */
void tca8418_service(void);    /* kbd thread: drain FIFO if an interrupt is pending */
