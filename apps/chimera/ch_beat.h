/* CHIMERA for CardputerOS: the beatboxer. Every drum sound is a short score on the human vocal tract; one throat makes
 * one sound at a time.
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt). */
#ifndef CH_BEAT_H
#define CH_BEAT_H

#include "ch_phon.h"

#define CH_N_SOUNDS 10
#define CH_BASS_NOTE 40
#define CH_MAX_STEPS 64

typedef struct {
    const char *id, *name, *how; /* the symbol, and how a beatboxer makes it */
    double latency;              /* from the planned hit to the sound (s) */
} ch_sound;
extern const ch_sound ch_sounds[CH_N_SOUNDS];

/* a step: sound -1 = rest */
typedef struct {
    int8_t sound;
    uint8_t note; /* MIDI, of a hum */
    bool accent;
} ch_step;

typedef struct {
    const char *name;
    int bpm;
    double swing; /* 0..0.6 of half a step, for the odd steps */
    const char *text;
} ch_beat_preset;
#define CH_N_PRESETS 7
extern const ch_beat_preset ch_beat_presets[CH_N_PRESETS];

/* a sound's gestures with the hit at t = 0; len: how long a sustained sound may last (s) */
void ch_beat_build(ch_gestures *out, int sound, int body, double f0, double len, double accent);
/* the sound's gestures so that it is heard at t */
void ch_beat_hit(ch_gestures *out, ch_step step, int body, double t, double len);
int ch_beat_parse(const char *text, ch_step *steps, int max);
ch_patch ch_beat_ready(int body); /* the posture between the hits */

typedef struct {
    ch_step steps[CH_MAX_STEPS];
    int n;
    double bpm, swing;
    bool playing;
    int body;
    double anchor; /* the time of step anchor_n, without swing */
    int anchor_n, next;
    double mark_t[16]; /* the hits scheduled last, for the playhead */
    int mark_n[16], mark_i;
} ch_player;
#define CH_BEAT_HORIZON 0.2
void ch_player_start(ch_player *p, double clock);
void ch_player_tempo(ch_player *p, double bpm, double swing);
/* the gestures of the steps that are due, times on the clock */
void ch_player_tick(ch_player *p, double clock, ch_gestures *out);
int ch_player_step(const ch_player *p, double clock); /* the step heard now, -1 = none */

#endif
