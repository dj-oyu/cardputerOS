/* HID report descriptors -> the fields of a pointing device (portable: also
 * built by tests/host/usb_host).
 *
 * The parser walks the short items of a report descriptor (HID 1.11, 6.2.2)
 * keeping the global state (usage page, logical range, report size / count /
 * ID, with push / pop) and the local usages, and records, for the first
 * report that has X and Y inside a Mouse or Pointer application collection:
 * the buttons (button page, usages 1..8), X, Y, the wheel (generic desktop
 * 0x38) and AC Pan (consumer 0x238), each as a bit offset and size within
 * the report.  Relative X / Y make a mouse, absolute ones a tablet (scaled
 * to 0..CZ_PTR_ABS_MAX).  Boot protocol mice need no descriptor:
 * usbh_hid_boot_mouse() fills the fixed layout (buttons, X, Y, wheel).
 */
#include <string.h>
#include "usbh_priv.h"

#define PAGE_DESKTOP  0x01u
#define PAGE_BUTTON   0x09u
#define PAGE_CONSUMER 0x0Cu
#define MAX_USAGES    16
#define MAX_IDS       16
#define MAX_PUSH      4

typedef struct {
    u32 page;
    i32 lmin, lmax;
    u32 size, count, id;
} gstate_t;

static i32 sval(const u8 *p, int n)
{
    switch (n) {
    case 1: return (i8)p[0];
    case 2: return (i16)(p[0] | p[1] << 8);
    case 4: return (i32)(p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24);
    }
    return 0;
}

static u32 uval(const u8 *p, int n)
{
    switch (n) {
    case 1: return p[0];
    case 2: return (u32)(p[0] | p[1] << 8);
    case 4: return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24;
    }
    return 0;
}

static void set_field(usbh_hid_field_t *f, u32 bit, const gstate_t *g, bool rel)
{
    f->bit = (u16)bit;
    f->size = (u8)CZ_MIN(g->size, 32u);
    f->valid = true;
    f->rel = rel;
    f->lmin = g->lmin;
    f->lmax = g->lmax;
    /* logical minimum < 0: the field is signed */
    f->sign = g->lmin < 0;
}

