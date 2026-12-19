/* Player service extensions (owner: music agent, services/player).
 * The base API (cz_player_*) is in cz/services.h. */
#pragma once
#include <cz/types.h>
#include <cz/services.h>

/* Replace the queue with the supported files of dir (natural sort, files
 * before sub-directories) and start playing at start_path (NULL = first). */
int  cz_player_play_dir(const char *dir, bool recursive, const char *start_path);
/* Seek relative to the current position (clamped). */
void cz_player_seek_rel_ms(int delta_ms);
/* Resume if paused, start the queue (or /sd/music) if stopped. */
void cz_player_resume(void);
void cz_player_pause(void);

typedef struct {
    char codec[16];         /* "mp3", "flac", "wav", "vorbis" */
    u32  bitrate_kbps;
    u32  out_rate;          /* rate the audio device was opened with */
    u32  underruns;         /* audio device underruns since boot (if known) */
    u64  decode_us;         /* time spent decoding since the track started */
    u64  decoded_frames;    /* frames decoded since the track started */
    int  errors;            /* tracks skipped because they failed to open/decode */
} cz_player_stats_t;
void cz_player_stats(cz_player_stats_t *st);

/* Natural, case-insensitive file name compare ("2 x" < "10 x"). */
int  cz_player_namecmp(const char *a, const char *b);
/* Default library root ("/sd/music"). */
#define CZ_MUSIC_ROOT "/sd/music"
