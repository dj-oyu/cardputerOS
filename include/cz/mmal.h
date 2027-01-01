/* Generic MMAL client over the VCHIQ transport (M2 of the VideoCore work).
 *
 * The wire protocol here mirrors the documented Broadcom MMAL message layout
 * as published in the BSD-3-Clause Linux reference driver
 * (drivers/staging/vc04_services/interface/vchiq_arm/mmal-msg*.h, consulted
 * from tools/cache/ref/mmal/; no GPL code is copied - sizes and offsets were
 * re-measured independently against those headers before being pinned below).
 *
 * Scope: component / port / tunnel control plane, which is what both target
 * pipelines need:
 *
 *   video_decode ==(GPU tunnel)==> isp -> RGB565      (local playback, M3)
 *   camera / video_decode ==> video_encode            (streaming, later)
 *
 * Buffer submission/completion structures are defined here so M3 can add bulk
 * transfers without inventing its own ABI.  Bulk VCHIQ transfers themselves
 * are not part of M2 (docs/modules/vc.md).
 *
 * Power: nothing opens at boot.  cz_mmal_init() opens the service lazily and
 * cz_mmal_deinit() closes it again; while idle the receive path sleeps on a
 * wait queue woken only by the doorbell interrupt (no timers at all).
 * On emulated platforms every call returns -CZ_ENODEV cleanly.            */
#pragma once
#include <cz/types.h>
#include <cz/vchiq.h>

/* ---- service identity ------------------------------------------------------
 * The MMAL service fourcc is LOWERCASE 'mmal' built with the VCHIQ byte order
 * (first character in the top byte), exactly as upstream registers it; the
 * message magic uses the opposite packing.  Getting either wrong makes the
 * firmware take its fail_open path and answer OPEN with CLOSE.             */
#define CZ_MMAL_SERVICE_FOURCC   CZ_VCHIQ_FOURCC('m', 'm', 'a', 'l') /* 0x6d6d616c */
#define CZ_MMAL_VER              15          /* VC_MMAL_VER               */
#define CZ_MMAL_MIN_VER          10          /* VC_MMAL_MIN_VER           */
#define CZ_MMAL_MAGIC            0x6c616d6du /* 'm','m','a','l' packed LE */

_Static_assert(CZ_MMAL_SERVICE_FOURCC == 0x6d6d616cu, "MMAL service fourcc");
_Static_assert(CZ_MMAL_MAGIC == 0x6c616d6du, "MMAL message magic");

/* Message framing caps (upstream mmal-msg.h). */
#define CZ_MMAL_MSG_MAX_SIZE     512   /* header + payload on the wire      */
#define CZ_MMAL_MSG_MAX_PAYLOAD  488   /* 512 - 6 u32 of header             */
_Static_assert(CZ_MMAL_MSG_MAX_PAYLOAD == CZ_MMAL_MSG_MAX_SIZE - 24, "payload cap");

#define CZ_MMAL_EXTRADATA_MAX    128   /* MMAL_FORMAT_EXTRADATA_MAX_SIZE    */
#define CZ_MMAL_PARAM_SPACE_U32  96    /* MMAL_WORKER_PORT_PARAMETER_SPACE  */
#define CZ_MMAL_SHORT_DATA       128   /* MMAL_VC_SHORT_DATA                */
#define CZ_MMAL_EVENT_SPACE      256   /* MMAL_WORKER_EVENT_SPACE           */
#define CZ_MMAL_TIME_UNKNOWN     ((i64)(1ULL << 63)) /* MMAL_TIME_UNKNOWN  */

/* ---- wire enums -----------------------------------------------------------
 * Values are the published protocol numbers; they must never be renumbered. */
typedef enum {
    CZ_MM_MSG_QUIT = 1,
    CZ_MM_MSG_SERVICE_CLOSED,               /* 2  */
    CZ_MM_MSG_GET_VERSION,                  /* 3  */
    CZ_MM_MSG_COMPONENT_CREATE,             /* 4  */
    CZ_MM_MSG_COMPONENT_DESTROY,            /* 5  */
    CZ_MM_MSG_COMPONENT_ENABLE,             /* 6  */
    CZ_MM_MSG_COMPONENT_DISABLE,            /* 7  */
    CZ_MM_MSG_PORT_INFO_GET,                /* 8  */
    CZ_MM_MSG_PORT_INFO_SET,                /* 9  */
    CZ_MM_MSG_PORT_ACTION,                  /* 10 */
    CZ_MM_MSG_BUFFER_FROM_HOST,             /* 11 */
    CZ_MM_MSG_BUFFER_TO_HOST,               /* 12 */
    CZ_MM_MSG_GET_STATS,                    /* 13 */
    CZ_MM_MSG_PORT_PARAMETER_SET,           /* 14 */
    CZ_MM_MSG_PORT_PARAMETER_GET,           /* 15 */
    CZ_MM_MSG_EVENT_TO_HOST,                /* 16 */
} cz_mm_msg_type_t;

