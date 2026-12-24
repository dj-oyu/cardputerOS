/* Infrared transmitter and receiver (owner: drivers/ir).
 *
 * Hardware: an IR LED behind a MOSFET on GPIO12 (high = on) and a 38 kHz
 * receiver module (XL-IRM-V838, output low while it sees the carrier) on
 * GPIO13.  In the emulator the host is the other side (CZPV_F_IR).
 *
 * A signal is either a known protocol with an address and a command, or raw:
 * durations in microseconds that alternate mark (LED on), space (off), ...
 * and start with a mark.  The names, the meaning of address / command and the
 * file format are those of the Flipper Zero's .ir files.
 * All calls: thread context.  Details: docs/modules/ir.md.                 */
#pragma once
#include <cz/types.h>

#define CZ_IR_MAX_RAW     1024          /* durations of one signal            */
#define CZ_IR_DEFAULT_HZ  38000
#define CZ_IR_DEFAULT_DUTY 33           /* percent                            */
#define CZ_IR_DIR         "/sd/remotes" /* the Remote app's files, NAME.ir    */

enum {
    CZ_IR_UNSUPPORTED = 0,  /* a protocol of a file that we cannot send       */
    CZ_IR_RAW,
    CZ_IR_NEC, CZ_IR_NECEXT, CZ_IR_SAMSUNG32, CZ_IR_KASEIKYO /* AEHA, 48 bit */,
    CZ_IR_SIRC, CZ_IR_SIRC15, CZ_IR_SIRC20, CZ_IR_RC5, CZ_IR_RC5X, CZ_IR_RC6,
    CZ_IR_PROTO_COUNT
};

typedef struct {
    u8   proto;             /* CZ_IR_*                                        */
    u8   duty;              /* raw: percent                                   */
    char proto_name[14];    /* UNSUPPORTED: the name in the file              */
    u32  address, command;
    u32  hz;                /* raw: carrier                                   */
    int  n;                 /* raw: durations                                 */
    u32 *raw;               /* malloc'ed, NULL unless raw                     */
} cz_ir_signal_t;

void cz_ir_signal_free(cz_ir_signal_t *s);         /* frees raw, clears *s    */
const char *cz_ir_proto_name(int proto);           /* "NEC"                   */
int  cz_ir_proto_find(const char *name);           /* CZ_IR_UNSUPPORTED: none */
/* "NEC  address 0x04  command 0x08", "Raw  67 pulses", "AEHA  88 bits" */
void cz_ir_describe(const cz_ir_signal_t *s, char *out, size_t n);

/* ---- codec (portable, ir_codec.c) ------------------------------------------ */
/* One frame of a known protocol as durations (starts and ends with a mark).
 * repeat: the frame that follows while the key is held.  *period_us: from the
 * start of one frame to the next, *min_frames: frames per key press.  Returns
 * the number of durations or -CZ_EINVAL / -CZ_ENOSPC. */
int  cz_ir_encode(const cz_ir_signal_t *s, bool toggle, bool repeat, u32 *out, int max,
                  u32 *period_us, int *min_frames, u32 *hz);
/* Decode one frame; false when it is no known protocol. */
bool cz_ir_decode(const u32 *d, int n, cz_ir_signal_t *out);
/* Turn a capture of one key press (several frames) into a signal: a known
 * protocol, or raw with repeated frames cut to what one press needs.
 * -CZ_EINVAL: noise, no signal.  -CZ_ENOMEM. */
int  cz_ir_learn(const u32 *d, int n, cz_ir_signal_t *out);

/* ---- air conditioners (portable, ir_ac.c) ------------------------------------- */
/* Their remote controls send the whole state with every key. */
enum { CZ_IR_AC_AUTO = 0, CZ_IR_AC_COOL, CZ_IR_AC_HEAT, CZ_IR_AC_DRY, CZ_IR_AC_FAN, CZ_IR_AC_MODES };
enum { CZ_IR_AC_FAN_AUTO = 0, CZ_IR_AC_FAN_LOW, CZ_IR_AC_FAN_MID, CZ_IR_AC_FAN_HIGH, CZ_IR_AC_FANS };
typedef struct {
    u8   brand;             /* 1.., 0: no air conditioner                     */
    bool on;
    u8   mode, fan;         /* CZ_IR_AC_*                                     */
    u8   temp;              /* degrees C                                      */
} cz_ir_ac_t;
const char *cz_ir_ac_brand_name(int brand);        /* NULL after the last one */
bool cz_ir_ac_has_mode(int brand, int mode);
bool cz_ir_ac_has_temp(const cz_ir_ac_t *ac);      /* in its mode             */
void cz_ir_ac_fix(cz_ir_ac_t *ac);                 /* to what the brand has   */
/* The raw signal that sets this state; was_on: the state sent before was on.
 * 0, -CZ_EINVAL (no brand), -CZ_ENOMEM. */
