/* Hooks of smp.c for a worker core that is lent out (resident.c). */
#pragma once
#include <cz/types.h>

#define MSG_LEND  2u                /* to a worker */
#define MSG_LENT  4u                /* to core 0: the state changed */
#ifdef CZ_POOL_RESIDENT
void cz__smp_lent_busy(u64 *us);
void cz__smp_lent(int core, u32 msg);               /* worker: run the resident, if this core is to */
void cz__smp_lent_isr(u32 msg);                     /* core 0 */
void cz__smp_lend_adjust(u32 *on, int *want, int limit);     /* cz_parallel_for: leave its core out */
#else
static inline void cz__smp_lent_busy(u64 *us) {}
static inline void cz__smp_lent(int core, u32 msg) {}
static inline void cz__smp_lent_isr(u32 msg) {}
static inline void cz__smp_lend_adjust(u32 *on, int *want, int limit) {}
#endif
