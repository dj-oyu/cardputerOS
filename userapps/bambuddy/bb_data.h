/* Bambuddy model: 3D-printer HTTP JSON parsing, request building and the
 * built-in demo state (owner: apps/bambuddy).
 *
 * This file is pure data logic - no sockets, no UI - so it is unit tested
 * directly on the host (tests/host/bambuddy).  The API contract we speak to
 * configured printers (documented in docs/modules/bambuddy.md):
 *
 *   GET /api/v1/printers                {"printers":[{"id":"..","name":".."}]}
 *   GET /api/v1/printers/<id>/status    {"name":"..", "state":"printing|idle|
 *        pause|error|offline", "progress_percent":0..100, "remaining_minutes",
 *        "nozzle_temp"/"nozzle_target"/"bed_temp"/"bed_target" (deg C, float),
 *        "layer_current"/"layer_total",
 *        "ams":[{"slot":0,"color":"AABBCC","material":"PLA"}, .. up to 4]}
 *
 * Auth (settings bambuddy.api_key / bambuddy.token): X-API-Key when api_key
 * is set, else Authorization: Bearer when token is set, else none.  Secrets
 * are NEVER printed anywhere: bb_auth_mode() only names the mode. */
#pragma once
#include <cz/types.h>

#define BB_MAX_PRINTERS 4
#define BB_MAX_ARCHIVES 10
#define BB_ID_MAX       24
#define BB_NAME_MAX     24
#define BB_STATE_MAX    24
#define BB_MATERIAL_MAX 12

typedef struct {
    int  id;
    char name[32];
    char status[16];
    int  layers;
    u16  color_rgb;
} bb_archive_t;

typedef struct {
    char id[BB_ID_MAX];
    char name[BB_NAME_MAX];
} bb_printer_t;

typedef struct {
    bool present;
    u16  rgb;              /* RGB565 chip colour from the hex "RRGGBB" */
    char material[BB_MATERIAL_MAX];
} bb_ams_t;

typedef struct {
    bool valid;                        /* a status was parsed into this */
    char name[BB_NAME_MAX];
    char state[BB_STATE_MAX];
    int  progress;                     /* percent 0..100, -1 unknown */
    int  remain_min;                    /* minutes to finish, -1 unknown */
    int  nozzle_x10, nozzle_target_x10; /* deg C * 10, -1 unknown */
    int  bed_x10, bed_target_x10;
    int  layer_cur, layer_total;        /* -1 unknown */
    bb_ams_t ams[4];
    int ams_count;                      /* number of present slots */
} bb_status_t;

/* Parse the printer list.  Returns the count (>=0, clamped to max) or
 * -CZ_EINVAL for malformed JSON. */
int bb_parse_printers(const char *json, bb_printer_t *out, int max);

/* Parse print history list (/api/v1/archives/?limit=N). Returns count or -CZ_EINVAL. */
int bb_parse_archives(const char *json, bb_archive_t *out, int max);

/* Parse one printer status.  0 on success, -CZ_EINVAL if the JSON is not an
 * object at all.  Missing fields become "unknown" (-1 / empty strings), and
 * values are clamped (progress 0..100, at most 4 AMS slots). */
int bb_parse_status(const char *json, bb_status_t *out);

/* Split "http://host[:port]" into host (dotted quad or name) and port
 * (default 80).  0 on success, -CZ_EINVAL otherwise (https and anything
 * non-http is rejected so secrets can never leak to a wrong endpoint). */
int bb_split_url(const char *url, char *host, size_t host_n, int *port);

/* The status path for a printer id. */
int bb_status_path(const char *printer_id, char *out, size_t n);

/* Build the full HTTP/1.1 GET request (headers + blank line) into buf.
 * Returns the byte count or -CZ_EINVAL/-CZ_ENOSPC.  api_key is sent as
 * X-API-Key and token as Authorization: Bearer when non-empty. */
int bb_build_request(const char *host, int port, const char *path,
                     const char *api_key, const char *token,
                     char *buf, size_t n);

/* "none" / "api_key" / "bearer" - NEVER the secret itself. */
const char *bb_auth_mode(const char *api_key, const char *token);

/* One-line human summary of a status for `bambuddy status`
 * ("printing 42% eta 1h23m nozzle 210/220 bed 60/85 L7/18"); contains no
 * settings, no secrets. */
void bb_status_line(const bb_status_t *st, char *out, size_t n);

/* Fill out with the rich built-in demo state (offline verification /
 * screenshots). */
void bb_demo_status(bb_status_t *out);