int usbh_hid_parse_pointer(const u8 *d, int len, usbh_hid_ptr_t *out)
{
    memset(out, 0, sizeof(*out));
    gstate_t g = { 0 }, stack[MAX_PUSH];
    int sp = 0;
    u32 usages[MAX_USAGES];
    int nusage = 0;
    u32 umin = 0, umax = 0;
    bool have_range = false;
    struct { u32 id, bits; } ids[MAX_IDS];
    int nids = 0;
    int depth = 0, app_depth = -1;
    bool in_pointer = false, done = false, uses_ids = false, have_id = false;
    usbh_hid_ptr_t cur;
    memset(&cur, 0, sizeof(cur));

    for (int i = 0; i < len;) {              /* to the end: the report sizes count too */
        u8 pre = d[i];
        if (pre == 0xFE) {                      /* long item: skip */
            if (i + 2 >= len)
                break;
            i += 3 + d[i + 1];
            continue;
        }
        int n = pre & 3;
        if (n == 3)
            n = 4;
        if (i + 1 + n > len) {
            if (done)
                break;                          /* a broken tail after a complete pointer */
            return -CZ_EINVAL;
        }
        const u8 *v = d + i + 1;
        int type = (pre >> 2) & 3, tag = pre >> 4;
        i += 1 + n;
        if (type == 1) {                        /* global */
            switch (tag) {
            case 0x0: g.page = uval(v, n); break;
            case 0x1: g.lmin = sval(v, n); break;
            case 0x2: g.lmax = n < 4 && sval(v, n) < 0 && g.lmin >= 0 ? (i32)uval(v, n) : sval(v, n); break;
            case 0x7: g.size = uval(v, n); break;
            case 0x8: g.id = uval(v, n); uses_ids = true; break;
            case 0x9: g.count = uval(v, n); break;
            case 0xA: if (sp < MAX_PUSH) stack[sp++] = g; break;
            case 0xB: if (sp > 0) g = stack[--sp]; break;
            default: break;
            }
            continue;
        }
        if (type == 2) {                        /* local */
            u32 u = uval(v, n);
            if (n < 4)
                u |= g.page << 16;              /* extended usage: page in the top half */
            if (tag == 0x0 && nusage < MAX_USAGES)
                usages[nusage++] = u;
            else if (tag == 0x1) {
                umin = u;
                have_range = true;
            } else if (tag == 0x2) {
                umax = u;
                have_range = true;
            }
            continue;
        }
        if (type != 0)
            continue;
        /* main items */
        if (tag == 0xA) {                       /* collection */
            u32 kind = n ? uval(v, n) : 0;
            if (kind == 1 && app_depth < 0 && nusage && !done) {   /* application */
                u32 u = usages[0];
                if (u == (PAGE_DESKTOP << 16 | 0x02) || u == (PAGE_DESKTOP << 16 | 0x01)) {
                    app_depth = depth;
                    in_pointer = true;
                }
            }
            depth++;
        } else if (tag == 0xC) {                /* end collection */
            depth--;
            if (depth == app_depth) {
                if (cur.x.valid && cur.y.valid) {
                    done = true;
                } else {
                    memset(&cur, 0, sizeof(cur));
                    have_id = false;
                }
                app_depth = -1;
                in_pointer = false;
            }
        } else if (tag == 0x8 || tag == 0x9 || tag == 0xB) {   /* input, output, feature */
            int k;
            for (k = 0; k < nids && ids[k].id != g.id; k++) {}
            if (k == nids && nids < MAX_IDS) {
                ids[nids].id = g.id;
                ids[nids].bits = 0;
                nids++;
            }
            u32 base = k < MAX_IDS ? ids[k].bits : 0;
            u32 flags = n ? uval(v, n) : 0;
            bool constant = flags & 1, variable = flags & 2, rel = flags & 4;
            /* every field of the pointer must come from one report */
            if (tag == 0x8 && in_pointer && !constant && variable && (!have_id || cur.report_id == g.id)) {
                for (u32 j = 0; j < g.count; j++) {
                    u32 u;
                    if (have_range)
                        u = umin + j <= umax ? umin + j : umax;
                    else if (nusage)
                        u = usages[j < (u32)nusage ? j : (u32)nusage - 1];
                    else
                        break;
                    u32 page = u >> 16, id = u & 0xFFFF, bit = base + j * g.size;
                    usbh_hid_field_t *f = NULL;
                    if (page == PAGE_BUTTON && id >= 1 && id <= 8)
                        f = &cur.btn[id - 1];
                    else if (page == PAGE_DESKTOP && id == 0x30)
                        f = &cur.x;
                    else if (page == PAGE_DESKTOP && id == 0x31)
                        f = &cur.y;
                    else if (page == PAGE_DESKTOP && id == 0x38)
                        f = &cur.wheel;
                    else if (page == PAGE_CONSUMER && id == 0x238)
                        f = &cur.pan;
                    if (f && !f->valid) {
                        set_field(f, bit, &g, rel);
                        cur.report_id = (u8)g.id;
                        have_id = true;
                        if (f == &cur.x)
                            cur.absolute = !rel;
                    }
                }
            }
            if (k < MAX_IDS && tag == 0x8)
                ids[k].bits += g.size * g.count;
            if (tag == 0x8 && k < MAX_IDS && have_id && g.id == cur.report_id)
                cur.report_bits = (u16)ids[k].bits;
        }
        /* a main item ends the local state */
        nusage = 0;
        have_range = false;
        umin = umax = 0;
    }
    if (!done && !(cur.x.valid && cur.y.valid))
        return -CZ_ENOENT;
    cur.uses_ids = uses_ids;
    /* the transfer must hold any input report: the others are skipped by ID,
     * but cut into packets they would be misread */
    for (int k = 0; k < nids; k++)
        cur.max_report_bits = (u16)CZ_MAX(cur.max_report_bits, ids[k].bits);
    *out = cur;
    return 0;
}

