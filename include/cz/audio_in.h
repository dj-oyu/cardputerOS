/* Microphones (owner: drivers/audio).
 *
 * One reader at a time gets mono S16 at any rate from 8000 to 48000 Hz:
 *     cz_mic_open(16000, CZ_MIC_AUTO)
 *     n = cz_mic_read(buf, 320, 1000)     blocks until 320 samples are there
 *     cz_mic_close()
 * Sources: the microphone in the device, the one of a wired headset (4-pole
 * plug) and the one of Bluetooth headphones (HFP).  Nothing runs and the ADC
 * has no power while no one has the microphone open.
 * Playback goes on beside it: codec and I2S clock are shared, so the ADC runs
 * at the playback's rate and the core converts.  Thread context.            */
#pragma once
#include <cz/types.h>

enum { CZ_MIC_AUTO = 0,        /* headset when plugged in, else Bluetooth output's, else built in */
       CZ_MIC_BUILTIN = 1, CZ_MIC_HEADSET = 2, CZ_MIC_BLUETOOTH = 3 };

/* 0, -CZ_ENODEV (no such microphone), -CZ_EBUSY (someone has it), -CZ_EINVAL. */
int  cz_mic_open(u32 rate, int source);
/* Samples read (up to n; fewer after timeout_ms), 0 on timeout, or -CZ_E*. */
int  cz_mic_read(i16 *buf, size_t n, int timeout_ms);
void cz_mic_close(void);

bool cz_mic_available(int source);          /* CZ_MIC_AUTO: any */
const char *cz_mic_source_name(int source); /* "built-in", "headset", ... */

/* Gain in dB: 0..42 in steps of 3 (the codec's preamplifier; wired and built
 * in microphones).  Kept in audio.mic_gain / audio.headset_gain. */
int  cz_mic_set_gain(int source, int db);
int  cz_mic_get_gain(int source);

typedef struct {
    bool open;
    int  source;               /* CZ_MIC_BUILTIN .. of the open stream          */
    u32  rate, hw_rate;        /* what the reader gets / what the ADC runs      */
    u64  samples;              /* given to the reader since open                */
    u32  overruns;             /* the reader was too slow: samples lost         */
    int  peak;                 /* 0..32767, of the last cz_mic_read             */
} cz_mic_status_t;
void cz_mic_status(cz_mic_status_t *st);

/* A microphone that is not on the codec (Bluetooth).  start() returns the
 * rate it delivers or -CZ_E*; read() as cz_mic_read(). */
typedef struct {
    const char *name;
    bool (*available)(void);
    int  (*start)(void);
    int  (*read)(i16 *buf, size_t n, int timeout_ms);
    void (*stop)(void);
} cz_mic_ops_t;
void cz_mic_set_bluetooth(const cz_mic_ops_t *ops);
