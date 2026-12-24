/* Private definitions shared by the audio decoders in lib/codecs.
 *
 * Every codec reads its input through czc_io_t, which wraps either a VFS file
 * (cz_open/cz_read/cz_seek) or a memory buffer (cz_decoder_open_mem).  The
 * logical stream may start at a byte offset ("base") so that, for example, a
 * FLAC file with a leading ID3v2 tag looks like a plain FLAC stream to dr_flac.
 */
#pragma once
#include <cz/types.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include <cz/music_codec.h>

/* ---- input abstraction ------------------------------------------------------ */
typedef struct {
    cz_file_t *f;       /* VFS file, or NULL for a memory source */
    const u8  *mem;     /* memory source */
    i64        size;    /* physical size in bytes */
    i64        pos;     /* physical position */
    i64        base;    /* logical 0 == physical base */
    i64        limit;   /* logical end (exclusive), e.g. before an ID3v1 tag */
    /* read-ahead for file sources: few large SD reads instead of many small ones
     * (the codecs ask for a few KiB at a time; every SD command wakes the CPU) */
    u8        *ra;      /* NULL: unbuffered */
    u32        ra_cap, ra_len;
    i64        ra_off;  /* physical offset of ra[0] */
    i64        fpos;    /* physical position of the VFS file */
} czc_io_t;

#define CZC_READAHEAD_BYTES (64 * 1024)

/* Read up to n bytes (loops until n bytes or EOF). Returns bytes read, <0 error. */
ssize_t czc_read(czc_io_t *io, void *buf, size_t n);
/* Seek to a logical absolute offset (clamped to [0, size]). Returns 0 or <0. */
int     czc_seek(czc_io_t *io, i64 off);
i64     czc_tell(const czc_io_t *io);     /* logical position */
i64     czc_size(const czc_io_t *io);     /* logical size (limit - base) */

/* ---- decoder object --------------------------------------------------------- */
typedef struct czc_codec czc_codec_t;
struct cz_decoder {
    const czc_codec_t *codec;
    czc_io_t io;
    cz_decoder_info_t info;    /* channels is 1 or 2 (multichannel is downmixed) */
    char     name[16];         /* codec name ("mp3", "flac", ...) */
    u32      bitrate_kbps;     /* average bitrate when known */
    u64      pos;              /* current output frame */
    void    *st;               /* codec private state */
};

struct czc_codec {
    const char *name;
    /* Open: io is positioned at logical 0; fill d->info (rate, channels,
     * total_frames, metadata) and d->st. Return 0 or <0. */
    int  (*open)(cz_decoder_t *d);
    int  (*read)(cz_decoder_t *d, i16 *out, int max_frames);
    int  (*seek)(cz_decoder_t *d, u64 frame);
    void (*close)(cz_decoder_t *d);
};

extern const czc_codec_t czc_codec_wav;
extern const czc_codec_t czc_codec_mp3;
extern const czc_codec_t czc_codec_flac;
extern const czc_codec_t czc_codec_ogg;
extern const czc_codec_t czc_codec_opus;
extern const czc_codec_t czc_codec_m4a;
extern const czc_codec_t czc_codec_adts;
extern const czc_codec_t czc_codec_caf;
extern const bool czc_have_vorbis;

/* ---- helpers ------------------------------------------------------------------ */
/* Cooperative scheduling: yield when the current burst of work is > ~4 ms. */
void czc_maybe_yield(void);
/* Downmix n frames of in_ch (>2) interleaved channels to stereo in place. */
void czc_downmix_stereo(i16 *buf, int frames, int in_ch);

/* ---- metadata (meta.c) -------------------------------------------------------- */
/* Size of an ID3v2 tag starting with these 10 header bytes (incl. header and
 * footer), 0 if hdr is not an ID3v2 header. */
u32  czc_id3v2_size(const u8 hdr[10]);
/* Parse the ID3v2 tag at logical offset 0 of io (only fields still empty in
 * info are set). io position is undefined afterwards. */
void czc_id3v2_parse(czc_io_t *io, cz_decoder_info_t *info);
/* Parse a 128-byte ID3v1 tag ("TAG..."). Returns true if it was one. */
bool czc_id3v1_parse(const u8 tag[128], cz_decoder_info_t *info);
/* Parse one Vorbis comment "KEY=value" (FLAC / Ogg). */
void czc_vorbis_comment(const char *c, size_t len, cz_decoder_info_t *info);
/* Store a text field: UTF-8 if valid, otherwise interpreted as Latin-1.
 * Trailing spaces / NULs are trimmed; dst is always NUL terminated. */
void czc_set_text(char *dst, size_t dstlen, const char *src, size_t len);
void czc_set_latin1(char *dst, size_t dstlen, const char *src, size_t len);
/* Convenience: set field only if empty. */
#define CZC_SET_IF_EMPTY(field, src, len) \
    do { if (!(field)[0]) czc_set_text((field), sizeof(field), (src), (len)); } while (0)

static inline u16 czc_le16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static inline u32 czc_le32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static inline u32 czc_be32(const u8 *p) { return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3]; }
static inline u32 czc_be24(const u8 *p) { return ((u32)p[0] << 16) | ((u32)p[1] << 8) | (u32)p[2]; }
static inline u16 czc_be16(const u8 *p) { return (u16)((p[0] << 8) | p[1]); }
static inline i16 czc_sat16(i32 v) { return (i16)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
