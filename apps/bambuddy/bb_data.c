/* Bambuddy model implementation (owner: apps/bambuddy). */
#include "bb_data.h"
#include <cz/gfx.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "cJSON.h"

/* ---- small shared helpers ---------------------------------------------- */
static void copy_str(const cJSON *item, char *out, size_t n)
{
    out[0] = 0;
    if (cJSON_IsString(item)) {
        snprintf(out, n, "%s", item->valuestring);
    } else if (cJSON_IsNumber(item)) {
        snprintf(out, n, "%d", (int)item->valuedouble);
    }
}

/* Number with unknown -> -1, clamped to [lo,hi] on success. */
static int get_num(const cJSON *obj, const char *key, int lo, int hi)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(it))
        return -1;
    double v = it->valuedouble;
    if (v < lo)
        v = lo;
    if (v > hi)
        v = hi;
    return (int)(v >= 0 ? v + 0.5 : v - 0.5);
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* Two hex chars -> byte, -1 on a bad digit. */
static int hex_byte(const char *s)
{
    int hi = hex_digit(s[0]), lo = hex_digit(s[1]);
    if (hi < 0 || lo < 0)
        return -1;
    return (hi << 4) | lo;
}

static u16 hex6_to_565(const char *hex)
{
    int r = hex_byte(hex), g = hex_byte(hex + 2), b = hex_byte(hex + 4);
    if (r < 0 || g < 0 || b < 0)
        return 0;
    return CZ_RGB(r, g, b);
}

/* Temperature in tenths of a degree, unknown -> -1. */
static int get_num_x10(const cJSON *obj, const char *key, int hi_x10)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(it))
        return -1;
    double v = it->valuedouble * 10.0;
    if (v < 0)
        v = 0;
    if (v > hi_x10)
        v = hi_x10;
    return (int)(v + 0.5);
}

static u16 demo_rgb(int slot)
{
    const int r[4] = { 255, 40, 250, 180 }, g[4] = { 90, 120, 220, 60 }, b[4] = { 40, 255, 60, 220 };
    return (u16)(((r[slot] & 0xF8) << 8) | ((g[slot] & 0xFC) << 3) | (b[slot] >> 3));
}

/* ---- printers ----------------------------------------------------------- */
int bb_parse_printers(const char *json, bb_printer_t *out, int max)
{
    cJSON *root = cJSON_Parse(json);
    if (!root)
        return -CZ_EINVAL;
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "printers");
    if (!cJSON_IsArray(list)) {
        /* tolerate a bare array too */
        list = cJSON_IsArray(root) ? root : NULL;
    }
    int n = 0;
    if (list) {
        const cJSON *e = NULL;
        cJSON_ArrayForEach(e, list) {
            if (n >= max)
                break;
            copy_str(cJSON_GetObjectItemCaseSensitive(e, "id"), out[n].id, BB_ID_MAX);
            copy_str(cJSON_GetObjectItemCaseSensitive(e, "name"), out[n].name, BB_NAME_MAX);
            if (!out[n].name[0])
                snprintf(out[n].name, BB_NAME_MAX, "%s", out[n].id);
            n++;
        }
    }
    cJSON_Delete(root);
    return list ? n : -CZ_EINVAL;
}

int bb_parse_archives(const char *json, bb_archive_t *out, int max)
{
    if (!json || !out || max <= 0)
        return -CZ_EINVAL;
    cJSON *root = cJSON_Parse(json);
    if (!root)
        return -CZ_EINVAL;
    const cJSON *arr = cJSON_IsArray(root) ? root
                       : cJSON_GetObjectItemCaseSensitive(root, "items");
    if (!cJSON_IsArray(arr)) {
        cJSON_Delete(root);
        return -CZ_EINVAL;
    }
    int n = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        if (n >= max) break;
        if (!cJSON_IsObject(it)) continue;
        const cJSON *jid = cJSON_GetObjectItemCaseSensitive(it, "id");
        if (!cJSON_IsNumber(jid)) continue;
        bb_archive_t *a = &out[n++];
        memset(a, 0, sizeof *a);
        a->id = (int)jid->valuedouble;
        const cJSON *nm = cJSON_GetObjectItemCaseSensitive(it, "print_name");
        if (!cJSON_IsString(nm) || !nm->valuestring[0])
            nm = cJSON_GetObjectItemCaseSensitive(it, "filename");
        copy_str(nm, a->name, sizeof a->name);
        copy_str(cJSON_GetObjectItemCaseSensitive(it, "status"), a->status, sizeof a->status);
        const cJSON *ly = cJSON_GetObjectItemCaseSensitive(it, "total_layers");
        a->layers = cJSON_IsNumber(ly) ? (int)ly->valuedouble : 0;
        const cJSON *fc = cJSON_GetObjectItemCaseSensitive(it, "filament_color");
        const char *cs = cJSON_IsString(fc) ? fc->valuestring : NULL;
        if (cs && cs[0] == '#') cs++;
        a->color_rgb = (cs && strlen(cs) >= 6) ? hex6_to_565(cs) : CZ_RGB(70, 210, 130);
    }
    cJSON_Delete(root);
    return n;
}

