/* Lending ARM memory to the VideoCore: the firmware's shared memory service 'SMEM' (drivers/vc/smem.c).
 *
 * A lent range becomes a memory object of the firmware, named by a handle.  A port in zero-copy mode
 * (cz_mmal_port_zero_copy) takes that handle as its buffer, and the VideoCore then reads and writes the
 * range itself.  The firmware keeps a reference while it works, so the range may only be reused or freed
 * after cz_smem_take_back() returned 0.
 *
 * Thread context; the calls block.  Only on the device: elsewhere cz_smem_open() returns -CZ_ENODEV. */
#pragma once
#include <cz/types.h>

#define CZ_SMEM_ALIGN 4096u       /* address and size of a lent range */

/* Opens the service for one more user; the last cz_smem_close() closes it.  It stays open while
 * anything is lent.  <0 when the firmware has no such service or does not announce releases. */
int cz_smem_open(void);
void cz_smem_close(void);

/* Lends a contiguous range.  The CPU cache is cleaned and emptied of it here; from then on the CPU
 * must not write to it, and must call cz_dcache_invalidate() before it reads what the VideoCore wrote.
 * -CZ_ETIMEDOUT: no answer came, so the firmware may have the range: never free it.  Any other error
 * leaves it with the caller. */
int cz_smem_lend(void *mem, u32 size, u32 *handle);

/* Gives up the handle and waits until the firmware has let go of the range.  Nonzero: it has not (yet),
 * and the memory must stay allocated; the call may be repeated with the same handle. */
int cz_smem_take_back(u32 handle, int timeout_ms);

/* Ranges the firmware still has. */
unsigned cz_smem_lent(void);
