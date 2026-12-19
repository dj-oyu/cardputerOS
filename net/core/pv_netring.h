/* Frame rings of the paravirtual NIC (see include/cz/pv.h, struct czpv_net).
 * Header-only and free of kernel dependencies so that tests/host/net can
 * exercise it against a simulated host.
 *
 * Ring = SPSC, `slots` slots of `slot_size` bytes at `data`; slot = u32 length
 * (little endian) followed by the frame. head/tail are free-running u32.  */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <cz/pv.h>

#ifndef PVR_BARRIER
#define PVR_BARRIER() __asm__ volatile("dmb ish" ::: "memory")
#endif

static inline uint32_t pvr_slots(volatile struct czpv_net_ring *r)
{
    uint32_t n = r->slots;
    return n ? n : CZPV_NET_SLOTS;
}

static inline uint32_t pvr_slot_size(volatile struct czpv_net_ring *r)
{
    uint32_t n = r->slot_size;
    return n >= 64 ? n : CZPV_NET_SLOT_SIZE;
}

/* Producer: copy one frame into the ring. Returns 0, -1 full, -2 too big. */
static inline int pvr_put(volatile struct czpv_net_ring *r, volatile uint8_t *data,
                          const void *frame, size_t len)
{
    uint32_t slots = pvr_slots(r), ssz = pvr_slot_size(r);
    if (len + 4 > ssz)
        return -2;
    uint32_t head = r->head;
    if ((uint32_t)(head - r->tail) >= slots)
        return -1;
    volatile uint8_t *slot = data + (size_t)(head % slots) * ssz;
    uint32_t l = (uint32_t)len;
    slot[0] = (uint8_t)l;
    slot[1] = (uint8_t)(l >> 8);
    slot[2] = (uint8_t)(l >> 16);
    slot[3] = (uint8_t)(l >> 24);
    memcpy((void *)(slot + 4), frame, len);
    PVR_BARRIER();
    r->head = head + 1;
    return 0;
}

/* Consumer: pointer to the next frame (valid until pvr_pop), its length via
 * *len. Returns NULL when empty. A bogus length is reported as len = 0. */
static inline const volatile uint8_t *pvr_peek(volatile struct czpv_net_ring *r,
                                               volatile uint8_t *data, size_t *len)
{
    uint32_t slots = pvr_slots(r), ssz = pvr_slot_size(r);
    uint32_t tail = r->tail;
    if (r->head == tail)
        return NULL;
    PVR_BARRIER();
    volatile uint8_t *slot = data + (size_t)(tail % slots) * ssz;
    uint32_t l = (uint32_t)slot[0] | ((uint32_t)slot[1] << 8) | ((uint32_t)slot[2] << 16) |
                 ((uint32_t)slot[3] << 24);
    *len = (l == 0 || l + 4 > ssz) ? 0 : l;
    return slot + 4;
}

static inline void pvr_pop(volatile struct czpv_net_ring *r)
{
    PVR_BARRIER();
    r->tail = r->tail + 1;
}
