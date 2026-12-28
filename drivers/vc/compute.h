/* Private VC driver interface. Only trusted, built-in jobs may use it.
 * Control and all buffers must remain allocated on uncertain completion. */
#pragma once
#include <cz/types.h>
#include <cz/vc_vadd.h>
/* Completed accelerated vector additions, for the pipeline diagnostic. */
u32 cz_vc_vadd_completions(void);
typedef struct {
    u64 prepare, submit, finish;
    unsigned launches, copied, workers, rows, checks_in_flight;
} vc_add_profile;
vc_add_profile cz_vc_vadd_profile(void);
int cz_vc_pingpong_ssbo(u8 **base, const float *a, const float *b, unsigned count,
                        vc_vec_op op, float scale, vc_add_profile *profile);
int cz_vc_submit_vadd(const u32 *control, unsigned words, bool shared);
enum { VC_ADD_WORKERS = 4 };
int cz_vc_vadd_run(u8 **base, const float *a, const float *b, unsigned count,
                   unsigned workers, bool overlap);
/* An accepted group owns the VPM until finish. Keep this ticket at its
 * original address, and keep the program, uniforms and buffers alive.
 * Begin never sleeps. Finish consumes the ticket once. On -CZ_ETIMEDOUT
 * the GPU stays quarantined and all referenced storage must stay pinned. */
typedef struct { u64 generation; } vc_srq_ticket;
int cz_vc_group_begin(vc_srq_ticket *ticket, const u32 *control, unsigned words,
                      unsigned workers, unsigned rows);
int cz_vc_group_finish(vc_srq_ticket *ticket);
int cz_vc_submit_group(const u32 *control, unsigned words, unsigned workers, unsigned rows);
/* Read-only VPM budget for disjoint horizontal FP32 stripes. */
#define CZ_VC_WORK_GROUP 1
unsigned cz_vc_worker_limit(unsigned rows);
int cz_vc_launch_group(const u32 *control, unsigned workers, unsigned rows);
int cz_vc_launch_one(const u32 *control);
