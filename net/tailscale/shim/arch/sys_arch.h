/* lwIP arch/sys_arch.h for this NO_SYS=1 port (net/tailscale shim).
 *
 * CardputerOS has no tcpip_thread: lwIP runs on the cooperative "net"
 * thread and any thread may enter the raw API (see include/cz/net.h), so the
 * ESP-IDF core-lock queries collapse to a truthful "the caller holds the
 * stack" plus a fire-and-forget callback that runs immediately outside IRQ
 * context. This mirrors what LWIP_ASSERT_CORE_LOCKED() already checks in
 * net/core/port/lwipopts.h. */
#pragma once

#include <lwip/ip_addr.h>

void cz_net_assert_thread(void);        /* net/core; panics inside IRQ */

/* Queries accepted by sys_thread_tcpip(). */
#define LWIP_CORE_LOCK_QUERY_HOLDER 1

typedef void (*tcpip_callback_fn)(void *ctx);

/* "Is the lwIP core held by the caller?" — yes for every non-IRQ thread in
 * this port, because the scheduler is cooperative and nothing re-enters lwIP
 * concurrently. */
static inline int sys_thread_tcpip(int query)
{
    if (query == LWIP_CORE_LOCK_QUERY_HOLDER) {
        cz_net_assert_thread();
        return 1;
    }
    return 0;
}

/* Post work to the stack. With no tcpip mailbox there is nowhere to post
 * to; running it here is equivalent as long as we stay in thread context. */
static inline err_t tcpip_try_callback(tcpip_callback_fn fn, void *arg)
{
    cz_net_assert_thread();
    fn(arg);
    return ERR_OK;
}

static inline err_t tcpip_callback(tcpip_callback_fn fn, void *arg)
{
    return tcpip_try_callback(fn, arg);
}
