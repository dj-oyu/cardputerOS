/* services/update portable core: package (.czu) format, image checks, the
 * updater state file, os.txt / tryboot.txt and the boot-time decisions.
 * No kernel dependencies: compiled into the kernel and into the host unit
 * tests (tests/host/update).  Format reference: docs/modules/update.md.   */
#pragma once
#include <cz/types.h>
#include <cz/crypto.h>

/* ---- package header (256 bytes, little endian) ---------------------------------- */
#define CZU_MAGIC        "CZUPDATE"
#define CZU_FORMAT       1u
#define CZU_WITH_PROBE   2u
#define CZU_PROBE_MAX    (64u * 1024 * 1024)
#define CZU_HDR_SIZE     256u
#define CZU_HDR_MAX      4096u            /* future headers may grow up to this        */
#define CZU_HDR_SUM_OFF  224u             /* SHA-256 of bytes [0, 224) is stored here   */
#define CZU_BOARD        "cardputer-zero"
#define CZU_IMAGE_KERNEL 1u               /* image = kernel8.img (raw aarch64 image)    */
#define CZU_IMAGE_MIN    (64u * 1024)
#define CZU_IMAGE_MAX    (32u * 1024 * 1024)

/* header field offsets */
#define CZU_OFF_MAGIC     0     /* char[8]  "CZUPDATE"                                  */
#define CZU_OFF_FORMAT    8     /* u32      1 or 2                                      */
#define CZU_OFF_HDRSIZE   12    /* u32      256                                         */
#define CZU_OFF_FLAGS     16    /* u32      0 (reserved)                                */
#define CZU_OFF_TYPE      20    /* u32      CZU_IMAGE_KERNEL                            */
#define CZU_OFF_IMGSIZE   24    /* u64      image bytes (follow the header)             */
#define CZU_OFF_IMGSHA    32    /* u8[32]   SHA-256 of the image                        */
#define CZU_OFF_BOARD     64    /* char[32] "cardputer-zero", NUL padded                */
#define CZU_OFF_VERSION   96    /* char[32] "0.2"                                       */
#define CZU_OFF_BUILD     128   /* char[24] 16 hex digits + NUL                         */
#define CZU_OFF_VERFULL   152   /* char[56] "CardputerOS 0.2 (Dec 19 2026 12:00:00)"    */
#define CZU_OFF_CREATED   208   /* i64      unix seconds                                */
#define CZU_OFF_PROBE    216    /* u64 appended compiler bytes (format 2) */
/*                        224      u8[32]   SHA-256 of bytes 0..223                     */

enum {
    CZU_ERR_SHORT = 1,      /* file shorter than a header                  */
    CZU_ERR_MAGIC,          /* not a CardputerOS update package            */
    CZU_ERR_FORMAT,         /* unknown format version / header size        */
    CZU_ERR_HDRSUM,         /* header checksum mismatch (corrupt)          */
    CZU_ERR_BOARD,          /* package for another board                   */
    CZU_ERR_TYPE,           /* unknown image type                          */
    CZU_ERR_SIZE,           /* implausible image size                      */
    CZU_ERR_TRUNCATED,      /* file length differs from header + payload   */
    CZU_ERR_BUILD,          /* bad build id in the header                  */
    CZU_ERR_HASH,           /* image SHA-256 mismatch                      */
    CZU_ERR_IMAGE,          /* image is not a CardputerOS kernel           */
    CZU_ERR_MARKER,         /* build id marker missing / differs           */
    CZU_ERR_MAX
};
const char *czu_strerror(int err);   /* positive CZU_ERR_* */

typedef struct {
    u32  format, header_size, flags, image_type;
    u64  image_size, probe_size;
    u8   image_sha256[32];
    char board[33];
    char version[33];
    char build[17];
    char version_full[57];
    i64  created;
} czu_header_t;

/* Parse + validate a header (buf holds at least min(len, CZU_HDR_SIZE) bytes).
 * Returns 0 or a CZU_ERR_*. */
int  czu_parse_header(const u8 *buf, size_t len, czu_header_t *out);
/* File size must be exactly header_size + image_size + probe_size. */
int  czu_check_size(const czu_header_t *h, u64 file_size);
/* Build a header (host tools/tests; the kernel never writes packages). */
void czu_make_header(u8 out[CZU_HDR_SIZE], u64 image_size, const u8 sha[32], const char *version,
                     const char *build, const char *version_full, i64 created);

