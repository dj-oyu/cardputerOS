/* Recorder: a microphone into a WAV file (owner: services/recorder). */
#pragma once
#include <cz/types.h>

#define CZ_REC_DIR "/sd/recordings"

typedef struct {
    bool active;
    char path[128];
    int  source;             /* CZ_MIC_* (cz/audio_in.h) */
    u32  rate;
    u32  ms;                 /* recorded so far */
    u64  bytes;              /* size of the file */
    int  peak;               /* 0..32767, the loudest sample of the last 100 ms */
    int  error;              /* why the last recording ended by itself (-CZ_E*), 0 = it did not */
} cz_rec_status_t;

/* Record mono 16-bit at rate to path; path NULL: CZ_REC_DIR/REC_yyyymmdd_hhmmss.wav.
 * 0, or -CZ_EBUSY (recording already / microphone taken), -CZ_ENODEV, a file error. */
int  cz_rec_start(const char *path, u32 rate, int source);
/* Finish the file and wait for it.  Returns the last error (0 = fine). */
int  cz_rec_stop(void);
void cz_rec_status(cz_rec_status_t *st);
