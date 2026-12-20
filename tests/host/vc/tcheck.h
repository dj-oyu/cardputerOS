/* Shared check counter for the drivers/vc host suite.
 *
 * test_vc.c owns the counters and the drive() pump that walks the mock VPU
 * peer together with our receive path.  The MMAL client (test_mmal.c) and the
 * mock MMAL worker (mock_mmal.c) link into the same binary and report through
 * this one macro, so a wrong frame on either side fails loudly instead of
 * silently confusing the two halves.  Exit status stays "number of failed
 * checks" exactly as before.                                          */
#pragma once
#include <stdio.h>

extern int checks, fails;

#define CHECK(cond, ...) do {                                              \
    checks++;                                                            \
    if (!(cond)) {                                                       \
        fails++;                                                         \
        printf("FAIL %s:%d: ", __func__, __LINE__);                      \
        printf(__VA_ARGS__);                                             \
        printf("\n");                                                    \
    }                                                                    \
} while (0)

/* Drive the mock peer and our RX path until both sides are quiet
 * (implemented in test_vc.c; safe to call re-entrantly).                 */
void drive(void);
