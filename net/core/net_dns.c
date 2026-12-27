/* Name resolution (lwIP DNS client) and SNTP (lwIP apps/sntp). */
#include "net_priv.h"
#include <cz/hal.h>
#include <cz/services.h>
#include <string.h>

#include "lwip/dns.h"
#include "lwip/apps/sntp.h"

/* ---- DNS ------------------------------------------------------------------------ */
/* Requests live in a static table indexed by (slot, generation) so a late
 * callback for an abandoned (timed out) request is simply ignored.  A name is
 * asked for A and AAAA at the same time, in two slots. */
#define DNS_SLOTS        8
#define DNS_OTHER_MS     50      /* one family answered: wait this long for the other */
#define DNS_OTHER_V4_MS  300     /* ... for IPv4, the fallback */
#define NO_V6_NAMES      8
#define NO_V6_MS         60000

static struct {
    bool       used, done, ok, v6;
    cz_sem_t  *notify;           /* cz_dns_start: posted with the answer */
    u32        gen;
    ip_addr_t  addr;
} dq[DNS_SLOTS];
static cz_waitq_t dq_wq;         /* an answer arrived or a slot became free */

/* Names without an IPv6 address, for a minute: lwIP caches answers only, and
 * every connection to such a host would ask (and wait) again. */
static struct { u32 hash; u64 until_ms; } no_v6[NO_V6_NAMES];
static unsigned no_v6_next;

static u32 name_hash(const char *s)
{
    u32 h = 2166136261u;
    for (; *s; s++)
        h = (h ^ (u8)(*s >= 'A' && *s <= 'Z' ? *s | 0x20 : *s)) * 16777619u;
    return h;
}

static bool known_no_v6(const char *host)
{
    u32 h = name_hash(host);
    for (int i = 0; i < NO_V6_NAMES; i++)
        if (no_v6[i].hash == h && no_v6[i].until_ms > cz_time_ms())
            return true;
    return false;
}

static void dns_found_cb(const char *name, const ip_addr_t *ip, void *arg)
{
    uintptr_t v = (uintptr_t)arg;
    unsigned i = (unsigned)(v & 0x7f);
    u32 gen = (u32)(v >> 8);
    if (!ip && (v & 0x80) && name && !known_no_v6(name)) {      /* also when nobody waits any more */
        no_v6[no_v6_next].hash = name_hash(name);
        no_v6[no_v6_next].until_ms = cz_time_ms() + NO_V6_MS;
        no_v6_next = (no_v6_next + 1) % NO_V6_NAMES;
    }
    if (i >= DNS_SLOTS || !dq[i].used || dq[i].gen != gen || dq[i].done)
        return;
    dq[i].done = true;
    if (ip && IP_IS_V6(ip) == dq[i].v6) {
        dq[i].addr = *ip;
        dq[i].ok = true;
    }
    cz_waitq_wake_all(&dq_wq);
    if (dq[i].notify)
        cz_sem_post(dq[i].notify);
}

bool net_dns_busy(void)
{
    for (int i = 0; i < DNS_SLOTS; i++)
        if (dq[i].used)
            return true;
    return false;
}

static int free_slots(void)
{
    int n = 0;
    for (int i = 0; i < DNS_SLOTS; i++)
        n += !dq[i].used;
    return n;
}

/* Returns the slot (dq[].done when the answer is known already) or an error. */
static int dns_start(const char *host, bool v6)
{
    int i = 0;
    while (dq[i].used)           /* the caller made sure there is one */
        i++;
    dq[i].used = true;
    dq[i].done = dq[i].ok = false;
    dq[i].v6 = v6;
    dq[i].notify = NULL;
    dq[i].gen = (dq[i].gen + 1) & 0xffffff;
    void *arg = (void *)((uintptr_t)i | (v6 ? 0x80u : 0u) | ((uintptr_t)dq[i].gen << 8));
    ip_addr_t a;
    err_t e = dns_gethostbyname_addrtype(host, &a, dns_found_cb, arg,
                                         v6 ? LWIP_DNS_ADDRTYPE_IPV6 : LWIP_DNS_ADDRTYPE_IPV4);
    if (e == ERR_OK) {
        dq[i].addr = a;
        dq[i].done = dq[i].ok = true;
    } else if (e != ERR_INPROGRESS) {
        dq[i].used = false;
        return e == ERR_VAL ? -CZ_EHOSTUNREACH : net_err(e);    /* no DNS server configured */
    }
    return i;
}

static bool is_local_name(const char *host)
{
    size_t n = strlen(host);
    if (n && host[n - 1] == '.')
        n--;
    return n > 6 && !memcmp(host + n - 6, ".local", 6);
}

__attribute__((weak)) int cz_tailscale_resolve(const char *name, u32 *ip_be);

