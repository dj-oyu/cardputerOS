/* Execute queued descriptors only at finish, so premature reuse of either
 * input or its uniforms corrupts the result. The opcode tests are separate. */
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <cz/mem.h>
static void *addresses[65536];
static unsigned address_count;
static u32 record(const void *p)
{
    assert(address_count < CZ_ARRAY_SIZE(addresses));
    addresses[address_count] = (void *)p;
    return address_count++;
}
#undef CZ_DMA_BUS
#define CZ_DMA_BUS(p) record(p)
#include "../../../drivers/vc/pingpong.c"

static void *allocs[5];
static unsigned reservation = 64, outstanding, started, finished, overlapped, lines;
static bool timeout, corrupt, reject;
static unsigned fail_at, allocations, bad_group, timeout_group, cleaned, checked;
static u32 pending[2 * VC_ADD_WORKERS];
static unsigned words, workers, stripe;
static vc_srq_ticket *owner;

void *cz_memalign(size_t align, size_t size)
{
    if (++allocations == fail_at) return NULL;
    void *p = aligned_alloc(align, size);
    assert(p);
    for (unsigned i = 0; i < 5; ++i)
        if (!allocs[i]) { allocs[i] = p; outstanding++; return p; }
    abort();
}
void *cz_dma_alloc(size_t size, size_t align) { return cz_memalign(align, size); }
void cz_free(void *p)
{
    if (!p) return;
    for (unsigned i = 0; i < 5; ++i)
        if (allocs[i] == p) {
            allocs[i] = NULL;
            outstanding--;
            free(p);
            return;
        }
    abort();
}
void cz_dma_free(void *p) { cz_free(p); }
void cz_yield(void) { assert(!owner); }
u64 cz_time_us(void) { static u64 t; return ++t; }
void cz_dcache_clean(const void *p, size_t n)
{
    assert(!((uintptr_t)p % LINE) && !(n % LINE));
    if (owner) {
        u32 *u = addresses[pending[0]];
        assert(p != addresses[u[0]] && p != addresses[u[1]]);
        overlapped++;
    }
}
void cz_dcache_clean_invalidate(const void *p, size_t n)
{
    assert(!((uintptr_t)p % LINE) && n && !(n % LINE));
    if (owner) {
        u32 *u = addresses[pending[0]];
        float *active = addresses[u[2]];
        assert(p == active + workers * (words/3) * stripe * LANES);
        cleaned++;
    }
}
void cz_dcache_invalidate(void *p, size_t n)
{
    assert(!((uintptr_t)p % LINE) && n && !(n % LINE));
    if (owner) {
        u32 *u = addresses[pending[0]];
        assert((u8 *)p + n == addresses[u[2]] && n == CAP * sizeof(float));
        checked++;
    }
}
unsigned cz_vc_worker_limit(unsigned rows) { return reservation / rows; }
int cz_tty_printf(cz_tty_t *tty, const char *fmt, ...)
{
    if (!strncmp(fmt, "op=", 3)) lines++;
    return 0;
}
int cz_vc_group_begin(vc_srq_ticket *ticket, const u32 *ctl, unsigned len,
                      unsigned nw, unsigned rows)
{
    assert(!owner && nw <= VC_ADD_WORKERS && len % 3 == 0 && len <= 120);
    if (reject) return -CZ_EBUSY;
    memcpy(pending, ctl, nw * 2 * sizeof(u32));
    owner = ticket;
    words = len;
    workers = nw;
    stripe = rows;
    started++;
    return 0;
}
int cz_vc_group_finish(vc_srq_ticket *ticket)
{
    assert(owner == ticket);
    owner = NULL;
    if (timeout || started == timeout_group) return -CZ_ETIMEDOUT;
    for (unsigned w = 0; w < workers; w++) {
        u32 *u = addresses[pending[2*w]];
        u64 *program = addresses[pending[2*w+1]];
        u64 expected[SHARED_WORDS];
        unsigned size = vadd_op_build(expected, words/3, stripe, 2*w*stripe,
                                      workers > 1, true, (vc_vec_op)lines);
        assert(size && !memcmp(expected, program, size * sizeof(u64)));
        for (unsigned j = 0; j < words; j += 3) {
            float *a = addresses[u[j]], *b = addresses[u[j+1]], *out = addresses[u[j+2]];
            for (unsigned i = 0; i < LANES*stripe; i++)
                out[i] = vc_vec_ref((vc_vec_op)lines, a[i], b[i]);
            if (started == bad_group) out[0] = 123456;
            if (corrupt) out[1] = 123456;
        }
    }
    finished++;
    return 0;
}

