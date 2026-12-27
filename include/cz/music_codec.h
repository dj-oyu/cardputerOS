/* Audio decoder extensions (owner: music agent, lib/codecs).
 * The base decoder API (cz_decoder_open/read/seek/close) is in cz/services.h. */
#pragma once
#include <cz/types.h>
#include <cz/services.h>

/* Open a decoder on an in-memory file image (data must stay valid until
 * cz_decoder_close).  name_hint (may be NULL) is a file name used for the
 * extension fallback and the default title. */
int  cz_decoder_open_mem(const void *data, size_t len, const char *name_hint,
                         cz_decoder_t **out, cz_decoder_info_t *info);
/* Codec name: "wav", "mp3", "flac", "vorbis", "opus", "aac", "alac". */
const char *cz_decoder_codec(const cz_decoder_t *d);
/* Average bitrate in kbit/s (0 unknown). */
u32  cz_decoder_bitrate(const cz_decoder_t *d);
/* Current position in output frames. */
u64  cz_decoder_tell(const cz_decoder_t *d);
/* Comma separated list of supported extensions, e.g. "wav,mp3,flac,ogg". */
const char *cz_decoder_extensions(void);

/* The picture embedded in an audio file (front cover preferred): ID3v2
 * APIC/PIC (MP3, WAV), FLAC PICTURE, METADATA_BLOCK_PICTURE / COVERART in
 * Ogg Vorbis and Opus comments, MP4 covr.  On success *data (free() it) holds
 * the image file as stored (JPEG, PNG, ...) and *len its size.
 * Returns 0, -CZ_ENOENT (no picture) or another -CZ_E*. */
int  cz_decoder_cover(const char *path, void **data, size_t *len);
int  cz_decoder_cover_mem(const void *file, size_t n, void **data, size_t *len);