void usbh_hid_boot_mouse(usbh_hid_ptr_t *out)
{
    memset(out, 0, sizeof(*out));
    gstate_t g = { .size = 1, .lmin = 0, .lmax = 1 };
    for (int b = 0; b < 3; b++)
        set_field(&out->btn[b], (u32)b, &g, false);
    g.size = 8;
    g.lmin = -127;
    g.lmax = 127;
    set_field(&out->x, 8, &g, true);
    set_field(&out->y, 16, &g, true);
    set_field(&out->wheel, 24, &g, true);   /* many boot mice send it; absent = 0 */
    out->report_bits = 24;
    out->max_report_bits = 64;              /* boot reports are 3..8 bytes */
}

static i32 field(const usbh_hid_field_t *f, const u8 *r, int nbytes)
{
    if (!f->valid || f->bit + f->size > (u32)nbytes * 8)
        return 0;
    u32 v = 0;
    for (u32 b = 0; b < f->size; b++) {
        u32 at = f->bit + b;
        if (r[at >> 3] & (1u << (at & 7)))
            v |= 1u << b;
    }
    if (f->sign && f->size < 32 && (v & (1u << (f->size - 1))))
        v |= ~0u << f->size;                    /* sign-extend */
    return (i32)v;
}

static u16 to_abs(const usbh_hid_field_t *f, i32 v)
{
    i64 span = (i64)f->lmax - f->lmin;
    if (span <= 0)
        return 0;
    i64 a = ((i64)v - f->lmin) * CZ_PTR_ABS_MAX / span;
    return (u16)CZ_CLAMP(a, 0, CZ_PTR_ABS_MAX);
}

bool usbh_hid_decode_pointer(const usbh_hid_ptr_t *m, const u8 *rep, int len, cz_pointer_report_t *out)
{
    memset(out, 0, sizeof(*out));
    if (m->uses_ids) {
        if (len < 1 || rep[0] != m->report_id)
            return false;                       /* another report (keys, battery, ...) */
        rep++;
        len--;
    }
    for (int b = 0; b < 8; b++)
        if (field(&m->btn[b], rep, len))
            out->buttons |= (u8)(1u << b);
    i32 x = field(&m->x, rep, len), y = field(&m->y, rep, len);
    if (m->absolute) {
        out->absolute = true;
        out->x = to_abs(&m->x, x);
        out->y = to_abs(&m->y, y);
    } else {
        out->dx = (i16)CZ_CLAMP(x, -32768, 32767);
        out->dy = (i16)CZ_CLAMP(y, -32768, 32767);
    }
    out->wheel = (i8)CZ_CLAMP(field(&m->wheel, rep, len), -127, 127);
    out->pan = (i8)CZ_CLAMP(field(&m->pan, rep, len), -127, 127);
    return true;
}

/* ---- keyboards, keypads, media keys ------------------------------------------------
 * The same walk as above, for the input fields of the Keyboard (desktop 6),
 * Keypad (desktop 7) and Consumer Control (consumer 1) application
 * collections whose usages are on the keyboard (7) or consumer (0x0C) page,
 * and the LED page (8) output field of the lock lights. */
#define PAGE_KEYBOARD 0x07u
#define PAGE_LED      0x08u
#define MAX_COLL      8

static bool key_page(u32 u) { return (u >> 16) == PAGE_KEYBOARD || (u >> 16) == PAGE_CONSUMER; }

