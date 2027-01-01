/* Firmware model for zero copy: the SMEM service and a 'video_decode' that writes its pictures into
 * the memory lent to it.  It checks the rules of include/cz/smem.h from the firmware's side. */
#pragma once
#include <cz/types.h>
#include <cz/mmal.h>

typedef struct {
    bool refuse_open;         /* no SMEM service */
    bool mute;                /* SMEM does not know protocol 2 */
    int  refuse_import;       /* answer the n-th import (from 1) with no handle, 0 never */
    bool keep;                /* never say that a range is released */
    bool refuse_param;        /* MMAL refuses ZERO_COPY */
    int  grow_at;             /* this input (from 1) brings a larger picture size, 0 never */
} mzero_knobs_t;
extern mzero_knobs_t mzero;

void mzero_reset(void);
unsigned mzero_lent(void);            /* ranges the model still has */
unsigned mzero_imports(void);
unsigned mzero_written(void);         /* pictures written into lent memory */
unsigned mzero_bulk(void);            /* pictures sent by bulk */
#define MZERO_W 64u
#define MZERO_H 32u

/* Hooks of the other mocks. */
int  mzero_smem_data(unsigned dstport, const u8 *payload, unsigned size);
bool mzero_param(u32 port, u32 id, u32 value);          /* false: refuse */
void mzero_post(unsigned dstport, const cz_mm_msg_t *m, bool output);
void mzero_port_disabled(unsigned dstport, u32 port);
void mzero_port_enabled(u32 port);
