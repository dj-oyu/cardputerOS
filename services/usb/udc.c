/* UDC dispatcher (include/cz/usb_udc.h): the one registered USB device
 * controller driver ("dwc2" on the board, "pv" in the emulator).  The first
 * driver to register wins.  The wrappers check that a driver exists and was
 * started; every call is from thread context (cooperative scheduler, so no
 * locking is needed for the two words of state here).                      */
#include <cz/kernel.h>
#include <cz/usb_udc.h>
#include <string.h>

static const cz_udc_driver_t *drv;
static bool started;

int cz_udc_register_driver(const cz_udc_driver_t *d)
{
    if (!d || !d->start || !d->stop || !d->ep_enable || !d->ep_disable || !d->ep_queue ||
        !d->ep_dequeue || !d->ep_set_halt || !d->ep_is_halted)
        return -CZ_EINVAL;
    if (drv) {
        CZ_LOGW("usb", "UDC driver '%s' ignored: '%s' is registered", d->name ? d->name : "?",
                drv->name ? drv->name : "?");
        return -CZ_EBUSY;
    }
    drv = d;
    CZ_LOGI("usb", "UDC driver '%s' registered", d->name ? d->name : "?");
    return 0;
}

bool cz_udc_present(void) { return drv != NULL; }

int cz_udc_start(const cz_usb_gadget_ops_t *ops, void *ctx)
{
    if (!drv)
        return -CZ_ENODEV;
    if (started)
        return -CZ_EBUSY;
    if (!ops || !ops->setup || !ops->reset || !ops->disconnect)
        return -CZ_EINVAL;
    int r = drv->start(ops, ctx);
    if (r == 0)
        started = true;
    return r;
}

void cz_udc_stop(void)
{
    if (!drv || !started)
        return;
    drv->stop();
    started = false;
}

int cz_udc_ep_enable(u8 addr, int type, u16 maxpacket)
{
    if (!drv || !started)
        return -CZ_ENODEV;
    return drv->ep_enable(addr, type, maxpacket);
}

int cz_udc_ep_disable(u8 addr)
{
    if (!drv || !started)
        return -CZ_ENODEV;
    return drv->ep_disable(addr);
}

int cz_udc_ep_queue(u8 addr, cz_usb_req_t *r)
{
    if (!drv || !started)
        return -CZ_ESHUTDOWN;
    if (!r || !r->complete || (r->length && !r->buf))
        return -CZ_EINVAL;
    return drv->ep_queue(addr, r);
}

int cz_udc_ep_dequeue(u8 addr, cz_usb_req_t *r)
{
    if (!drv || !started)
        return -CZ_ENODEV;
    return drv->ep_dequeue(addr, r);
}

int cz_udc_ep_set_halt(u8 addr, bool halt)
{
    if (!drv || !started)
        return -CZ_ENODEV;
    return drv->ep_set_halt(addr, halt);
}

bool cz_udc_ep_is_halted(u8 addr)
{
    return drv && started && drv->ep_is_halted(addr);
}

void cz_udc_set_configured(bool configured)
{
    if (drv && started && drv->set_configured)
        drv->set_configured(configured);
}

int cz_udc_info(cz_udc_info_t *out)
{
    if (!out)
        return -CZ_EINVAL;
    memset(out, 0, sizeof(*out));
    if (!drv)
        return -CZ_ENODEV;
    if (drv->info)
        drv->info(out);
    out->driver = drv->name;
    out->started = started;
    return 0;
}
