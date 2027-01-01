/* The firmware's shared memory service 'SMEM': include/cz/smem.h, docs/modules/vc.md.
 *
 * A request is { type, id, body }.  An answer begins with the id; what the firmware says by itself
 * has bit 31 set and its type below.  One lock covers a whole exchange: lending is rare. */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/smem.h>
#include <cz/vchiq.h>
#include <string.h>

#define SM_TAG "smem"
#define SM_MS  3000

enum { SM_FREE = 4, SM_IMPORT = 8, SM_VERSION = 9, SM_MEM_REPLY = 10, SM_RELEASED = 11, SM_MEM_REQUEST = 12 };
#define SM_ASYNC 0x80000000u

typedef struct {
    u32 type, id, caching, addr, size, tag, allocator;
    char name[32];
} sm_import_t;
_Static_assert(sizeof(sm_import_t) == 60, "the firmware's layout");

typedef struct {
    u32 tag;                      /* 0: free slot */
    u32 handle, addr, size;
    bool freed;                   /* SM_FREE was sent */
} sm_loan_t;

static struct {
    cz_mutex_t lock;
    bool opened;
    unsigned users, handle;
    u32 next_id, next_tag;
    u32 answer_id, answer;        /* the last answer */
    sm_loan_t loan[16];
} sm;

static sm_loan_t *loan_by_tag(u32 tag)
{
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(sm.loan); i++)
        if (sm.loan[i].tag == tag)
            return &sm.loan[i];
    return NULL;
}

static u32 new_id(void)
{
    sm.next_id = (sm.next_id + 1) & ~SM_ASYNC;
    return sm.next_id ? sm.next_id : (sm.next_id = 1);
}

unsigned cz_smem_lent(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(sm.loan); i++)
        n += sm.loan[i].tag != 0;
    return n;
}

static int sm_send(const void *msg, unsigned size)
{
    return cz_vchiq_send(sm.handle, msg, size, SM_MS);
}

/* Takes one message. */
static int sm_step(int ms)
{
    u32 w[16];
    memset(w, 0, sizeof w);
    int n = cz_vchiq_recv(sm.handle, w, sizeof w, NULL, ms);
    if (n == -CZ_EINVAL) {        /* the service is gone; what it had stays lent */
        sm.opened = false;
        return -CZ_ECONNRESET;
    }
    if (n < 0)
        return n == -CZ_EAGAIN ? -CZ_ETIMEDOUT : n;
    if (w[0] == (SM_ASYNC | SM_RELEASED)) {
        sm_loan_t *l = w[3] ? loan_by_tag(w[3]) : NULL;
        if (l && l->addr == w[1])
            memset(l, 0, sizeof *l);
        else
            CZ_LOGW(SM_TAG, "release of an unknown range %08x", w[1]);
    } else if (w[0] == (SM_ASYNC | SM_MEM_REQUEST)) {
        const u32 no[5] = { SM_MEM_REPLY, new_id(), w[1], 0, 0 };
        CZ_LOGW(SM_TAG, "the firmware asked for %u bytes: refused", w[2]);
        return sm_send(no, sizeof no);
    } else {
        sm.answer_id = w[0];
        sm.answer = w[1];
    }
    return 0;
}

/* Until the answer `id` came, or (l) until the firmware let go of l. */
static int sm_wait(u32 id, const sm_loan_t *l, int ms)
{
    u64 end = cz_time_ms() + (u64)ms;
    for (;;) {
        if (l ? !l->tag : sm.answer_id == id)
            return 0;
        i64 left = (i64)(end - cz_time_ms());
        if (left <= 0)
            return -CZ_ETIMEDOUT;
        int r = sm_step((int)left);
        if (r < 0)
            return r;
    }
}