static void add_keyfield(usbh_hid_keys_t *k, const gstate_t *g, bool array, u32 bit, u32 count, u32 usage)
{
    /* a variable right after the previous one with the next usage: extend it */
    if (!array && k->n) {
        usbh_hid_keyfield_t *p = &k->f[k->n - 1];
        if (!p->array && p->report_id == g->id && p->size == g->size && p->bit + p->count * p->size == bit &&
            p->usage + p->count == usage) {
            p->count = (u16)(p->count + count);
            return;
        }
    }
    if (k->n >= USBH_HID_KEY_FIELDS || !count || !g->size || g->size > 32)
        return;
    usbh_hid_keyfield_t *f = &k->f[k->n++];
    f->report_id = (u8)g->id;
    f->array = array;
    f->size = (u8)g->size;
    f->bit = (u16)bit;
    f->count = (u16)count;
    f->usage = usage;
    f->lmin = g->lmin;
    f->lmax = g->lmax;
    if ((usage >> 16) == PAGE_KEYBOARD)
        k->keyboard = true;
}

int usbh_hid_parse_keys(const u8 *d, int len, usbh_hid_keys_t *out)
{
    memset(out, 0, sizeof(*out));
    for (int j = 0; j < 3; j++)
        out->led_bit[j] = 0xFFFF;
    gstate_t g = { 0 }, stack[MAX_PUSH];
    int sp = 0;
    u32 usages[MAX_USAGES];
    int nusage = 0;
    u32 umin = 0, umax = 0;
    bool have_range = false;
    struct { u32 id, in, outb; } ids[MAX_IDS];
    int nids = 0;
    int depth = 0, key_depth = -1;          /* depth of the key collection we are in */

    for (int i = 0; i < len;) {
        u8 pre = d[i];
        if (pre == 0xFE) {                      /* long item: skip */
            if (i + 2 >= len)
                break;
            i += 3 + d[i + 1];
            continue;
        }
        int n = pre & 3;
        if (n == 3)
            n = 4;
        if (i + 1 + n > len) {
            if (out->n)
                break;                          /* a broken tail after the keys */
            return -CZ_EINVAL;
        }
        const u8 *v = d + i + 1;
        int type = (pre >> 2) & 3, tag = pre >> 4;
        i += 1 + n;
        if (type == 1) {                        /* global */
            switch (tag) {
            case 0x0: g.page = uval(v, n); break;
            case 0x1: g.lmin = sval(v, n); break;
            case 0x2: g.lmax = n < 4 && sval(v, n) < 0 && g.lmin >= 0 ? (i32)uval(v, n) : sval(v, n); break;
            case 0x7: g.size = uval(v, n); break;
            case 0x8: g.id = uval(v, n); out->uses_ids = true; break;
            case 0x9: g.count = uval(v, n); break;
            case 0xA: if (sp < MAX_PUSH) stack[sp++] = g; break;
            case 0xB: if (sp > 0) g = stack[--sp]; break;
            default: break;
            }
            continue;
        }
        if (type == 2) {                        /* local */
            u32 u = uval(v, n);
            if (n < 4)
                u |= g.page << 16;
            if (tag == 0x0 && nusage < MAX_USAGES)
                usages[nusage++] = u;
            else if (tag == 0x1) {
                umin = u;
                have_range = true;
            } else if (tag == 0x2) {
                umax = u;
                have_range = true;
            }
            continue;
        }
        if (type != 0)
            continue;
        if (tag == 0xA) {                       /* collection */
            u32 kind = n ? uval(v, n) : 0;
            if (kind == 1 && key_depth < 0 && nusage) {
                u32 u = usages[0];
                if (u == (PAGE_DESKTOP << 16 | 0x06) || u == (PAGE_DESKTOP << 16 | 0x07) ||
                    u == (PAGE_CONSUMER << 16 | 0x01))
                    key_depth = depth;
            }
            depth++;
        } else if (tag == 0xC) {                /* end collection */
            if (depth > 0)
                depth--;
            if (depth == key_depth)
                key_depth = -1;
        } else if (tag == 0x8 || tag == 0x9 || tag == 0xB) {   /* input, output, feature */
            int k;
            for (k = 0; k < nids && ids[k].id != g.id; k++) {}
            if (k == nids && nids < MAX_IDS) {
                ids[nids].id = g.id;
                ids[nids].in = ids[nids].outb = 0;
                nids++;
            }
            u32 flags = n ? uval(v, n) : 0;
            bool constant = flags & 1, variable = flags & 2;
            u32 bits = g.size * g.count;
            if (tag == 0x8 && k < MAX_IDS && key_depth >= 0 && !constant) {
                u32 base = ids[k].in;
                if (!variable) {                /* array: one usage per element */
                    u32 u = have_range ? umin : nusage ? usages[0] : g.page << 16;
                    if (key_page(u))
                        add_keyfield(out, &g, true, base, g.count, u);
                } else if (have_range && key_page(umin)) {
                    u32 cnt = umax >= umin ? CZ_MIN(g.count, umax - umin + 1) : 0;
                    add_keyfield(out, &g, false, base, cnt, umin);
                } else {
                    for (u32 j = 0; j < g.count && nusage; j++) {
                        u32 u = usages[j < (u32)nusage ? j : (u32)nusage - 1];
                        if (key_page(u) && (j < (u32)nusage))
                            add_keyfield(out, &g, false, base + j * g.size, 1, u);
                    }
                }
            } else if (tag == 0x9 && k < MAX_IDS && variable) {   /* the lock LEDs */
                for (u32 j = 0; j < g.count; j++) {
                    u32 u;
                    if (have_range)
                        u = umin + j <= umax ? umin + j : umax;
                    else if (nusage)
                        u = usages[j < (u32)nusage ? j : (u32)nusage - 1];
                    else
                        break;
                    u32 id = u & 0xFFFF;
                    if ((u >> 16) == PAGE_LED && id >= 1 && id <= 3 && (!out->leds || out->led_id == g.id)) {
                        out->leds = true;
                        out->led_id = (u8)g.id;
                        out->led_bit[id - 1] = (u16)(ids[k].outb + j * g.size);
                    }
                }
            }
            if (k < MAX_IDS) {
                if (tag == 0x8)
                    ids[k].in += bits;
                else if (tag == 0x9)
                    ids[k].outb += bits;
            }
        }
        /* a main item ends the local state */
        nusage = 0;
        have_range = false;
        umin = umax = 0;
    }
    if (!out->n)
        return -CZ_ENOENT;
    for (int k = 0; k < nids; k++) {
        out->max_report_bits = (u16)CZ_MAX(out->max_report_bits, ids[k].in);
        if (out->leds && ids[k].id == out->led_id)
            out->led_report_bits = (u16)ids[k].outb;
    }
    return 0;
}