/* ---- status ------------------------------------------------------------- */
static void parse_ams_trays(const cJSON *trays, bb_status_t *out)
{
    int slot = 0;
    const cJSON *t = NULL;
    cJSON_ArrayForEach(t, trays) {
        if (slot >= 4)
            break;
        const cJSON *ex = cJSON_GetObjectItemCaseSensitive(t, "exists");
        const cJSON *mat = cJSON_GetObjectItemCaseSensitive(t, "tray_type");
        if (cJSON_IsFalse(ex) || !cJSON_IsString(mat) || !mat->valuestring[0]) {
            slot++;
            continue;
        }
        bb_ams_t *a = &out->ams[slot++];
        a->present = true;
        a->rgb = 0xFFFF;
        const cJSON *col = cJSON_GetObjectItemCaseSensitive(t, "tray_color");
        if (cJSON_IsString(col) && strlen(col->valuestring) >= 6)
            a->rgb = hex6_to_565(col->valuestring);
        copy_str(mat, a->material, BB_MATERIAL_MAX);
        out->ams_count++;
    }
}

static void parse_ams(const cJSON *root, bb_status_t *out)
{
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "ams");
    out->ams_count = 0;
    if (!cJSON_IsArray(arr))
        return;
    const cJSON *unit0 = cJSON_GetArrayItem(arr, 0);
    const cJSON *trays = cJSON_IsObject(unit0) ? cJSON_GetObjectItemCaseSensitive(unit0, "tray") : NULL;
    if (cJSON_IsArray(trays)) {
        parse_ams_trays(trays, out);
        return;
    }
    int slot = 0;
    const cJSON *e = NULL;
    cJSON_ArrayForEach(e, arr) {
        if (slot >= 4)
            break;
        bb_ams_t *a = &out->ams[slot];
        a->present = true;
        a->rgb = 0xFFFF;
        const cJSON *col = cJSON_GetObjectItemCaseSensitive(e, "color");
        if (cJSON_IsString(col) && strlen(col->valuestring) == 6)
            a->rgb = hex6_to_565(col->valuestring);
        copy_str(cJSON_GetObjectItemCaseSensitive(e, "material"), a->material, BB_MATERIAL_MAX);
        const cJSON *s = cJSON_GetObjectItemCaseSensitive(e, "slot");
        if (cJSON_IsNumber(s)) {
            int want = get_num(e, "slot", 0, 3);
            if (want >= 0 && want < 4 && want != slot)
                continue;  /* keep positional order, skip odd slots */
        }
        slot++;
        out->ams_count++;
    }
}

static int get_num2(const cJSON *obj, const char *k1, const char *k2, int lo, int hi)
{
    int v = get_num(obj, k1, lo, hi);
    return v >= 0 ? v : get_num(obj, k2, lo, hi);
}

static int get_temp2(const cJSON *root, const cJSON *temps, const char *k1, const char *k2, int hi)
{
    int v = temps ? get_num_x10(temps, k2, hi) : -1;
    return v >= 0 ? v : get_num_x10(root, k1, hi);
}

int bb_parse_status(const char *json, bb_status_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *root = cJSON_Parse(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return -CZ_EINVAL;
    }
    out->valid = true;
    copy_str(cJSON_GetObjectItemCaseSensitive(root, "name"), out->name, BB_NAME_MAX);
    copy_str(cJSON_GetObjectItemCaseSensitive(root, "state"), out->state, BB_STATE_MAX);
    out->progress = get_num2(root, "progress_percent", "progress", 0, 100);
    out->remain_min = get_num2(root, "remaining_minutes", "remaining_time", 0, 60 * 24 * 7);
    const cJSON *temps = cJSON_GetObjectItemCaseSensitive(root, "temperatures");
    if (!cJSON_IsObject(temps))
        temps = NULL;
    out->nozzle_x10 = get_temp2(root, temps, "nozzle_temp", "nozzle", 40000);
    out->nozzle_target_x10 = get_temp2(root, temps, "nozzle_target", "nozzle_target", 40000);
    out->bed_x10 = get_temp2(root, temps, "bed_temp", "bed", 20000);
    out->bed_target_x10 = get_temp2(root, temps, "bed_target", "bed_target", 20000);
    out->layer_cur = get_num2(root, "layer_current", "layer_num", 0, 9999);
    out->layer_total = get_num2(root, "layer_total", "total_layers", 0, 9999);
    parse_ams(root, out);
    cJSON_Delete(root);
    return 0;
}

