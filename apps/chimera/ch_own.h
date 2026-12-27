/* CHIMERA for CardputerOS: a voice of one's own (voice.txt), and sentences with the time and the pitch of every sound
 * (readings.txt). tools/fit makes both on a PC. */
#ifndef CH_OWN_H
#define CH_OWN_H

#include "ch_phon.h"
#include "ch_voice.h"

typedef struct {
    char name[12];
    int base;      /* CH_MALE..: whose tables serve for the rest */
    ch_body body;  /* f0: the usual pitch */
    ch_source source;
    ch_patch vowel[CH_N_OWN];
    ch_openings open;
    int n_cons;
    ch_own_cons cons[48];
} ch_own_voice;
/* The text of a voice file; false: something is missing or out of range. */
bool ch_own_read(ch_own_voice *v, const char *text);
/* its vowels, consonants and openings instead of the tables'; NULL: the tables'. v has to stay. */
void ch_own_use(const ch_own_voice *v);

/* One sound of a sentence. fit.py has the same layout. */
typedef struct {
    char ipa[8];
    double t0, t1, hz, vot; /* s; hz 0: no pitch of its own; vot < 0: none given */
    int32_t phrase, palatal, whispered, nucleus; /* phrase: counts up after every pause; nucleus: its mora's pitch */
    double level; /* the breath's pressure, 1: as usual; of a nucleus */
} ch_said;
/* "<usual pitch> <sound>,<start ms>,<end ms>,<Hz>,<voice onset ms, -1: none>,<flags or ->[,<breath>] ... | ..."; flags: p
 * palatalized, w whispered, n nucleus; breath: level, of a nucleus; | is a pause. Spoken around f0 (Hz), rate times as
 * fast. The number of sounds; 0: not such a line, or more than max. */
int ch_said_read(const char *line, double f0, double rate, ch_said *out, int max);
/* the gestures of the sounds; false: no memory or an unknown sound */
bool ch_plan_said(ch_plan *out, const ch_said *in, int n, int body);

#endif
