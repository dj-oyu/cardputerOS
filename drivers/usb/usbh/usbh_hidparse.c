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
