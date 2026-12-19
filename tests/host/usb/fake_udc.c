/* Fake UDC (see fake_udc.h).  Requests complete into a done list; callbacks
 * run only from fu_run() (never nested inside a cz_udc_* call), as the
 * contract in include/cz/usb_udc.h requires of real drivers. */
#include <stdio.h>
#include <string.h>
#include "fake_udc.h"

#define NEP 16
#define ZLP_OWED 1u

typedef struct {
    bool enabled, halted;
    u16  mps;
    cz_usb_req_t *head, *tail;
} fep_t;

static fep_t eps[2][NEP];
static const cz_usb_gadget_ops_t *gops;
static void *gctx;
static int started, configured, in_call, in_cb;
static u8 address;
static cz_usb_req_t *ep0_req;
static bool ep0_halt, ep0_data_stage;
static cz_usb_setup_t cur_setup;
static cz_usb_req_t *dhead, *dtail;
static u32 contract_errors;

static fep_t *EP(u8 a) { return &eps[(a & 0x80) ? 1 : 0][a & 0x0F]; }

static void complete(cz_usb_req_t *r, int st)
{
    r->status = st;
    r->udc_next = NULL;
    if (dtail)
        dtail->udc_next = r;
    else
        dhead = r;
    dtail = r;
}

static cz_usb_req_t *pop(fep_t *e)
{
    cz_usb_req_t *r = e->head;
    if (r) {
        e->head = r->udc_next;
        if (!e->head)
            e->tail = NULL;
    }
    return r;
}

void fu_run(void)
{
    if (in_call || in_cb) {
        contract_errors++;
        fprintf(stderr, "fake_udc: completion delivery nested in a call\n");
        return;
    }
    cz_usb_req_t *r;
    while ((r = dhead)) {
        dhead = r->udc_next;
        if (!dhead)
            dtail = NULL;
        in_cb++;
        r->complete(r);
        in_cb--;
    }
}

static void abort_eps(void)
{
    for (int d = 0; d < 2; d++)
        for (int n = 1; n < NEP; n++) {
            cz_usb_req_t *r;
            while ((r = pop(&eps[d][n])))
                complete(r, -CZ_ESHUTDOWN);
            memset(&eps[d][n], 0, sizeof(eps[d][n]));
        }
    if (ep0_req) {
        complete(ep0_req, -CZ_ESHUTDOWN);
        ep0_req = NULL;
    }
}

/* ------------------------------------------------------- driver ops */
static int f_start(const cz_usb_gadget_ops_t *o, void *c)
{
    gops = o;
    gctx = c;
    started = 1;
    return 0;
}

static void f_stop(void)
{
    in_call++;
    abort_eps();
    in_call--;
    fu_run();                  /* "before returning", on the driver's thread */
    started = 0;
}

static int f_ep_enable(u8 a, int type, u16 mps)
{
    (void)type;
    fep_t *e = EP(a);
    if (!(a & 15) || e->enabled)
        return -CZ_EINVAL;
    e->enabled = true;
    e->halted = false;
    e->mps = mps;
    return 0;
}

static int f_ep_disable(u8 a)
{
    in_call++;
    fep_t *e = EP(a);
    cz_usb_req_t *r;
    while ((r = pop(e)))
        complete(r, -CZ_ESHUTDOWN);
    e->enabled = false;
    in_call--;
    return 0;
}

static int f_ep_queue(u8 a, cz_usb_req_t *r)
{
    r->actual = 0;
    r->status = 0;
    r->udc_next = NULL;
    r->udc_priv[1] = 0;
    if (!(a & 15)) {
        if (!ep0_data_stage || ep0_req) {
            contract_errors++;
            fprintf(stderr, "fake_udc: ep0 request outside a data stage\n");
            return -CZ_EBUSY;
        }
        ep0_req = r;
        return 0;
    }
    fep_t *e = EP(a);
    if (!e->enabled)
        return -CZ_ESHUTDOWN;
    for (cz_usb_req_t *x = e->head; x; x = x->udc_next)
        if (x == r) {
            contract_errors++;
            fprintf(stderr, "fake_udc: request queued twice\n");
            return -CZ_EBUSY;
        }
    if (e->tail)
        e->tail->udc_next = r;
    else
        e->head = r;
    e->tail = r;
    return 0;
}

static int f_ep_dequeue(u8 a, cz_usb_req_t *r)
{
    fep_t *e = EP(a);
    cz_usb_req_t *p = NULL, *q = e->head;
    while (q && q != r) {
        p = q;
        q = q->udc_next;
    }
    if (!q)
        return -CZ_EINVAL;
    if (p)
        p->udc_next = q->udc_next;
    else
        e->head = q->udc_next;
    if (e->tail == q)
        e->tail = p;
    complete(q, -CZ_ECANCELED);
    return 0;
}

static int f_ep_set_halt(u8 a, bool h)
{
    if (!(a & 15)) {
        if (h)
            ep0_halt = true;
        return 0;
    }
    fep_t *e = EP(a);
    if (!e->enabled)
        return -CZ_EINVAL;
    if (h && (a & 0x80) && e->head) {
        contract_errors++;
        fprintf(stderr, "fake_udc: halt of IN ep %02x with queued data\n", a);
        return -CZ_EAGAIN;
    }
    e->halted = h;
    return 0;
}