typedef enum {
    CZ_MM_STATUS_SUCCESS = 0,
    CZ_MM_STATUS_ENOMEM,
    CZ_MM_STATUS_ENOSPC,
    CZ_MM_STATUS_EINVAL,
    CZ_MM_STATUS_ENOSYS,
    CZ_MM_STATUS_ENOENT,
    CZ_MM_STATUS_ENXIO,
    CZ_MM_STATUS_EIO,
    CZ_MM_STATUS_ESPIPE,
    CZ_MM_STATUS_ECORRUPT,
    CZ_MM_STATUS_ENOTREADY,
    CZ_MM_STATUS_ECONFIG,
    CZ_MM_STATUS_EISCONN,
    CZ_MM_STATUS_ENOTCONN,
    CZ_MM_STATUS_EAGAIN,
    CZ_MM_STATUS_EFAULT,
} cz_mm_status_t;

/* Port types and elementary-stream types (published numbers). */
typedef enum {
    CZ_MMAL_PORT_UNKNOWN = 0,
    CZ_MMAL_PORT_CONTROL,
    CZ_MMAL_PORT_INPUT,
    CZ_MMAL_PORT_OUTPUT,
    CZ_MMAL_PORT_CLOCK,
} cz_mmal_port_type_t;

typedef enum {
    CZ_MMAL_ES_UNKNOWN = 0,
    CZ_MMAL_ES_CONTROL,
    CZ_MMAL_ES_AUDIO,
    CZ_MMAL_ES_VIDEO,
    CZ_MMAL_ES_SUBPICTURE,
} cz_mmal_es_type_t;

/* Port actions.  CONNECT / DISCONNECT are the GPU-internal tunnel verbs: the
 * VPU wires two ports together without any ARM buffers travelling.        */
typedef enum {
    CZ_MM_ACTION_UNKNOWN = 0,
    CZ_MM_ACTION_ENABLE,
    CZ_MM_ACTION_DISABLE,
    CZ_MM_ACTION_FLUSH,
    CZ_MM_ACTION_CONNECT,
    CZ_MM_ACTION_DISCONNECT,
    CZ_MM_ACTION_SET_REQUIREMENTS,
} cz_mm_action_t;

/* Port capabilities (published bit values). */
#define CZ_MMAL_PORT_CAP_PASSTHROUGH       0x01u
#define CZ_MMAL_PORT_CAP_ALLOCATION        0x02u
#define CZ_MMAL_PORT_CAP_EVENT_FORMAT      0x04u
/* Elementary-stream format flags. */
#define CZ_MMAL_ES_FLAG_FRAMED             (1u << 0)

/* Buffer header flags carried by MMAL_MSG_TYPE_BUFFER_* messages. */
#define CZ_MMAL_BH_FLAG_EOS                (1u << 0)
#define CZ_MMAL_BH_FLAG_FRAME_START        (1u << 1)
#define CZ_MMAL_BH_FLAG_FRAME_END          (1u << 2)
#define CZ_MMAL_BH_FLAG_KEYFRAME           (1u << 3)
#define CZ_MMAL_BH_FLAG_DISCONTINUITY      (1u << 4)
#define CZ_MMAL_BH_FLAG_CONFIG             (1u << 5)
#define CZ_MMAL_BH_FLAG_ENCRYPTED          (1u << 6)
#define CZ_MMAL_BH_FLAG_CODECSIDEINFO      (1u << 7)
#define CZ_MMAL_BH_FLAG_CORRUPTED          (1u << 9)
#define CZ_MMAL_BH_FLAG_TRANSMIT_FAILED    (1u << 10)

/* Event fourccs (MMAL_FOURCC packing: first character in the LOW byte). */
#define CZ_MMAL_EVENT_ERROR                0x4f525245u /* 'E','R','R','O' */
#define CZ_MMAL_EVENT_EOS                  0x534f4545u /* 'E','E','O','S' */
#define CZ_MMAL_EVENT_FORMAT_CHANGED       0x48434645u /* 'E','F','C','H' */
#define CZ_MMAL_EVENT_PARAMETER_CHANGED    0x48435045u /* 'E','P','C','H' */

/* Useful encodings for the M3 pipeline and later streaming.  Values come from
 * mmal-encodings.h with the MMAL_FOURCC packing (first character in the LOW
 * byte), and were re-measured against tools/cache/ref/mmal before pinning. */
