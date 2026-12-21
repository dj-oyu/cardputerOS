/* Name resolution (lwIP DNS client) and SNTP (lwIP apps/sntp). */
#include "net_priv.h"
#include <cz/hal.h>
#include <cz/services.h>
#include <string.h>

#include "lwip/dns.h"
#include "lwip/apps/sntp.h"

/* ---- DNS ------------------------------------------------------------------------ */
/* Requests live in a static table indexed by (slot, generation) so a late
 * callback for an abandoned (timed out) request is simply ignored.        */
#define DNS_SLOTS 8

static struct {
    bool       used, done, ok;
    cz_sem_t   *notify;
    u32        gen;
    ip_addr_t  addr;
    cz_waitq_t wq;
} dq[DNS_SLOTS];
static cz_waitq_t dq_free_wq;

static void dns_found_cb(const char *name, const ip_addr_t *ip, void *arg)
{
    uintptr_t v = (uintptr_t)arg;
    unsigned i = (unsigned)(v & 0xff);
    u32 gen = (u32)(v >> 8);
    if (i >= DNS_SLOTS || !dq[i].used || dq[i].gen != gen || dq[i].done)
        return;
    dq[i].done = true;
    if (ip && IP_IS_V4(ip)) {
        dq[i].addr = *ip;
        dq[i].ok = true;
    }
    cz_waitq_wake_all(&dq[i].wq);
    if (dq[i].notify) cz_sem_post(dq[i].notify);
}

bool net_dns_busy(void)
{
    for (int i = 0; i < DNS_SLOTS; i++)
        if (dq[i].used)
            return true;
    return false;
}

static int free_slot(void)
{
    for (int i = 0; i < DNS_SLOTS; i++)
        if (!dq[i].used)
            return i;
    return -1;
}

__attribute__((weak)) int cz_tailscale_resolve(const char *name, u32 *ip_be);

static int begin_lookup(const char *host, ip_addr_t *out, int timeout_ms,
                        cz_sem_t *notify, u32 *ticket)
{
    if (!host || !*host || !out)
        return -CZ_EINVAL;
    u32 ip;
    if (cz_ip_from_str(host, &ip) == 0) {
        ip_addr_set_ip4_u32_val(*out, ip);
        return 0;
    }
    if (cz_tailscale_resolve && cz_tailscale_resolve(host, &ip) == 0) {
        ip_addr_set_ip4_u32_val(*out, ip);
        return 0;
    }
    if (strlen(host) >= DNS_MAX_NAME_LENGTH)
        return -CZ_EINVAL;
    net_ensure();
    u64 deadline = cz_time_ms() + (u64)(timeout_ms < 0 ? 0 : timeout_ms);
    if (cz_wait_event(&dq_free_wq, free_slot() >= 0, timeout_ms) < 0)
        return -CZ_ETIMEDOUT;
    int i = free_slot();
    dq[i].used = true;
    dq[i].notify = notify;
    dq[i].done = dq[i].ok = false;
    dq[i].gen = (dq[i].gen + 1) & 0xffffff;
    void *arg = (void *)((uintptr_t)i | ((uintptr_t)dq[i].gen << 8));
    ip_addr_t addr;
    err_t e = dns_gethostbyname_addrtype(host, &addr, dns_found_cb, arg, LWIP_DNS_ADDRTYPE_IPV4);
    int r;
    if (e == ERR_OK) {
        *out = addr;
        r = 0;
    } else if (e == ERR_INPROGRESS) {
        net_kick();
        if (ticket) {
            *ticket = (u32)(uintptr_t)arg;
            return -CZ_EAGAIN;
        }
        cz_wait_event(&dq[i].wq, dq[i].done, net_left(deadline, timeout_ms));
        if (dq[i].done && dq[i].ok) {
            *out = dq[i].addr;
            r = 0;
        } else {
            r = dq[i].done ? -CZ_ENOENT : -CZ_ETIMEDOUT;
        }
    } else if (e == ERR_VAL) {
        r = -CZ_EHOSTUNREACH;     /* no DNS server configured */
    } else {
        r = net_err(e);
        if (ticket && r == -CZ_EAGAIN) r = -CZ_EBUSY;
    }
    dq[i].notify = NULL;
    dq[i].used = false;
    cz_waitq_wake_one(&dq_free_wq);
    return r;
}

int net_dns_lookup(const char *host, ip_addr_t *out, int timeout_ms)
{
    return begin_lookup(host, out, timeout_ms, NULL, NULL);
}

int cz_dns_server(unsigned index, u32 *ip)
{
    if (!ip || index >= DNS_MAX_SERVERS) return -CZ_EINVAL;
    net_ensure();
    const ip_addr_t *addr = dns_getserver(index);
    *ip = addr && IP_IS_V4(addr) ? ip4_addr_get_u32(ip_2_ip4(addr)) : 0;
    return 0;
}

int cz_dns_start(const char *host, cz_sem_t *notify, u32 *ticket, u32 *ip)
{
    if (!notify || !ticket || !ip) return -CZ_EINVAL;
    ip_addr_t addr;
    int rc = begin_lookup(host, &addr, 0, notify, ticket);
    if (!rc) *ip = ip4_addr_get_u32(ip_2_ip4(&addr));
    return rc;
}