void usbh_hid_boot_keyboard(usbh_hid_keys_t *out)
{
    memset(out, 0, sizeof(*out));
    gstate_t g = { .size = 1, .lmin = 0, .lmax = 1 };
    add_keyfield(out, &g, false, 0, 8, PAGE_KEYBOARD << 16 | 0xE0);     /* modifiers */
    g.size = 8;
    g.lmax = 255;
    add_keyfield(out, &g, true, 16, 6, PAGE_KEYBOARD << 16);            /* 6 keys */
    out->max_report_bits = 64;
    out->leds = true;
    for (int j = 0; j < 3; j++)
        out->led_bit[j] = (u16)j;
    out->led_report_bits = 8;
}

static u32 bits_at(const u8 *r, int nbytes, u32 bit, u32 size)
{
    if (bit + size > (u32)nbytes * 8)
        return 0;
    u32 v = 0;
    for (u32 b = 0; b < size; b++) {
        u32 at = bit + b;
        if (r[at >> 3] & (1u << (at & 7)))
            v |= 1u << b;
    }
    return v;
}

static bool is_mod(u32 u) { return (u >> 16) == PAGE_KEYBOARD && (u & 0xFFFF) >= 0xE0 && (u & 0xFFFF) <= 0xE7; }

static void key_remove(usbh_hid_keystate_t *st, int i)
{
    st->n--;
    st->id[i] = st->id[st->n];
    st->usage[i] = st->usage[st->n];
}