#define CZ_MMAL_ENC_H264                   0x34363248u /* 'H','2','6','4'  MMAL_ENCODING_H264 */
#define CZ_MMAL_ENC_JPEG                   0x4745504Au /* 'J','P','E','G'  MMAL_ENCODING_JPEG */
#define CZ_MMAL_ENC_I420                   0x30323449u /* 'I','4','2','0'  MMAL_ENCODING_I420 */
#define CZ_MMAL_ENC_RGB565_ISP             0x32424752u /* 'R','G','B','2'  MMAL_ENCODING_RGB16 */
#define CZ_MMAL_ENC_OPAQUE                 0x5651504fu /* 'O','P','Q','V'  MMAL_ENCODING_OPAQUE */

/* H.264 encoding variants (MMAL_ENCODING_VARIANT_*).  The Annex-B stream we
 * feed uses DEFAULT; 'AVC1' is for length-prefixed streams, 'RAW ' for raw
 * NALs without start codes.                                              */
#define CZ_MMAL_ENC_VARIANT_H264_DEFAULT   0u
#define CZ_MMAL_ENC_VARIANT_H264_AVC1      0x31435641u /* 'A','V','C','1'  */
#define CZ_MMAL_ENC_VARIANT_H264_RAW       0x20574152u /* 'R','A','W',' '  */
_Static_assert(CZ_MMAL_ENC_H264 == ('H' | ('2' << 8) | ('6' << 16) | ('4' << 24)), "H264 fourcc");
_Static_assert(CZ_MMAL_ENC_I420 == ('I' | ('4' << 8) | ('2' << 16) | ('0' << 24)), "I420 fourcc");
_Static_assert(CZ_MMAL_ENC_RGB565_ISP == ('R' | ('G' << 8) | ('B' << 16) | ('2' << 24)), "RGB16 fourcc");
_Static_assert(CZ_MMAL_ENC_OPAQUE == ('O' | ('P' << 8) | ('Q' << 16) | ('V' << 24)), "OPAQUE fourcc");

/* ---- wire structures ------------------------------------------------------
 * The published ABI assumes 32-bit pointers and natural alignment; measured
 * against tools/cache/ref/mmal with the host LP64 compiler (the same rules as
 * aarch64), then pinned here.  Do not reorder fields: a wrong offset is a VPU
 * crash, not a compile error.                                               */

typedef struct { i32 x, y, width, height; }                 cz_mm_rect_t;
typedef struct { i32 numerator, denominator; }              cz_mm_fract_t;

typedef struct {
    u32 channels, sample_rate;
    u32 bits_per_sample, block_align;
}                                             cz_mm_audio_format_t;

typedef struct {
    u32 width, height;
    cz_mm_rect_t crop;
    cz_mm_fract_t frame_rate, par;
    u32 color_space;
}                                             cz_mm_video_format_t;

typedef struct { u32 x_offset, y_offset; }   cz_mm_subpicture_format_t;

typedef union {
    cz_mm_audio_format_t    audio;
    cz_mm_video_format_t    video;
    cz_mm_subpicture_format_t subpicture;
}                                             cz_mm_es_union_t;

/* The wire copy of MMAL_ES_FORMAT_T: all members are u32 (no host pointers). */
typedef struct {
    u32 type, encoding, encoding_variant;
    u32 es;                 /* bus address of a cz_mm_es_union_t on the VPU */
    u32 bitrate, flags;
    u32 extradata_size, extradata;
}                                             cz_mm_es_format_t;

/* The wire copy of MMAL_PORT_T (64 bytes exactly). */
typedef struct {
    u32 priv, name;
    u32 type;
    u16 index, index_all;
    u32 is_enabled, format;
    u32 buffer_num_min, buffer_size_min, buffer_alignment_min;
    u32 buffer_num_recommended, buffer_size_recommended;
    u32 buffer_num, buffer_size;
    u32 component, userdata, capabilities;
}                                             cz_mm_port_t;

typedef struct {
    u32 magic, type;
    u32 control_service;
    u32 context;            /* our per-message id; 0 means "unsolicited"     */
    u32 status;             /* cz_mm_status_t in replies                     */
    u32 padding;
}                                             cz_mm_header_t;

typedef struct { u32 flags, major, minor, minimum; }         cz_mm_version_t;

typedef struct {
    u32 client_component;   /* our component pool slot                       */
    char name[128];
    u32 pid;
}                                             cz_mm_comp_create_t;

typedef struct {
    u32 status, component_handle;
    u32 input_num, output_num, clock_num;
}                                             cz_mm_comp_create_reply_t;

typedef struct { u32 component_handle; }     cz_mm_comp_handle_t;   /* destroy/enable/disable */
typedef struct { u32 status; }               cz_mm_simple_reply_t;  /* every simple verb      */

typedef struct {
    u32 component_handle;
    u32 port_type;
    u32 index;
}                                             cz_mm_port_info_get_t;

