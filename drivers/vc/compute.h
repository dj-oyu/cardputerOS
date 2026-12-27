/* Private VC driver interface. Only trusted, built-in jobs may use it.
 * Control and all buffers must remain allocated on uncertain completion. */
#pragma once
#include <cz/types.h>
/* Read-only VPM budget for disjoint horizontal FP32 stripes. */
#define CZ_VC_WORK_GROUP 1
unsigned cz_vc_worker_limit(unsigned rows);
int cz_vc_launch_group(const u32 *control, unsigned workers, unsigned rows);
int cz_vc_launch_one(const u32 *control);