bool usbh_hid_keys_report(const usbh_hid_keys_t *k, usbh_hid_keystate_t *st, const u8 *rep, int len,
                          usbh_hid_key_cb cb, void *arg)
{
    u8 id = 0;
    if (k->uses_ids) {
        if (len < 1)
            return false;
        id = rep[0];
        rep++;
        len--;
    }
    u32 now[USBH_HID_KEYS_DOWN];
    int nnow = 0;
    bool any = false, rollover = false;
    for (int i = 0; i < k->n; i++) {
        const usbh_hid_keyfield_t *f = &k->f[i];
        if (k->uses_ids && f->report_id != id)
            continue;
        any = true;
        for (u32 e = 0; e < f->count; e++) {
            u32 raw = bits_at(rep, len, f->bit + e * f->size, f->size);
            u32 u;
            if (f->array) {
                i32 val = (i32)raw;
                if (f->lmin < 0 && f->size < 32 && (raw & (1u << (f->size - 1))))
                    val = (i32)(raw | ~0u << f->size);
                if (val < f->lmin || val > f->lmax)
                    continue;                   /* out of range: no key */
                u = f->usage + (u32)(val - f->lmin);
                if ((u >> 16) == PAGE_KEYBOARD && (u & 0xFFFF) >= 1 && (u & 0xFFFF) <= 3) {
                    rollover = true;            /* ErrorRollOver, POSTFail, ErrorUndefined */
                    continue;
                }
            } else {
                if (!raw)
                    continue;
                u = f->usage + e;
            }
            if (!(u & 0xFFFF))
                continue;                       /* usage 0: no key */
            bool dup = false;
            for (int j = 0; j < nnow && !dup; j++)
                dup = now[j] == u;
            if (!dup && nnow < USBH_HID_KEYS_DOWN)
                now[nnow++] = u;
        }
    }
    if (!any)
        return false;
    if (rollover)
        return true;                            /* "too many keys": keep the state */
    /* releases: other keys first, then the modifiers */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < st->n;) {
            bool held = st->id[i] != id || is_mod(st->usage[i]) != (pass == 1);
            for (int j = 0; j < nnow && !held; j++)
                held = now[j] == st->usage[i];
            if (held) {
                i++;
                continue;
            }
            u32 u = st->usage[i];
            key_remove(st, i);
            cb(u, false, arg);
        }
    }
    /* presses: the modifiers first, then the other keys */
    for (int pass = 0; pass < 2; pass++) {
        for (int j = 0; j < nnow; j++) {
            if (is_mod(now[j]) != (pass == 0))
                continue;
            bool known = false;
            for (int i = 0; i < st->n && !known; i++)
                known = st->id[i] == id && st->usage[i] == now[j];
            if (known || st->n >= USBH_HID_KEYS_DOWN)
                continue;
            st->id[st->n] = id;
            st->usage[st->n] = now[j];
            st->n++;
            cb(now[j], true, arg);
        }
    }
    return true;
}

void usbh_hid_keys_release_all(usbh_hid_keystate_t *st, usbh_hid_key_cb cb, void *arg)
{
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < st->n;) {
            if (is_mod(st->usage[i]) != (pass == 1)) {
                i++;
                continue;
            }
            u32 u = st->usage[i];
            key_remove(st, i);
            cb(u, false, arg);
        }
    }
}

int usbh_hid_led_report(const usbh_hid_keys_t *k, u8 leds, u8 *out, int max)
{
    if (!k->leds)
        return 0;
    int hdr = k->uses_ids ? 1 : 0;
    int bytes = (int)CZ_MAX((k->led_report_bits + 7u) / 8u, 1u);
    if (hdr + bytes > max)
        return 0;
    memset(out, 0, (size_t)(hdr + bytes));
    if (hdr)
        out[0] = k->led_id;
    for (int j = 0; j < 3; j++) {
        u16 b = k->led_bit[j];
        if (b != 0xFFFF && (leds & (1u << j)) && b / 8 < bytes)
            out[hdr + b / 8] |= (u8)(1u << (b & 7));
    }
    return hdr + bytes;
}