typedef struct {
    u32 status, component_handle, port_type, port_index;
    i32 found;
    u32 port_handle;
    cz_mm_port_t port;
    cz_mm_es_format_t format;
    cz_mm_es_union_t es;
    u8 extradata[CZ_MMAL_EXTRADATA_MAX];
}                                             cz_mm_port_info_reply_t;

typedef struct {
    u32 component_handle, port_type, port_index;
    cz_mm_port_t port;
    cz_mm_es_format_t format;
    cz_mm_es_union_t es;
    u8 extradata[CZ_MMAL_EXTRADATA_MAX];
}                                             cz_mm_port_info_set_t;

/* ENABLE / DISABLE / FLUSH carry the full port structure. */
typedef struct {
    u32 component_handle, port_handle, action;
    cz_mm_port_t port;
}                                             cz_mm_action_port_t;

/* CONNECT / DISCONNECT carry only handles - the GPU-internal tunnel. */
typedef struct {
    u32 component_handle, port_handle, action;
    u32 connect_component_handle, connect_port_handle;
}                                             cz_mm_action_handle_t;

typedef struct {
    u32 component_handle, port_handle, id, size;
    u32 value[CZ_MMAL_PARAM_SPACE_U32];
}                                             cz_mm_param_set_t;

typedef struct {
    u32 component_handle, port_handle, id, size;
}                                             cz_mm_param_get_t;

typedef struct {
    u32 status, id, size;
    u32 value[CZ_MMAL_PARAM_SPACE_U32];
}                                             cz_mm_param_get_reply_t;

/* Control block that travels back with a buffer (private data). */
typedef struct {
    u32 magic, component_handle, port_handle, client_context;
}                                             cz_mm_driver_buffer_t;

/* The wire copy of MMAL_BUFFER_HEADER_T. */
typedef struct {
    u32 next, priv, cmd;
    u32 data, alloc_size, length, offset, flags;
    i64 pts, dts;
    u32 type, user_data;
}                                             cz_mm_buffer_header_t;

typedef union {
    struct {
        u32 planes;
        u32 offset[4], pitch[4];
        u32 flags;
    } video;
}                                             cz_mm_bh_type_specific_t;

/* BUFFER_FROM_HOST request (and the mirror used by BUFFER_TO_HOST replies:
 * the VPU echoes drvbuf and the front of the buffer header). */
typedef struct {
    cz_mm_driver_buffer_t drvbuf;
    cz_mm_driver_buffer_t drvbuf_ref;
    cz_mm_buffer_header_t buffer_header;
    cz_mm_bh_type_specific_t buffer_header_type_specific;
    i32 is_zero_copy, has_reference;
    u32 payload_in_message;
    u8 short_data[CZ_MMAL_SHORT_DATA];
}                                             cz_mm_buffer_msg_t;

typedef struct {
    u32 client_component;
    u32 port_type, port_num;
    u32 cmd, length;
    u8 data[CZ_MMAL_EVENT_SPACE];
    u32 delayed_buffer;
}                                             cz_mm_event_msg_t;

/* Payload of MMAL_EVENT_FORMAT_CHANGED ('ECHF' in wire order).  Sizes follow
 * mmal-msg.h: four buffer numbers, an es pointer, the wire es format, the
 * inline geometry union and extradata - 224 bytes, inside the 256-byte event
 * space, so a format change never needs a bulk receive (the reference driver
 * calls that case "NOT SUPPORTED").  A worker may send fewer bytes than the
 * whole structure; drivers/vc/mmal.c then fills what arrived into a zeroed
 * copy.                                                                  */
typedef struct {
    u32 buffer_size_min, buffer_num_min;
    u32 buffer_size_recommended, buffer_num_recommended;
    u32 es_ptr;
    cz_mm_es_format_t format;
    cz_mm_es_union_t es;
    u8 extradata[CZ_MMAL_EXTRADATA_MAX];
}                                             cz_mm_fmt_changed_t;
_Static_assert(sizeof(cz_mm_fmt_changed_t) == 224, "format-changed payload");
_Static_assert(offsetof(cz_mm_fmt_changed_t, format) == 20, "fc format");
_Static_assert(offsetof(cz_mm_fmt_changed_t, es) == 52, "fc es");
_Static_assert(offsetof(cz_mm_fmt_changed_t, extradata) == 96, "fc extradata");
_Static_assert(sizeof(cz_mm_fmt_changed_t) <= CZ_MMAL_EVENT_SPACE, "fc fits events");