int net_dns_lookup_all(const char *host, int family, cz_ipaddr_t out[2], int timeout_ms)
{
    if (!host || !*host || !out)
        return -CZ_EINVAL;
    if (cz_ipaddr_from_str(host, &out[0]) == 0)
        return family && out[0].family != family ? -CZ_ENOENT : 1;
    u32 ts_ip;
    if (family != 6 && cz_tailscale_resolve && cz_tailscale_resolve(host, &ts_ip) == 0) {
        out[0] = cz_ipaddr_v4(ts_ip);
        return 1;
    }
    if (strlen(host) >= DNS_MAX_NAME_LENGTH || strchr(host, ':'))   /* a bad IPv6 literal */
        return -CZ_EINVAL;
    if (!strcmp(host, "localhost")) {
        return cz_ipaddr_from_str(family == 6 ? "::1" : "127.0.0.1", &out[0]) == 0 ? 1 : -CZ_ENOENT;
    }
    net_ensure();
    net_srcs_t src;
    net_get_srcs(&src);
    bool v6net = src.global6 || src.ula6 || (src.link6 && is_local_name(host));
    bool want6 = family == 6 || (!family && v6net && !known_no_v6(host));
    bool want4 = family == 4 || (!family && (src.v4 || !v6net));
    if (!want4 && !want6)
        want6 = true;            /* no IPv4 here: ask again anyway */
    int need = want4 + want6;
    u64 deadline = cz_time_ms() + (u64)(timeout_ms < 0 ? 0 : timeout_ms);
    if (cz_wait_event(&dq_wq, free_slots() >= need, timeout_ms) < 0)
        return -CZ_ETIMEDOUT;
    int s4 = want4 ? dns_start(host, false) : -CZ_ENOENT;
    int s6 = want6 ? dns_start(host, true) : -CZ_ENOENT;
    int err = want4 ? s4 : s6;
    net_kick();
#define DONE(s) ((s) < 0 || dq[s].done)
#define OK(s)   ((s) >= 0 && dq[s].done && dq[s].ok)
    cz_wait_event(&dq_wq, (DONE(s4) && DONE(s6)) || OK(s4) || OK(s6), net_left(deadline, timeout_ms));
    if (OK(s4) != OK(s6) && !(DONE(s4) && DONE(s6))) {
        int left = net_left(deadline, timeout_ms), more = OK(s4) ? DNS_OTHER_MS : DNS_OTHER_V4_MS;
        cz_wait_event(&dq_wq, DONE(s4) && DONE(s6), left < 0 || left > more ? more : left);
    }
    int n = 0;
    bool all_done = DONE(s4) && DONE(s6);
    if (OK(s6)) {
        if (ip6_addr_islinklocal(ip_2_ip6(&dq[s6].addr)) && netif_default)
            ip6_addr_assign_zone(ip_2_ip6(&dq[s6].addr), IP6_UNICAST, netif_default);
        out[n++] = net_from_ip(&dq[s6].addr);
    }
    if (OK(s4))
        out[n++] = net_from_ip(&dq[s4].addr);
#undef DONE
#undef OK
    if (s4 >= 0)
        dq[s4].used = false;
    if (s6 >= 0)
        dq[s6].used = false;
    cz_waitq_wake_all(&dq_wq);
    if (!n)
        return err < 0 ? err : all_done ? -CZ_ENOENT : -CZ_ETIMEDOUT;
    net_addr_order(out, n, &src);
    return n;
}

int cz_dns_resolve_all(const char *host, int family, cz_ipaddr_t *out, int max, int timeout_ms)
{
    cz_ipaddr_t a[2];
    if (!out || max < 1 || (family && family != 4 && family != 6))
        return -CZ_EINVAL;
    int n = net_dns_lookup_all(host, family, a, timeout_ms);
    for (int i = 0; i < n && i < max; i++)
        out[i] = a[i];
    return n < 0 ? n : CZ_MIN(n, max);
}

int cz_dns_server(unsigned index, u32 *ip)
{
    if (!ip || index >= DNS_MAX_SERVERS) return -CZ_EINVAL;
    net_ensure();
    const ip_addr_t *addr = dns_getserver(index);
    *ip = addr && IP_IS_V4(addr) ? ip4_addr_get_u32(ip_2_ip4(addr)) : 0;
    return 0;
}

/* The lookup without waiting (IPv4 only): cz_dns_finish() takes the answer. */
int cz_dns_start(const char *host, cz_sem_t *notify, u32 *ticket, u32 *ip)
{
    if (!host || !*host || !notify || !ticket || !ip || strlen(host) >= DNS_MAX_NAME_LENGTH)
        return -CZ_EINVAL;
    if (cz_ip_from_str(host, ip) == 0)
        return 0;
    if (cz_tailscale_resolve && cz_tailscale_resolve(host, ip) == 0)
        return 0;
    if (!strcmp(host, "localhost"))
        return cz_ip_from_str("127.0.0.1", ip);
    net_ensure();
    if (!free_slots())
        return -CZ_ETIMEDOUT;
    int i = dns_start(host, false);
    if (i < 0)
        return i == -CZ_EAGAIN ? -CZ_EBUSY : i;
    if (dq[i].done) {
        *ip = ip4_addr_get_u32(ip_2_ip4(&dq[i].addr));
        dq[i].used = false;
        cz_waitq_wake_all(&dq_wq);
        return 0;
    }
    dq[i].notify = notify;
    *ticket = (u32)i | dq[i].gen << 8;
    net_kick();
    return -CZ_EAGAIN;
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
    cz_waitq_wake_all(&dq_wq);
    return rc;
}

int cz_dns_resolve(const char *host, u32 *ip_be, int timeout_ms)
{
    if (!ip_be)
        return -CZ_EINVAL;
    cz_ipaddr_t a[2];
    int r = net_dns_lookup_all(host, 4, a, timeout_ms);
    if (r < 0)
        return r;
    *ip_be = a[0].v4;
    return 0;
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
    if (s && *s && strcmp(s, "pool.ntp.org"))
        return s;
    net_srcs_t src;               /* of the pool's names, only "2." has IPv6 addresses */
    net_get_srcs(&src);
    return !src.v4 && (src.global6 || src.ula6) ? "2.pool.ntp.org" : "pool.ntp.org";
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