static int sm_connect(void)
{
    short peer = 0;
    int r = cz_vchiq_connect();
    if (r == 0)                   /* a minimum of 0 would mean VCHIQ's own, 3 */
        r = cz_vchiq_open(CZ_VCHIQ_FOURCC('S', 'M', 'E', 'M'), 1, 1, &sm.handle, &peer, SM_MS);
    if (r < 0)
        return r;
    sm.opened = true;
    sm.answer_id = 0;
    /* Protocol 2: the firmware tells when it is done with a range.  Without that nothing can be lent. */
    const u32 hello[3] = { SM_VERSION, new_id(), 2 };
    r = sm_send(hello, sizeof hello);
    if (r == 0)
        r = sm_wait(SM_ASYNC | SM_VERSION, NULL, 1000);
    if (r < 0) {
        CZ_LOGW(SM_TAG, "no release messages (%d)", r);
        (void)cz_vchiq_close(sm.handle, SM_MS);
        sm.opened = false;
    }
    return r;
}

int cz_smem_open(void)
{
    if (cz_platform() != CZ_PLATFORM_HW)
        return -CZ_ENODEV;
    cz_mutex_lock(&sm.lock);
    int r = sm.opened ? 0 : sm_connect();
    if (r == 0)
        sm.users++;
    cz_mutex_unlock(&sm.lock);
    return r;
}

void cz_smem_close(void)
{
    cz_mutex_lock(&sm.lock);
    if (sm.users)
        sm.users--;
    if (sm.opened && !sm.users) {
        while (cz_smem_lent() && sm_step(0) == 0)     /* late releases */
            ;
        if (cz_smem_lent()) {
            CZ_LOGW(SM_TAG, "%u ranges still lent: the service stays open", cz_smem_lent());
        } else if (sm.opened) {
            (void)cz_vchiq_close(sm.handle, SM_MS);
            sm.opened = false;
        }
    }
    cz_mutex_unlock(&sm.lock);
}

int cz_smem_lend(void *mem, u32 size, u32 *handle)
{
    if (!mem || !size || !handle || ((uintptr_t)mem | size) & (CZ_SMEM_ALIGN - 1))
        return -CZ_EINVAL;
    *handle = 0;
    cz_mutex_lock(&sm.lock);
    int r = -CZ_ENOTCONN;
    sm_loan_t *l = loan_by_tag(0);
    if (!sm.opened || !l) {
        if (!l)
            r = -CZ_ENOSPC;
        goto out;
    }
    cz_dcache_clean_invalidate(mem, size);
    sm_import_t im = { .type = SM_IMPORT, .id = new_id(), .caching = 1 /* not cached by the GPU */,
                       .addr = CZ_PHYS_TO_BUS(mem), .size = size, .name = "cardputeros" };
    im.tag = 0x435A0000u | (++sm.next_tag & 0xFFFFu);
    sm.answer_id = 0;
    r = sm_send(&im, sizeof im);
    if (r < 0)
        goto out;
    *l = (sm_loan_t){ .tag = im.tag, .addr = im.addr, .size = size };
    r = sm_wait(im.id, NULL, SM_MS);
    if (r < 0) {
        r = -CZ_ETIMEDOUT;        /* the slot stays taken: the range may be theirs */
    } else if (!sm.answer) {
        memset(l, 0, sizeof *l);
        r = -CZ_EIO;
    } else {
        *handle = l->handle = sm.answer;
    }
out:
    cz_mutex_unlock(&sm.lock);
    return r;
}

int cz_smem_take_back(u32 handle, int timeout_ms)
{
    if (!handle)
        return -CZ_EINVAL;
    cz_mutex_lock(&sm.lock);
    sm_loan_t *l = NULL;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(sm.loan) && !l; i++)
        if (sm.loan[i].tag && sm.loan[i].handle == handle)
            l = &sm.loan[i];
    int r = 0;
    if (!l) {
        r = -CZ_ENOENT;
    } else if (!sm.opened) {
        r = -CZ_ENOTCONN;
    } else {
        if (!l->freed) {
            const u32 give[4] = { SM_FREE, new_id(), handle, 0 };
            r = sm_send(give, sizeof give);
            l->freed = r == 0;
        }
        if (r == 0)
            r = sm_wait(0, l, timeout_ms);
    }
    cz_mutex_unlock(&sm.lock);
    return r;
}
