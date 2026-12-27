/* CHIMERA for CardputerOS: the pictures. The head cut open, as on a vector display: blue is the body, green the
 * tongue, red the jaw, pink the lips, white the soft palate, amber the sound; and five instruments.
 * After src/ui/render and src/ui/components of chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge;
 * see LICENSE-chimera.txt), redrawn for a 320x170 screen. */
#ifndef VIS_H
#define VIS_H

#include "ch_voice.h"
#include <cz/gfx.h>

#define VIS_LEFT_W 132
#define VIS_LEFT_H 146
#define VIS_RIGHT_W 186
#define VIS_RIGHT_H 90
#define VIS_FFT 1024

#define V_BLUE CZ_RGB(0x4f, 0xb6, 0xf2)
#define V_BLUE_MID CZ_RGB(0x34, 0x87, 0xc4)
#define V_BLUE_DIM CZ_RGB(0x1f, 0x5f, 0x8c)
#define V_FRAME CZ_RGB(0x13, 0x39, 0x54)
#define V_GREEN CZ_RGB(0x5b, 0xe3, 0x81)
#define V_RED CZ_RGB(0xff, 0x5d, 0x40)
#define V_PINK CZ_RGB(0xff, 0x73, 0xcf)
#define V_WHITE CZ_RGB(0xee, 0xf6, 0xf8)
#define V_AMBER CZ_RGB(0xff, 0xb3, 0x40)
#define V_LABEL CZ_RGB(0xa9, 0xdc, 0xf8)

enum { VIS_SCOPE, VIS_SPECTRUM, VIS_SPECTROGRAM, VIS_TUBE, VIS_VOWELS, VIS_COUNT };
extern const char *const vis_names[VIS_COUNT];

bool vis_init(int body, const ch_body *b); /* false: no memory */
void vis_body(int body, const ch_body *b); /* b: a voice's own, or ch_bodies[body] */
/* The state to draw next: t, and the last VIS_FFT samples heard. dt: seconds since the call before. */
void vis_update(const ch_telemetry *t, const float *samples, double rate, double dt);
/* the head (whole) or the throat and mouth, larger; at x, y on the screen */
void vis_head(int x, int y, bool whole);
void vis_instrument(int x, int y, int h, int kind);
/* F1 and F2 of the posture shown (Hz) */
void vis_formants(float *f1, float *f2);

#endif