int cz_dns_finish(u32 ticket, u32 *ip)
{
    unsigned i = ticket & 255;
    if (i >= DNS_SLOTS || !dq[i].used || !dq[i].notify || dq[i].gen != ticket >> 8)
        return -CZ_EINVAL;
    if (ip && !dq[i].done) return -CZ_EAGAIN;
    int rc = 0;
    if (ip) {
        if (dq[i].ok) *ip = ip4_addr_get_u32(ip_2_ip4(&dq[i].addr));
        else rc = -CZ_ENOENT;
    }
    dq[i].notify = NULL;
    dq[i].used = false;
    cz_waitq_wake_one(&dq_free_wq);
    return rc;
}

int cz_dns_resolve(const char *host, u32 *ip_be, int timeout_ms)
{
    if (!ip_be)
        return -CZ_EINVAL;
    ip_addr_t a;
    int r = net_dns_lookup(host, &a, timeout_ms);
    if (r == 0)
        *ip_be = ip4_addr_get_u32(ip_2_ip4(&a));
    return r;
}

/* ---- SNTP --------------------------------------------------------------------- */
/* lwIP's SNTP client calls cz_net_sntp_set_time() from inside lwIP. Setting
 * the RTC may block (I2C), so the time is only recorded there and applied
 * afterwards by the waiting thread (cz_sntp_sync) or by the net thread
 * (automatic sync after the first DHCP lease).                            */
enum { SNTP_IDLE = 0, SNTP_USER, SNTP_AUTO };
#define SNTP_AUTO_TRY_MS 30000

static int          sntp_owner;
static volatile bool sntp_got;
static u32          sntp_sec, sntp_us;
static u64          sntp_at_us;        /* cz_time_us() when the answer arrived */
static u64          sntp_auto_deadline;
static bool         sntp_auto_done;
static char         sntp_name[64];
static cz_waitq_t   sntp_wq;

void cz_net_sntp_set_time(unsigned int sec, unsigned int us)
{
    sntp_sec = sec;
    sntp_us = us;
    sntp_at_us = cz_time_us();
    sntp_got = true;
    cz_waitq_wake_all(&sntp_wq);
    net_kick();
}

static void sntp_begin(const char *server, int owner)
{
    if (sntp_enabled())
        sntp_stop();
    strlcpy(sntp_name, server, sizeof(sntp_name));
    sntp_got = false;
    sntp_owner = owner;
    sntp_setoperatingmode(SNTP_OPMODE_POLL);
    sntp_setservername(0, sntp_name);
    sntp_init();
    net_kick();
}

static void sntp_end(void)
{
    if (sntp_enabled())
        sntp_stop();
    sntp_owner = SNTP_IDLE;
}

static i64 apply_time(void)
{
    /* keep the sub-second part (clocks showing seconds), plus the time since
     * the answer arrived; the RTC only holds whole seconds */
    i64 us = (i64)sntp_sec * 1000000 + sntp_us + (i64)(cz_time_us() - sntp_at_us);
    cz_wallclock_set_us(us);
    i64 t = (us + 500000) / 1000000;
    cz_rtc_set(t);                /* -CZ_ENODEV without an RTC: fine */
    return t;
}

static const char *default_server(void)
{
    const char *s = cz_setting_get("net.ntp_server", "pool.ntp.org");
    return (s && *s) ? s : "pool.ntp.org";
}

int cz_sntp_sync(const char *server, int timeout_ms)
{
    net_ensure();
    if (!server || !*server)
        server = default_server();
    if (strlen(server) >= sizeof(sntp_name))
        return -CZ_EINVAL;
    if (sntp_owner == SNTP_USER)
        return -CZ_EBUSY;
    sntp_begin(server, SNTP_USER);
    int r = cz_wait_event(&sntp_wq, sntp_got || sntp_owner != SNTP_USER, timeout_ms);
    bool got = sntp_got && sntp_owner == SNTP_USER;
    if (sntp_owner == SNTP_USER)
        sntp_end();
    if (!got)
        return r < 0 ? -CZ_ETIMEDOUT : -CZ_EIO;
    sntp_got = false;
    i64 t = apply_time();
    sntp_auto_done = true;
    CZ_LOGI(NET_TAG, "sntp: time from %s: %lld", server, (long long)t);
    return 0;
}

void net_sntp_auto_start(void)
{
    if (sntp_auto_done || sntp_owner != SNTP_IDLE || !cz_setting_get_int("net.ntp_auto", 1))
        return;
    sntp_begin(default_server(), SNTP_AUTO);
    sntp_auto_deadline = cz_time_ms() + SNTP_AUTO_TRY_MS;
}

/* net thread, outside of lwIP */
void net_sntp_poll(void)
{
    if (sntp_owner != SNTP_AUTO)
        return;
    if (sntp_got) {
        sntp_end();
        sntp_got = false;
        sntp_auto_done = true;
        i64 t = apply_time();
        CZ_LOGI(NET_TAG, "sntp: clock set from %s (%lld)", sntp_name, (long long)t);
    } else if (cz_time_ms() >= sntp_auto_deadline) {
        sntp_end();               /* try again on the next lease */
        CZ_LOGW(NET_TAG, "sntp: no answer from %s", sntp_name);
    }
}