/* One whole MMAL message; every member fits inside the 488-byte payload cap. */
typedef struct {
    cz_mm_header_t h;
    union {
        cz_mm_version_t version;
        cz_mm_comp_create_t component_create;
        cz_mm_comp_create_reply_t component_create_reply;
        cz_mm_comp_handle_t component_handle;
        cz_mm_simple_reply_t simple_reply;      /* destroy / enable / disable */
        cz_mm_simple_reply_t port_action_reply; /* PORT_ACTION answers       */
        cz_mm_simple_reply_t parameter_set_reply;
        cz_mm_port_info_get_t port_info_get;
        cz_mm_port_info_reply_t port_info_reply;
        cz_mm_port_info_set_t port_info_set;
        cz_mm_action_port_t action_port;
        cz_mm_action_handle_t action_handle;
        cz_mm_buffer_msg_t buffer_from_host;
        cz_mm_param_set_t parameter_set;
        cz_mm_param_get_t parameter_get;
        cz_mm_param_get_reply_t parameter_get_reply;
        cz_mm_event_msg_t event_to_host;
        u8 payload[CZ_MMAL_MSG_MAX_PAYLOAD];
    } u;
}                                             cz_mm_msg_t;

/* Wire ABI pins (measured against tools/cache/ref/mmal, LP64 = aarch64). */
_Static_assert(sizeof(cz_mm_rect_t) == 16, "rect");
_Static_assert(sizeof(cz_mm_fract_t) == 8, "fract");
_Static_assert(sizeof(cz_mm_video_format_t) == 44, "video format");
_Static_assert(sizeof(cz_mm_audio_format_t) == 16, "audio format");
_Static_assert(sizeof(cz_mm_es_union_t) == 44, "es union");
_Static_assert(sizeof(cz_mm_es_format_t) == 32, "wire es format");
_Static_assert(offsetof(cz_mm_es_format_t, es) == 12, "es field");
_Static_assert(offsetof(cz_mm_es_format_t, extradata) == 28, "extradata field");
_Static_assert(sizeof(cz_mm_port_t) == 64, "wire port");
_Static_assert(offsetof(cz_mm_port_t, index) == 12, "port index");
_Static_assert(offsetof(cz_mm_port_t, index_all) == 14, "port index_all");
_Static_assert(offsetof(cz_mm_port_t, is_enabled) == 16, "port enabled");
_Static_assert(offsetof(cz_mm_port_t, buffer_num_min) == 24, "buf num min");
_Static_assert(offsetof(cz_mm_port_t, buffer_num) == 44, "buf num");
_Static_assert(offsetof(cz_mm_port_t, capabilities) == 60, "capabilities");
_Static_assert(sizeof(cz_mm_header_t) == 24, "message header");
_Static_assert(offsetof(cz_mm_header_t, type) == 4, "header type");
_Static_assert(offsetof(cz_mm_header_t, control_service) == 8, "control service");
_Static_assert(offsetof(cz_mm_header_t, context) == 12, "header context");
_Static_assert(offsetof(cz_mm_header_t, status) == 16, "header status");
_Static_assert(sizeof(cz_mm_version_t) == 16, "version payload");
_Static_assert(sizeof(cz_mm_comp_create_t) == 136, "create");
_Static_assert(offsetof(cz_mm_comp_create_t, pid) == 132, "create pid");
_Static_assert(sizeof(cz_mm_comp_create_reply_t) == 20, "create reply");
_Static_assert(sizeof(cz_mm_comp_handle_t) == 4, "component handle");
_Static_assert(sizeof(cz_mm_simple_reply_t) == 4, "simple reply");
_Static_assert(sizeof(cz_mm_port_info_get_t) == 12, "port info get");
_Static_assert(sizeof(cz_mm_port_info_reply_t) == 292, "port info reply");
_Static_assert(offsetof(cz_mm_port_info_reply_t, port_handle) == 20, "port handle");
_Static_assert(offsetof(cz_mm_port_info_reply_t, port) == 24, "port body");
_Static_assert(offsetof(cz_mm_port_info_reply_t, format) == 88, "reply format");
_Static_assert(offsetof(cz_mm_port_info_reply_t, es) == 120, "reply es");
_Static_assert(offsetof(cz_mm_port_info_reply_t, extradata) == 164, "reply extradata");
_Static_assert(sizeof(cz_mm_port_info_set_t) == 280, "port info set");
_Static_assert(sizeof(cz_mm_action_port_t) == 76, "action with port");
_Static_assert(offsetof(cz_mm_action_port_t, port) == 12, "action port body");
_Static_assert(sizeof(cz_mm_action_handle_t) == 20, "action with handles");
_Static_assert(offsetof(cz_mm_action_handle_t, connect_component_handle) == 12, "tunnel comp");
_Static_assert(offsetof(cz_mm_action_handle_t, connect_port_handle) == 16, "tunnel port");
_Static_assert(sizeof(cz_mm_driver_buffer_t) == 16, "driver buffer");
_Static_assert(sizeof(cz_mm_buffer_header_t) == 56, "buffer header");
_Static_assert(offsetof(cz_mm_buffer_header_t, pts) == 32, "buffer pts");
_Static_assert(offsetof(cz_mm_buffer_header_t, dts) == 40, "buffer dts");
_Static_assert(offsetof(cz_mm_buffer_header_t, user_data) == 52, "buffer user data");
_Static_assert(sizeof(cz_mm_bh_type_specific_t) == 40, "buffer type specific");
_Static_assert(sizeof(cz_mm_buffer_msg_t) == 272, "buffer message");
_Static_assert(offsetof(cz_mm_buffer_msg_t, drvbuf) == 0, "bfh drvbuf");
_Static_assert(offsetof(cz_mm_buffer_msg_t, drvbuf_ref) == 16, "bfh ref");
_Static_assert(offsetof(cz_mm_buffer_msg_t, buffer_header) == 32, "bfh header");
_Static_assert(offsetof(cz_mm_buffer_msg_t, buffer_header_type_specific) == 88, "bfh ts");
_Static_assert(offsetof(cz_mm_buffer_msg_t, is_zero_copy) == 128, "bfh zero copy");
_Static_assert(offsetof(cz_mm_buffer_msg_t, has_reference) == 132, "bfh reference");
_Static_assert(offsetof(cz_mm_buffer_msg_t, payload_in_message) == 136, "bfh payload flag");
_Static_assert(offsetof(cz_mm_buffer_msg_t, short_data) == 140, "bfh short data");
_Static_assert(sizeof(cz_mm_param_set_t) == 400, "parameter set");
_Static_assert(offsetof(cz_mm_param_set_t, value) == 16, "parameter set value");
_Static_assert(sizeof(cz_mm_param_get_t) == 16, "parameter get");
_Static_assert(sizeof(cz_mm_param_get_reply_t) == 396, "parameter get reply");
_Static_assert(offsetof(cz_mm_param_get_reply_t, value) == 12, "parameter get value");
_Static_assert(offsetof(cz_mm_msg_t, h) == 0, "message header offset");
_Static_assert(offsetof(cz_mm_msg_t, u) == 24, "message payload offset");
_Static_assert(sizeof(cz_mm_msg_t) <= CZ_MMAL_MSG_MAX_SIZE, "message fits the wire cap");
_Static_assert(sizeof(((cz_mm_msg_t *)0)->u.parameter_set) <= CZ_MMAL_MSG_MAX_PAYLOAD, "param set payload");