/* ---- streaming image check ---------------------------------------------------------- */
#define UPD_MARK      "CZBUILDID="
#define UPD_MARK_LEN  10
#define UPD_SCAN_TAIL 96
typedef struct {
    cz_sha256_ctx sha;
    u64  pos;
    u8   head[64];
    u8   tail[UPD_SCAN_TAIL];
    size_t ntail;
    int  tool_version;        /* 1: shared legacy compiler, 2: per-slot */
    u8   tool_sha[32];
    int  nmarkers;             /* valid "CZBUILDID=<16 hex>\0" markers seen */
    char build[17];            /* the first one                             */
    char version_full[57];     /* "CardputerOS x.y (...)"                   */
    char version[33];          /* "x.y"                                     */
} upd_img_t;
void upd_img_init(upd_img_t *c);
void upd_img_update(upd_img_t *c, const void *data, size_t n);
/* Finish: digest (may be NULL).  Checks the image (size, aarch64 Image
 * header if present, exactly one build marker, version string).  If h is
 * given also the hash, the size and that the marker equals h->build.
 * Returns 0 or CZU_ERR_*. */
int  upd_img_finish(upd_img_t *c, const czu_header_t *h, u8 digest[32]);

/* ---- build ids / versions ------------------------------------------------------------- */
bool upd_build_valid(const char *s);              /* 16 lowercase hex, not all '0' */
/* "CardputerOS 0.1 (...)" -> "0.1" (out[33]); false if no version found */
bool upd_short_version(const char *full, char *out, size_t n);

/* ---- slots, os.txt, tryboot.txt ------------------------------------------------------- */
#define UPD_OSTXT_SIZE 64
const char *upd_slot_file(char slot);             /* 'A' "kernel8.img", 'B' "kernel8b.img" */
char upd_other_slot(char slot);                   /* 'A' <-> 'B' ('?' -> 'B')              */
/* Exactly UPD_OSTXT_SIZE bytes: "kernel=<file>\n# CardputerOS boot slot X   ...\n" */
void upd_ostxt_format(char slot, char out[UPD_OSTXT_SIZE]);
/* Slot selected by an os.txt text: 'A' / 'B', 0 if it has no recognised kernel= line. */
char upd_ostxt_parse(const char *text, size_t n);
/* tryboot.txt from config.txt: comments, blank lines, kernel= lines and the
 * "include os.txt" line are dropped (the bootcode.bin loader does not
 * support include, so the file is self-contained), then "[all]" +
 * "kernel=<slot file>" is appended.  Returns the length or -1 (too small). */
int  upd_tryboot_format(const char *config, size_t n, char slot, char *out, size_t outlen);

/* ---- state file (/sd/system/update/state.ini) ------------------------------------------- */
enum { UPD_ST_NONE = 0, UPD_ST_TRIAL, UPD_ST_COMMITTED, UPD_ST_FAILED, UPD_ST_ROLLEDBACK };
typedef struct {
    int  state;
    char slot;                 /* slot of the new / selected kernel              */
    char build[17];
    char version[33];
    char prev_slot;
    char prev_build[17];
    char prev_version[33];
    int  tryboot;              /* 1 = trial with tryboot, 0 = os.txt switched now  */
    int  tries;                /* trial boots that got as far as reading the state */
    i64  time;                 /* unix time of the change                         */
    char package[160];         /* package path (moved away after a commit)        */
    char reason[64];
} upd_state_t;
const char *upd_state_name(int st);
void upd_state_clear(upd_state_t *s);
int  upd_state_parse(const char *text, size_t n, upd_state_t *s);   /* 0, -1 no state= line */
int  upd_state_format(const upd_state_t *s, char *out, size_t n);   /* length or -1 */

/* What the booting kernel has to do. */
enum { UPD_BOOT_NOTHING = 0, UPD_BOOT_TRIAL, UPD_BOOT_FAILED };
int  upd_boot_decide(const upd_state_t *s, const char *my_build);
/* No-tryboot trials re-arm the watchdog on every boot: give up after this many. */
#define UPD_MAX_TRIES 3

/* Can the other slot be selected?  other_build = build id found in it (or
 * "" if none).  Returns true or false with a reason in why. */
bool upd_rollback_ok(const char *other_build, const char *my_build, const char **why);

/* ---- package choice ---------------------------------------------------------------------- */
typedef struct {
    const char *name;          /* file name (for tie breaks)          */
    int  err;                  /* header error (0 = valid)            */
    char build[17];
    i64  created;
} upd_cand_t;
/* Index of the package to offer (newest valid; skips the running build and
 * skip_build (a build that failed its trial)), or -1. */
int  upd_pick(const upd_cand_t *c, int n, const char *running_build, const char *skip_build);
/* Name looks like a package: "*.czu" (any case), not a dot file
 * (macOS writes "._name.czu" AppleDouble files onto FAT volumes). */
bool upd_is_pkg_name(const char *name);
