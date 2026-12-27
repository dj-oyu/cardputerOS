/* CHIMERA for CardputerOS: the songs and phrases it comes with.
 * From chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt): "Made of air" is its own tune, the
 * others are in the public domain. The Japanese phrases are this port's. */
#ifndef SONGS_H
#define SONGS_H

#include "ch_sing.h"

typedef struct {
    const char *name;
    double bpm;
    const char *lyrics;
    const ch_note *notes; /* in the adult female register; a man sings an octave lower */
    int n;
} song;

static const ch_note AIR[] = {{64, 1},  {60, 1},  {62, 1},  {57, 1},  {57, .5}, {60, .5}, {64, 1},
                              {62, .5}, {60, 1.5}, {65, 1}, {64, .5}, {62, .5}, {60, .5}, {62, 1.5},
                              {64, .5}, {62, .5}, {60, .5}, {59, .5}, {57, 2}};
static const ch_note TWINKLE[] = {{60, 1}, {60, 1}, {67, 1}, {67, 1}, {69, 1}, {69, 1}, {67, 2},
                                  {65, 1}, {65, 1}, {64, 1}, {64, 1}, {62, 1}, {62, 1}, {60, 2}};
static const ch_note DAISY[] = {
    {66, 3}, {63, 3}, {59, 3}, {54, 3}, {56, 1}, {58, 1}, {59, 1}, {56, 2}, {59, 1}, {54, 6}, {61, 3}, {66, 3}, {63, 3},
    {59, 3}, {56, 1}, {58, 1}, {59, 1}, {61, 2}, {63, 1}, {61, 5}, {63, 1}, {64, 1}, {63, 1}, {61, 1}, {66, 2}, {63, 1},
    {61, 1}, {59, 4}, {61, 1}, {63, 2}, {59, 1}, {56, 2}, {59, 1}, {56, 1}, {54, 4}, {54, 1}, {59, 2}, {63, 1}, {61, 2},
    {54, 1}, {59, 2}, {63, 1}, {61, 1}, {63, 1}, {64, 1}, {66, 1}, {63, 1}, {59, 1}, {61, 2}, {54, 1}, {59, 6}};
static const ch_note SAKURA[] = {
    {69, 1}, {69, 1}, {71, 2},  {69, 1},  {69, 1}, {71, 2}, {69, 1}, {71, 1}, {72, 1},  {71, 1},  {69, 1}, {71, .5},
    {69, .5}, {65, 2}, {64, 1}, {60, 1},  {64, 1}, {65, 1}, {64, 1}, {64, .5}, {60, .5}, {59, 2}, {69, 1}, {71, 1},
    {72, 1}, {71, 1}, {69, 1},  {71, .5}, {69, .5}, {65, 2}, {64, 1}, {60, 1}, {64, 1},  {65, 1}, {64, 1}, {64, .5},
    {60, .5}, {59, 2}, {69, 1}, {69, 1},  {71, 2}, {69, 1}, {69, 1}, {71, 2}, {64, 1},  {65, 1}, {71, .5}, {69, .5},
    {65, 1}, {64, 2}};

static const song SONGS[] = {
    {"Made of air", 84,
     "Breathe in, breathe out, I am made of air. Tongue and lips and throat, singing anywhere.", AIR, CH_COUNT(AIR)},
    {"さくら さくら", 112,
     "さくら さくら、やよいの そらーわ、みわたす かぎーり、かすみか くもーか、においぞ いずーる、いざや いざや、みにゆー かん。",
     SAKURA, CH_COUNT(SAKURA)},
    {"Twinkle, twinkle", 100, "Twinkle twinkle little star, how I wonder what you are.", TWINKLE, CH_COUNT(TWINKLE)},
    {"Daisy Bell", 175,
     "daisy daisy give me your answer do i'm half crazy all for the love of you it won't be a stylish marriage i can't "
     "afford a carriage but you'll look sweet upon the seat of a bicycle built for two",
     DAISY, CH_COUNT(DAISY)},
};

static const char *const PHRASES[] = {
    "Hello. Can you hear me?",
    "こんにちは。きこえますか？",
    "She sells sea shells by the sea shore.",
    "となりの きゃくは よく かき くう きゃくだ。",
    "Every sound here is air moving through a throat.",
    "このこえは、のどを とおる くうきの おとです。",
    "The quick brown fox jumps over the lazy dog.",
};

#endif