/* ---- client objects -------------------------------------------------------
 * Components live in a small static pool (no heap churn at runtime): enough
 * for the decode -> isp -> encode pipeline plus camera in one tree.        */
#define CZ_MMAL_MAX_COMPONENTS  6
#define CZ_MMAL_MAX_PORTS       4   /* inputs / outputs / clocks per component */

typedef struct cz_mmal_component cz_mmal_component_t;

typedef struct {
    u32 handle;             /* the VPU port handle (valid after port_info_get) */
    u32 type, index;        /* cz_mmal_port_type_t + position in its list      */
    bool enabled;
    cz_mmal_component_t *component;
    /* GPU tunnel partner; non-zero while connected. */
    u32 peer_component, peer_port;
    /* Buffer requirements as reported by the component / set by us. */
    u32 buffer_num_min, buffer_size_min, buffer_alignment_min;
    u32 buffer_num_recommended, buffer_size_recommended;
    u32 buffer_num, buffer_size;
    /* Elementary-stream format cache (port_info_get fills it). */
    u32 fmt_type, encoding, encoding_variant, bitrate, flags;
    cz_mm_es_union_t es;
    u32 extradata_size;
    u8 extradata[CZ_MMAL_EXTRADATA_MAX];
    bool zero_copy;         /* buffers are SMEM handles, nothing is copied   */
} cz_mmal_port_t;

struct cz_mmal_component {
    bool in_use;
    bool enabled;
    u32 handle;             /* VideoCore component handle                    */
    u32 inputs, outputs, clocks;
    char name[32];
    cz_mmal_port_t control;
    cz_mmal_port_t input[CZ_MMAL_MAX_PORTS];
    cz_mmal_port_t output[CZ_MMAL_MAX_PORTS];
    cz_mmal_port_t clock[CZ_MMAL_MAX_PORTS];
};

/* Client-side buffer descriptor for M3: data is the bus address of a DMA
 * buffer (VPU pointers are 32-bit), timestamps use CZ_MMAL_TIME_UNKNOWN. */
/* Client-side buffer descriptor for M3: data is the bus address of a DMA
 * buffer (VPU pointers are 32-bit), timestamps use CZ_MMAL_TIME_UNKNOWN.
 * `ts_*` mirrors MMAL_BUFFER_HEADER_T type_specific.video, which the VPU sends
 * with a decoded picture: real plane offsets and pitches (they can be padded,
 * so a caller must never assume contiguous packing).  ts_valid is only set by
 * drivers/vc/mmal.c when the message carried that block.                   */
