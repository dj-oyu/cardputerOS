/* Say Japanese text aloud in the background (lib/nn/speak.c): cz_yomi_read -> cz_tts -> the speaker, docs/modules/nn.md.
 *
 * One voice at a time for the whole system: new text takes the place of what is being said.  The thread, the two models
 * (11 MB) and the sound buffer exist only from cz_speak_prepare / cz_speak until the last word.  Thread context; none
 * of these calls waits. */
#pragma once
#include <cz/types.h>

/* The voice model is on the card (the reading model may still be missing: that is logged). */
bool cz_speak_available(void);
/* Text will follow soon: be silent and load the models (0.6 s).  End it with cz_speak or cz_speak_stop. */
void cz_speak_prepare(void);
/* Say a copy of text.  voice: its name in the model; NULL or unknown: the setting tts.voice, else the first. */
void cz_speak(const char *text, const char *voice);
/* Be silent within about 0.1 s and forget what was to be said. */
void cz_speak_stop(void);
/* Sound is coming out. */
bool cz_speak_audible(void);