static void ssbo_test(void)
{
    enum { N = 2*CAP + 257 + 3 };
    static _Alignas(64) float a[N], b[N];
    for (unsigned i = 0; i < N; i++) {
        a[i] = (float)((int)(i%233) - 37);
        b[i] = (float)((int)(i%977) - 54);
    }
    for (unsigned pass = 0; pass <= VC_VEC_COUNT; pass++) {
        float scale = pass == VC_VEC_COUNT ? .25f : 1;
        lines = pass % VC_VEC_COUNT;
        address_count = started = finished = overlapped = cleaned = checked = 0;
        u8 *base = NULL;
        vc_add_profile p;
        assert(!cz_vc_pingpong_ssbo(&base, a, b, N, lines, scale, &p));
        assert(base && p.launches == 3 && p.workers == 2 && !p.copied);
        assert(started == 3 && finished == 3 && overlapped == 4);
        assert(p.checks_in_flight == 2 && checked == 2 && cleaned == 2);
        for (unsigned i = 0; i < N; i++) {
            float x = vc_vec_ref(lines, scale == 1 ? a[i] : a[i]*scale, b[i]);
            assert(!memcmp(&x, base + LINE + 4*i, 4));
        }
        cz_free(base);
        assert(!outstanding);
    }
    lines = VC_VEC_ADD;
    vc_add_profile profile;
    for (unsigned k = 1; k <= 2; k++) {
        u8 *result = NULL;
        started = finished = checked = cleaned = 0;
        assert(!cz_vc_pingpong_ssbo(&result, a, b, k == 1 ? 257 : 2*CAP, lines, 1, &profile));
        assert(started == k && finished == k && profile.checks_in_flight == k-1);
        assert(checked == k-1 && cleaned == k-1);
        cz_free(result);
    }
    u8 *result = NULL;
    for (bad_group = 1; bad_group <= 3; bad_group++) {
        started = finished = 0;
        assert(cz_vc_pingpong_ssbo(&result, a, b, N, lines, .25f, &profile) == -CZ_EPROTO);
        assert(!result && !owner && !outstanding && started == finished);
        assert(started == (bad_group == 1 ? 2 : 3));
    }
    bad_group = 1;
    timeout_group = 2;
    started = finished = 0;
    assert(cz_vc_pingpong_ssbo(&result, a, b, N, lines, .25f, &profile) == -CZ_EIO);
    assert(!result && started == 2 && finished == 1 && outstanding == 3);
    for (unsigned i = 0; i < 5; ++i) cz_free(allocs[i]);
    bad_group = timeout_group = 0;
}

static int sweep(unsigned w, unsigned n)
{
    address_count = allocations = lines = started = finished = overlapped = 0;
    return cz_vc_pingpong(NULL, w, n);
}
int main(void)
{
    assert(cz_vc_pingpong_cpu_check());
    ssbo_test();
    assert(sweep(3, 1) == -CZ_EINVAL && sweep(1, 0) == -CZ_EINVAL);
    assert(sweep(1, 65537) == -CZ_EINVAL);
    unsigned sizes[] = {1, 257, 4096, 4112, 8193, 65536};
    for (unsigned w = 1; w <= 4; w *= 2) {
        for (unsigned k = 0; k < CZ_ARRAY_SIZE(sizes); k++) {
            unsigned n = sizes[k], batches = (n + CAP - 1) / CAP;
            assert(!sweep(w, n) && lines == VC_VEC_COUNT && !outstanding);
            assert(started == 2 * lines * batches && started == finished);
            assert(overlapped == 2 * lines * (batches - 1));
        }
    }
    reservation = 8;
    assert(!sweep(4, 12345) && stripe == 1 && !outstanding);
    reservation = 0;
    assert(sweep(1, 16) == -CZ_ENODEV && !outstanding);
    reservation = 64;
    for (fail_at = 1; fail_at <= 5; fail_at++)
        assert(sweep(2, 32) == -CZ_ENOMEM && !outstanding);
    reject = true;
    assert(sweep(2, 32) == -CZ_EBUSY && !outstanding);
    reject = false;
    corrupt = true;
    assert(sweep(2, 32) == -CZ_EPROTO && !outstanding);
    corrupt = false;
    timeout = true;
    assert(sweep(2, 32) == -CZ_ETIMEDOUT && outstanding == 3);
    for (unsigned i = 0; i < 5; ++i) cz_free(allocs[i]);
    puts("ping-pong ownership, tails, drain and failure paths OK");
}