typedef struct {
    u32 data_bus;
    u32 alloc_size;
    u32 length, offset, flags;
    i64 pts, dts;
    u32 user_data;
    u32 ts_valid;          /* planes/offsets/pitches came from the VPU      */
    u32 ts_planes;
    u32 ts_offset[4], ts_pitch[4];
} cz_mmal_buffer_t;

/* Map a wire status onto our error space (0 for success). */
int cz_mmal_status_to_err(u32 status);

/* ---- lifecycle ------------------------------------------------------------
 * Lazy and power-safe: open only on demand, close cleanly afterwards.       */
int cz_mmal_init(void);            /* connect VCHIQ + open 'mmal'; refcounted */
int cz_mmal_deinit(void);          /* close when refs == 0 && no components   */
/* Serialize streaming callers (H.264, HW JPEG, probe) that share the single
 * VCHIQ MMAL bulk FIFO so concurrent threads cannot interleave or drain each
 * other's frames.  Calls cz_mmal_init() / cz_mmal_deinit() under the lock. */
int  cz_mmal_session_acquire(void);
void cz_mmal_session_release(void);
/* Return cz_mmal_deinit()'s result when a caller needs proof of closure. */
int  cz_mmal_session_release_checked(void);
bool cz_mmal_is_open(void);
/* Component-pool inspector for diagnostics (`mmal status`); NULL past the end. */
cz_mmal_component_t *cz_mmal_slot(unsigned idx);

/* Pick which VCHIQ service name to open.  Default is the lowercase 'mmal'
 * used by upstream MMAL clients; a firmware build that registers a variant
 * can be reached with cz_mmal_set_service_fourcc() (pass 0 to go back) or
 * the setting "mmal.fourcc".  Call before init, or after closing the service.
 * This exists because real builds differ; it changes nothing else.         */
void cz_mmal_set_service_fourcc(u32 fourcc);

/* Ask for another protocol revision on OPEN - a diagnostic for builds whose
 * tunnel verbs live under a different version (settings "mmal.version" and
 * "mmal.min_version" do the same at boot).  0/0 restores the pinned pair.  */
void cz_mmal_set_requested_versions(short version, short minimum);

/* GET_VERSION: firmware MMAL version (major/minor/minimum). */
int cz_mmal_version(u32 *major, u32 *minor, u32 *minimum);

/* ---- components ----------------------------------------------------------- */
int cz_mmal_component_create(const char *name, cz_mmal_component_t **out);
int cz_mmal_component_destroy(cz_mmal_component_t *comp);
int cz_mmal_component_enable(cz_mmal_component_t *comp);
int cz_mmal_component_disable(cz_mmal_component_t *comp);

/* ---- ports ---------------------------------------------------------------- */
cz_mmal_port_t *cz_mmal_port(cz_mmal_component_t *comp, cz_mmal_port_type_t type, unsigned index);

/* port_info_get / _set move the whole port + es format.  set pushes the
 * cached client values (buffer_num/_size, format, es, extradata_size).      */
int cz_mmal_port_info_get(cz_mmal_port_t *port);
int cz_mmal_port_info_set(cz_mmal_port_t *port);
/* A port that was disabled by the VPU comes back with its requirements; this
 * helper re-reads them into the cache after an action.                      */
int cz_mmal_port_refresh(cz_mmal_port_t *port);

int cz_mmal_port_enable(cz_mmal_port_t *port);
int cz_mmal_port_disable(cz_mmal_port_t *port);

/* Ask the VPU to adopt the port's current buffer requirements from the cache
 * (MMAL_MSG_PORT_ACTION_TYPE_SET_REQUIREMENTS).  Upstream clients do this for
 * pass-through chains; measured here as part of tunnel bring-up.          */
int cz_mmal_port_set_requirements(cz_mmal_port_t *port);

/* GPU-internal MMAL tunnel: wires an output port to an input port inside the
 * VPU (no ARM buffers move).  connect() copies the source format onto the
 * destination, then CONNECT; disconnect() is the reverse order.            */
int cz_mmal_port_connect(cz_mmal_port_t *out_port, cz_mmal_port_t *in_port);
int cz_mmal_port_disconnect(cz_mmal_port_t *out_port);

/* Port parameters (MMAL_MSG_TYPE_PORT_PARAMETER_SET / _GET). */
int cz_mmal_port_parameter_set(cz_mmal_port_t *port, u32 id, const void *value, u32 size);
int cz_mmal_port_parameter_get(cz_mmal_port_t *port, u32 id, void *value, u32 *size);

#define CZ_MMAL_PARAM_ZERO_COPY 4u      /* common group, a 32-bit boolean    */