static bool f_ep_is_halted(u8 a) { return (a & 15) && EP(a)->halted; }
static void f_set_configured(bool c) { configured = c; }
static void f_info(cz_udc_info_t *o) { o->address = address; o->configured = configured; }

static const cz_udc_driver_t fake = {
    .name = "fake", .start = f_start, .stop = f_stop, .ep_enable = f_ep_enable,
    .ep_disable = f_ep_disable, .ep_queue = f_ep_queue, .ep_dequeue = f_ep_dequeue,
    .ep_set_halt = f_ep_set_halt, .ep_is_halted = f_ep_is_halted,
    .set_configured = f_set_configured, .info = f_info,
};

void fu_register(void) { cz_udc_register_driver(&fake); }
int  fu_started(void) { return started; }
bool fu_halted(u8 ep) { return f_ep_is_halted(ep); }
u8   fu_address(void) { return address; }
int  fu_configured(void) { return configured; }
u32  fu_contract_errors(void) { return contract_errors; }

/* --------------------------------------------------------------- bus */
void fu_reset(int speed)
{
    abort_eps();
    address = 0;
    fu_run();
    gops->reset(gctx, speed);
    fu_run();
}

void fu_disconnect(void)
{
    abort_eps();
    fu_run();
    gops->disconnect(gctx);
    fu_run();
}

void fu_suspend(bool on)
{
    if (on && gops->suspend)
        gops->suspend(gctx);
    if (!on && gops->resume)
        gops->resume(gctx);
}

int fu_control(u8 type, u8 req, u16 value, u16 index, u16 length, void *buf, int *got)
{
    fu_run();
    if (got)
        *got = 0;
    cz_usb_setup_t s = { type, req, value, index, length };
    cur_setup = s;
    if (type == 0x00 && req == 0x05) {
        address = (u8)value;
        return FU_OK;
    }
    ep0_halt = false;
    ep0_data_stage = length > 0;
    in_cb++;
    int r = gops->setup(gctx, &s);
    in_cb--;
    ep0_data_stage = false;
    if (r < 0 || ep0_halt) {
        if (ep0_req) {
            complete(ep0_req, -CZ_ESHUTDOWN);
            ep0_req = NULL;
        }
        fu_run();
        return FU_STALL;
    }
    if (!length) {
        fu_run();
        return FU_OK;
    }
    if (!ep0_req) {
        contract_errors++;
        fprintf(stderr, "fake_udc: setup %02x/%02x returned 0 without a data stage request\n", type, req);
        return FU_ERR;
    }
    cz_usb_req_t *q = ep0_req;
    ep0_req = NULL;
    u32 n = q->length < length ? q->length : length;
    if (type & 0x80) {
        memcpy(buf, q->buf, n);
        if (got)
            *got = (int)n;
    } else {
        n = length < q->length ? length : q->length;
        memcpy(q->buf, buf, n);
    }
    q->actual = n;
    complete(q, 0);
    fu_run();
    return ep0_halt ? FU_STALL : FU_OK;
}

int fu_bulk_out(u8 ep, const void *data, u32 len, u32 *accepted)
{
    const u8 *p = data;
    u32 acc = 0;
    int first = 1;
    *accepted = 0;
    while (acc < len || first) {
        first = 0;
        fu_run();
        fep_t *e = EP(ep);
        if (!e->enabled)
            return FU_ERR;
        if (e->halted)
            return FU_STALL;
        cz_usb_req_t *r = e->head;
        if (!r)
            return FU_NAK;
        u32 pkt = len - acc < e->mps ? len - acc : e->mps;
        u32 room = r->length - r->actual;
        if (pkt > room) {          /* overflow (babble) */
            memcpy((u8 *)r->buf + r->actual, p + acc, room);
            r->actual += room;
            pop(e);
            complete(r, -CZ_EIO);
            fu_run();
            *accepted = acc;
            return FU_BABBLE;
        }
        memcpy((u8 *)r->buf + r->actual, p + acc, pkt);
        r->actual += pkt;
        acc += pkt;
        *accepted = acc;
        if (r->actual == r->length || pkt < e->mps) {
            pop(e);
            complete(r, 0);
        }
        if (pkt < e->mps)
            break;                 /* short packet ends the transfer */
    }
    fu_run();
    return FU_OK;
}

int fu_bulk_in(u8 ep, void *buf, u32 max, u32 *got)
{
    u8 *p = buf;
    *got = 0;
    for (;;) {
        fu_run();
        fep_t *e = EP(ep);
        if (!e->enabled)
            return FU_ERR;
        if (e->halted)
            return FU_STALL;
        cz_usb_req_t *r = e->head;
        if (!r)
            return FU_NAK;         /* device has nothing (host would keep polling) */
        u32 left = r->length - r->actual;
        if (left == 0) {           /* ZLP */
            pop(e);
            complete(r, 0);
            fu_run();
            return FU_OK;
        }
        u32 pkt = left < e->mps ? left : e->mps;
        if (*got + pkt > max)
            return FU_BABBLE;
        memcpy(p + *got, (u8 *)r->buf + r->actual, pkt);
        r->actual += pkt;
        *got += pkt;
        if (r->actual == r->length) {
            if (r->zero && r->length % e->mps == 0 && !(r->udc_priv[1] & ZLP_OWED)) {
                r->udc_priv[1] |= ZLP_OWED;
            } else {
                pop(e);
                complete(r, 0);
            }
        }
        if (pkt < e->mps || *got == max) {
            fu_run();
            return FU_OK;
        }
    }
}
