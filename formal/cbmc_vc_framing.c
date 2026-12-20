/* CBMC bounded model checking harness for VCHIQ slot framing & stride math.
 *
 * Verifies that for ANY payload length and ANY slot byte offset:
 *   1. 8-byte aligned message stride never overflows and fits within a 4096-byte slot
 *      when accepted by vc_msg_size_valid().
 *   2. PADDING calculation when a message does not fit in the remaining bytes of
 *      a slot fills the slot EXACTLY to byte 4096 without crossing or underflowing.
 *   3. Slot queue index wrapping ((pos >> 12) & 63) is always in [0, 63].
 */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VCHIQ_SLOT_SIZE           4096u
#define VCHIQ_HEADER_SIZE         8u
#define VCHIQ_MAX_MSG_SIZE        (VCHIQ_SLOT_SIZE - VCHIQ_HEADER_SIZE)
#define VCHIQ_MAX_SLOTS_PER_SIDE  64u

static inline bool vc_msg_size_valid(uint32_t size)
{
    return size <= VCHIQ_MAX_MSG_SIZE;
}

static inline uint32_t vc_calc_stride(uint32_t size)
{
    /* Assumes vc_msg_size_valid(size): header (8) + payload rounded up to 8 B */
    return (uint32_t)((size + VCHIQ_HEADER_SIZE + 7u) & ~7u);
}

#ifdef __CPROVER__
uint32_t nondet_u32(void);
#else
static uint32_t nondet_u32(void) { return 128u; }
#endif

int main(void)
{
    uint32_t size = nondet_u32();
    uint32_t tx_pos = nondet_u32();

    /* tx_pos is always 8-byte aligned in VCHIQ */
    tx_pos &= ~7u;
    uint32_t off = tx_pos & (VCHIQ_SLOT_SIZE - 1u);
    uint32_t qidx = (tx_pos >> 12) & (VCHIQ_MAX_SLOTS_PER_SIDE - 1u);
    assert(qidx < VCHIQ_MAX_SLOTS_PER_SIDE);
    assert((off & 7u) == 0u);
    assert(off < VCHIQ_SLOT_SIZE);

    if (vc_msg_size_valid(size)) {
        uint32_t stride = vc_calc_stride(size);
        assert((stride & 7u) == 0u);
        assert(stride >= VCHIQ_HEADER_SIZE);
        assert(stride <= VCHIQ_SLOT_SIZE);
        assert(stride >= size + VCHIQ_HEADER_SIZE);

        uint32_t rem = VCHIQ_SLOT_SIZE - off;
        if (stride > rem) {
            /* Must emit PADDING header to reach slot end (4096) */
            assert(rem >= VCHIQ_HEADER_SIZE);
            uint32_t pad_payload = rem - VCHIQ_HEADER_SIZE;
            assert(vc_msg_size_valid(pad_payload));
            uint32_t pad_stride = vc_calc_stride(pad_payload);
            assert(off + pad_stride == VCHIQ_SLOT_SIZE);
            /* Next message starts at offset 0 of the next slot and fits */
            assert(stride <= VCHIQ_SLOT_SIZE);
        } else {
            /* Fits directly in current slot without crossing 4096 */
            assert(off + stride <= VCHIQ_SLOT_SIZE);
        }
    }

    return 0;
}