int  cz_ir_ac_encode(const cz_ir_ac_t *ac, bool was_on, cz_ir_signal_t *out);
/* "daikin on cool 26 auto" */
void cz_ir_ac_format(const cz_ir_ac_t *ac, char *out, size_t n);
int  cz_ir_ac_parse(const char *text, size_t len, cz_ir_ac_t *out);   /* 0 or -CZ_EINVAL */

/* ---- .ir files (portable, ir_file.c) ----------------------------------------- */
#define CZ_IR_MAX_BUTTONS 200
#define CZ_IR_NAME_MAX    32
typedef struct {
    char name[CZ_IR_NAME_MAX];
    cz_ir_signal_t sig;
    char key;               /* the key that sends it, one of CZ_IR_KEYS; 0: none */
} cz_ir_button_t;
typedef struct {
    int n, cap;
    cz_ir_button_t *b;
    cz_ir_ac_t ac;          /* brand != 0: the remote of an air conditioner    */
} cz_ir_remote_t;
void cz_ir_remote_free(cz_ir_remote_t *r);
/* Append a button; the remote takes over sig->raw. */
int  cz_ir_remote_add(cz_ir_remote_t *r, const char *name, const cz_ir_signal_t *sig);
void cz_ir_remote_remove(cz_ir_remote_t *r, int i);
/* 0, -CZ_EINVAL (no .ir file or a broken entry), -CZ_ENOSPC (more than
 * CZ_IR_MAX_BUTTONS buttons or CZ_IR_MAX_RAW durations), -CZ_ENOMEM. */
int  cz_ir_parse(const char *text, size_t len, cz_ir_remote_t *out);
int  cz_ir_format(const cz_ir_remote_t *r, char **text, size_t *len);   /* malloc'ed */
/* The keys in the order in which buttons get them: the 7 x 4 keys in the middle
 * of the keyboard, where all four rows are in line. */
#define CZ_IR_KEYS "4567890ERTYUIODFGHJKLZXCVBNM"
#define CZ_IR_KEY_COLS 7
/* The button of a key, or -1.  The first free key, or 0. */
int  cz_ir_key_find(const cz_ir_remote_t *r, char key);
char cz_ir_key_free(const cz_ir_remote_t *r);
/* Give every button without a key (or with one already taken) a free one. */
void cz_ir_keys_assign(cz_ir_remote_t *r);
/* The same with files (ir.c); saving replaces the file in one step. */
int  cz_ir_load(const char *path, cz_ir_remote_t *out);
int  cz_ir_save(const char *path, const cz_ir_remote_t *r);

/* ---- transmitter / receiver ---------------------------------------------------- */
bool cz_ir_present(void);
/* While the key is held: wait up to wait_ms, false as soon as it is released. */
typedef bool (*cz_ir_held_fn)(void *arg, int wait_ms);
/* Send one key press and, while held() says so, its repeats (raw signals:
 * after 0.4 s, and only short ones: an air conditioner's code goes out once).
 * held may be NULL.  Blocks.  0, -CZ_ENODEV, -CZ_ENOSYS (unsupported
 * protocol), -CZ_EINVAL, -CZ_EIO. */
int  cz_ir_send(const cz_ir_signal_t *s, cz_ir_held_fn held, void *arg);
/* The receiver interrupts on every edge, room light included: open it only
 * while waiting for a signal.  One user at a time (-CZ_EBUSY). */
int  cz_ir_rx_open(void);
void cz_ir_rx_close(void);
/* Wait for a key press of a remote: returns when it was quiet for 120 ms
 * after it, or after 1 s of a held key.  The number of durations, or
 * -CZ_ETIMEDOUT when nothing began within timeout_ms (-1: forever). */
int  cz_ir_rx_read(u32 *d, int max, int timeout_ms);
typedef struct {
    bool present, rx_open;
    const char *name;       /* "pwm", "pv"                                    */
    u32  sent, received, edges, tx_errors;
} cz_ir_info_t;
void cz_ir_info(cz_ir_info_t *out);
