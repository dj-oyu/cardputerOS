/* UDC contract checker between the real gadget (services/usb gadget.c +
 * msc.c) and the real dispatcher + driver (udc.c -> dwc2.c), see
 * include/cz/usb_udc.h:
 *   - every gadget callback and request completion runs on the UDC driver's
 *     worker thread, never in IRQ context, never nested inside a cz_udc_*
 *     call made by the gadget;
 *   - reset() / disconnect(): every request was completed before (with
 *     -CZ_ESHUTDOWN unless it had finished);
 *   - stop(): every request completed before it returns;
 *   - each queued request completes exactly once.                        */
#include <string.h>
#include <cz/usb_udc.h>
#include "model.h"
#include "stack.h"

int  real_cz_udc_start(const cz_usb_gadget_ops_t *ops, void *ctx);
void real_cz_udc_stop(void);
int  real_cz_udc_ep_enable(u8 addr, int type, u16 maxpacket);
int  real_cz_udc_ep_disable(u8 addr);
int  real_cz_udc_ep_queue(u8 addr, cz_usb_req_t *r);
int  real_cz_udc_ep_dequeue(u8 addr, cz_usb_req_t *r);
int  real_cz_udc_ep_set_halt(u8 addr, bool halt);
bool real_cz_udc_ep_is_halted(u8 addr);
void real_cz_udc_set_configured(bool configured);

u32 ct_callbacks, ct_completions, ct_shutdowns, ct_cancels;
static int depth_main, depth_worker;
static int *depth(void) { return cz_thread_self() == T_WORKER ? &depth_worker : &depth_main; }
#define CALL(expr) ({ (*depth())++; __typeof__(expr) r_ = (expr); (*depth())--; r_; })
#define CALLV(expr) do { (*depth())++; expr; (*depth())--; } while (0)

static void cb_ctx(const char *what)
{
    ct_callbacks++;
    CHECK(cz_thread_self() == T_WORKER, "%s callback not on the UDC worker thread", what);
    CHECK(!sh_in_irq, "%s callback in IRQ context", what);
    CHECK(depth_worker == 0, "%s callback nested inside a cz_udc_* call", what);
}

/* ---- requests in flight ---- */
typedef struct {
    cz_usb_req_t *r;
    void (*orig)(cz_usb_req_t *r);
    u8 ep;
    bool busy;
} slot_t;
static slot_t slots[32];

static slot_t *slot_of(cz_usb_req_t *r, bool alloc)
{
    slot_t *free_s = NULL;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(slots); i++) {
        if (slots[i].r == r)
            return &slots[i];
        if (!slots[i].r && !free_s)
            free_s = &slots[i];
    }
    if (alloc && free_s) {
        free_s->r = r;
        return free_s;
    }
    return NULL;
}

int ct_outstanding(void)
{
    int n = 0;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(slots); i++)
        n += slots[i].busy;
    return n;
}

static void tramp(cz_usb_req_t *r)
{
    slot_t *s = slot_of(r, false);
    CHECK(s && s->busy, "completion of a request that is not queued (%p)", (void *)r);
    cb_ctx("completion");
    ct_completions++;
    if (r->status == -CZ_ESHUTDOWN)
        ct_shutdowns++;
    if (r->status == -CZ_ECANCELED)
        ct_cancels++;
    CHECK(r->actual <= r->length, "actual %u > length %u", r->actual, r->length);
    if (!s)
        return;
    s->busy = false;
    r->complete = s->orig;
    s->orig(r);
}

/* ---- gadget ops ---- */
static const cz_usb_gadget_ops_t *gops;
static void *gctx;

static void w_reset(void *ctx, int speed)
{
    (void)ctx;
    cb_ctx("reset");
    CHECK(ct_outstanding() == 0, "reset(): %d requests still queued", ct_outstanding());
    gops->reset(gctx, speed);
}
static void w_disconnect(void *ctx)
{
    (void)ctx;
    cb_ctx("disconnect");
    CHECK(ct_outstanding() == 0, "disconnect(): %d requests still queued", ct_outstanding());
    gops->disconnect(gctx);
}
static void w_suspend(void *ctx) { (void)ctx; cb_ctx("suspend"); if (gops->suspend) gops->suspend(gctx); }
static void w_resume(void *ctx) { (void)ctx; cb_ctx("resume"); if (gops->resume) gops->resume(gctx); }
static int w_setup(void *ctx, const cz_usb_setup_t *s)
{
    (void)ctx;
    cb_ctx("setup");
    CHECK(!(s->bmRequestType == 0 && s->bRequest == 5), "SET_ADDRESS reached the gadget");
    return gops->setup(gctx, s);
}
static const cz_usb_gadget_ops_t wrap_ops = {
    .reset = w_reset, .disconnect = w_disconnect, .suspend = w_suspend, .resume = w_resume,
    .setup = w_setup,
};

/* ---- cz_udc_* as seen by the gadget ---- */
int cz_udc_start(const cz_usb_gadget_ops_t *ops, void *ctx)
{
    if (!ops)
        return CALL(real_cz_udc_start(ops, ctx));
    gops = ops;
    gctx = ctx;
    return CALL(real_cz_udc_start(&wrap_ops, NULL));
}

void cz_udc_stop(void)
{
    CALLV(real_cz_udc_stop());
    CHECK(ct_outstanding() == 0, "stop returned with %d requests queued", ct_outstanding());
}

int cz_udc_ep_queue(u8 addr, cz_usb_req_t *r)
{
    slot_t *s = r ? slot_of(r, true) : NULL;
    if (r) {
        CHECK(s != NULL, "request table full");
        CHECK(!s || !s->busy, "request %p queued twice", (void *)r);
    }
    void (*orig)(cz_usb_req_t *) = r ? r->complete : NULL;
    if (s && orig && !s->busy) {
        s->orig = orig;
        s->ep = addr;
        s->busy = true;
        r->complete = tramp;
    }
    int e = CALL(real_cz_udc_ep_queue(addr, r));
    if (e && s && orig && r->complete == tramp) {
        s->busy = false;
        r->complete = orig;
    }
    return e;
}

int  cz_udc_ep_enable(u8 a, int t, u16 m) { return CALL(real_cz_udc_ep_enable(a, t, m)); }
int  cz_udc_ep_disable(u8 a) { return CALL(real_cz_udc_ep_disable(a)); }
int  cz_udc_ep_dequeue(u8 a, cz_usb_req_t *r) { return CALL(real_cz_udc_ep_dequeue(a, r)); }
int  cz_udc_ep_set_halt(u8 a, bool h) { return CALL(real_cz_udc_ep_set_halt(a, h)); }
bool cz_udc_ep_is_halted(u8 a) { return CALL(real_cz_udc_ep_is_halted(a)); }
void cz_udc_set_configured(bool c) { CALLV(real_cz_udc_set_configured(c)); }