/* ---- HTTP ------------------------------------------------------------ */
int bb_split_url(const char *url, char *host, size_t host_n, int *port)
{
    host[0] = 0;
    *port = 80;
    if (!url || strncmp(url, "http://", 7) != 0)
        return -CZ_EINVAL;
    const char *h = url + 7;
    const char *slash = strchr(h, '/');
    const char *end = slash ? slash : h + strlen(h);
    if (end == h || end - h >= (long)host_n)
        return -CZ_EINVAL;
    const char *colon = memchr(h, ':', (size_t)(end - h));
    size_t hl = (size_t)((colon ? colon : end) - h);
    if (hl == 0)
        return -CZ_EINVAL;
    memcpy(host, h, hl);
    host[hl] = 0;
    if (colon) {
        int p = atoi(colon + 1);
        if (p < 1 || p > 65535)
            return -CZ_EINVAL;
        *port = p;
    }
    return 0;
}

int bb_status_path(const char *printer_id, char *out, size_t n)
{
    int r = snprintf(out, n, "/api/v1/printers/%s/status",
                     printer_id && printer_id[0] ? printer_id : "0");
    return r > 0 && (size_t)r < n ? 0 : -CZ_ENOSPC;
}

const char *bb_auth_mode(const char *api_key, const char *token)
{
    if (api_key && api_key[0])
        return "api_key";
    if (token && token[0])
        return "bearer";
    return "none";
}

int bb_build_request(const char *host, int port, const char *path,
                     const char *api_key, const char *token,
                     char *buf, size_t n)
{
    if (!host || !host[0] || !path || path[0] != '/')
        return -CZ_EINVAL;
    int r = snprintf(buf, n,
                     "GET %s HTTP/1.1\r\n"
                     "Host: %s:%d\r\n"
                     "User-Agent: CardputerOS/0.1 Bambuddy\r\n"
                     "Accept: application/json\r\n"
                     "Connection: close\r\n",
                     path, host, port);
    if (r <= 0 || (size_t)r >= n)
        return -CZ_ENOSPC;
    if (api_key && api_key[0]) {
        int a = snprintf(buf + r, n - (size_t)r, "X-API-Key: %s\r\n", api_key);
        if (a <= 0 || (size_t)a >= n - (size_t)r)
            return -CZ_ENOSPC;
        r += a;
    } else if (token && token[0]) {
        int a = snprintf(buf + r, n - (size_t)r, "Authorization: Bearer %s\r\n", token);
        if (a <= 0 || (size_t)a >= n - (size_t)r)
            return -CZ_ENOSPC;
        r += a;
    }
    int t = snprintf(buf + r, n - (size_t)r, "\r\n");
    if (t < 0)
        return -CZ_ENOSPC;
    return r + t;
}

void bb_status_line(const bb_status_t *st, char *out, size_t n)
{
    if (!st->valid) {
        snprintf(out, n, "no printer state yet");
        return;
    }
    char eta[16];
    eta[0] = 0;
    if (st->remain_min >= 0) {
        int h = st->remain_min / 60, m = st->remain_min % 60;
        snprintf(eta, sizeof eta, h ? "%dh%02dm" : "%dm", h, m);
    }
    snprintf(out, n, "%s%s%d%% eta %s nozzle %d/%d bed %d/%d L%d/%d",
             st->state[0] ? st->state : "?",
             st->name[0] ? " " : "", st->progress,
             st->remain_min >= 0 ? eta : "-",
             st->nozzle_x10 / 10, st->nozzle_target_x10 / 10,
             st->bed_x10 / 10, st->bed_target_x10 / 10,
             st->layer_cur, st->layer_total);
}

void bb_demo_status(bb_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->valid = true;
    snprintf(out->name, sizeof out->name, "Demo Printer");
    snprintf(out->state, sizeof out->state, "printing");
    out->progress = 64;
    out->remain_min = 87;
    out->nozzle_x10 = 2125;
    out->nozzle_target_x10 = 2300;
    out->bed_x10 = 582;
    out->bed_target_x10 = 850;
    out->layer_cur = 12;
    out->layer_total = 19;
    static const char *const mats[4] = { "PLA", "PETG", "PLA", "TPU" };
    for (int i = 0; i < 4; i++) {
        out->ams[i].present = true;
        out->ams[i].rgb = demo_rgb(i);
        snprintf(out->ams[i].material, sizeof out->ams[i].material, "%s", mats[i]);
    }
    out->ams_count = 4;
}
