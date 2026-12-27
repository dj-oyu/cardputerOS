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

/* Playlists: .m3u / .m3u8 (one path per line, relative to the list's folder;
 * '#' lines are comments).  Entries that do not exist or cannot be played
 * are skipped. */
bool cz_player_is_playlist(const char *path);
/* Replace the queue with the playlist's tracks; returns their number. */
int  cz_player_queue_playlist(const char *path);
/* Queue a playlist and play its entry start (0 = the first). */
int  cz_player_play_playlist(const char *path, int start);
/* Write the queue (in queue order) as an .m3u8 playlist; paths inside the
 * playlist's folder are written relative to it.  Returns the track count. */
int  cz_player_save_playlist(const char *path);

/* Cover art of a track: the picture embedded in the file, else an image in
 * its folder (cover.jpg, folder.png, front.jpg, ...).  *data (free() it) is
 * the image file (JPEG, PNG, ...); src (may be NULL) gets "embedded" or the
 * image's path.  Returns 0 or -CZ_ENOENT. */
int  cz_player_cover(const char *track, void **data, size_t *len, char *src, size_t srclen);

/* Natural, case-insensitive file name compare ("2 x" < "10 x"). */
int  cz_player_namecmp(const char *a, const char *b);
/* Default library root ("/sd/music"). */
#define CZ_MUSIC_ROOT "/sd/music"