/* Let the VideoCore read and write the port's buffers itself instead of by bulk copies.  Only while the
 * port is disabled.  From then on cz_mmal_buffer_t.data_bus is a handle of cz_smem_lend(), and
 * cz_mmal_port_wait() returns the header alone: the picture is already in the lent memory, where the
 * caller must invalidate the CPU cache before it reads.  <0: refused, the port still copies.        */
int cz_mmal_port_zero_copy(cz_mmal_port_t *port, bool on);

/* Bring-up diagnostics: send a PORT_ACTION of any type using either wire
 * shape (the port structure, or the two handles).  These exist because
 * firmware builds differ in what they answer; the normal verbs above stay
 * the supported path.  Returns the mapped error, or 0 on a success status. */
int cz_mmal_port_action_with_port(cz_mmal_port_t *port, cz_mm_action_t action);
int cz_mmal_ports_action_with_handles(cz_mmal_port_t *out_port, cz_mm_action_t action,
                                      cz_mmal_component_t *peer_comp, unsigned peer_port_type,
                                      unsigned peer_port_index);

/* ---- buffer helpers ready for M3 ------------------------------------------
 * Pure conversions between our descriptor and the wire shapes; they make no
 * RPC, so host tests can cover them without a VPU.                         */
void cz_mmal_buffer_fill_wire(const cz_mmal_buffer_t *b, cz_mm_buffer_header_t *out);
void cz_mmal_buffer_parse_wire(const cz_mm_buffer_header_t *in, cz_mmal_buffer_t *out);

/* ---- buffer streaming (M3: real H.264 through 'video_decode') ----------
 * What came back while a session waited on one of its ports.  The wire has no
 * id on buffers: an echoed drvbuf.magic tells a buffer (MMAL_MAGIC) from an
 * event (anything else), exactly as the reference driver discriminates them. */
typedef enum {
    CZ_MM_IN_FRAME = 1,        /* buffer header + pixel / bitstream bytes     */
    CZ_MM_IN_FORMAT_CHANGED,   /* output geometry changed - reconfigure there */
    CZ_MM_IN_EOS,              /* stream end                                  */
    CZ_MM_IN_EVENT,            /* any other event fourcc (see cz_mmal_last_event) */
    CZ_MM_IN_OTHER_PORT,       /* buffer returned for a sibling port (e.g. input) */
} cz_mm_incoming_t;

/* Move one buffer toward the VPU with BUFFER_FROM_HOST:
 *  - an INPUT port sends its payload: b->length bytes travel by bulk TX from
 *    dma (a cz_dma_alloc() range; formal/cbmc_addr_harness.c), or inline in
 *    short_data when the port is OPAQUE / a clock and the payload is small.
 *  - an OUTPUT port queues itself for receipt with length 0 (no bulk).
 * Nothing is answered for this message; what comes back later is the matching
 * BUFFER_TO_HOST.  0 once it is on the wire, <0 on a failed send/transfer. */
int cz_mmal_buf_send(cz_mmal_port_t *port, const cz_mmal_buffer_t *b,
                     const void *dma, int timeout_ms);

/* Wait for one frame or event on `port`.  For CZ_MM_IN_FRAME the header lands
 * in *hdr and the payload in dst_dma (at least dst_alloc bytes, following
 * cz_vchiq_bulk_read's buffer contract). The payload is ready for CPU use.
 * Do not invalidate it again. Short messages are copied by the CPU.
 * For CZ_MM_IN_FORMAT_CHANGED *fmt holds the published geometry and
 * requirements, which this call also copies into the port cache so the caller
 * can push them with cz_mmal_port_info_set().  A zero-length buffer carrying
 * EOS keeps the bulk FIFO ordered with a dummy receive, like upstream.
 * -CZ_ESHUTDOWN after bulk RX requires holding the destination until service
 * closure. Returns a cz_mm_incoming_t (>0) or -CZ_E* (-CZ_ETIMEDOUT means "nothing"). */
int cz_mmal_port_wait(cz_mmal_port_t *port, cz_mmal_buffer_t *hdr, void *dst_dma,
                      unsigned dst_alloc, cz_mm_fmt_changed_t *fmt, int timeout_ms);

/* Fourcc of the last EVENT_TO_HOST that was not a format change (0 none). */
u32 cz_mmal_last_event(void);

/* Drain messages nobody asked for (late replies, events) without sleeping. */
void cz_mmal_drain(void);

/* Post one small buffer whose payload travels inside the message
 * (MMAL_VC_SHORT_DATA).  Upstream does this for opaque and clock ports, which
 * means no bulk registration is needed - it is enough to get the VPU's port
 * waiting for data.  A length of 0 posts an empty header.  The message is
 * asynchronous: no reply is expected, and whatever comes back later is
 * drained by the next RPC.  Returns 0 once the message is on the wire.     */
int cz_mmal_port_post_short(cz_mmal_port_t *port, const void *data, unsigned len);
