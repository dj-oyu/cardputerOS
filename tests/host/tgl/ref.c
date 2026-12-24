/* lib/tgl/run.c once more, with the stack interpreter: ref_run_*(). */
#include "../../../lib/tgl/run_priv.h"
int ref_vm_call(tgl_vm_t *vm, int func, const tgl_cell_t *args, u32 nargs);
static tgl_prog_t *ref_compile(const char *src, size_t len, tgl_error_t *err)
{
    tgl_prog_t *p = tgl_compile_stack(src, len, err);
    if (p) p->nins = p->ncode;          /* tgl_trap() finds the line         */
    return p;
}
#define tgl_compile     ref_compile
#define tgl_vm_call     ref_vm_call
#define tgl_exit        ref_exit
#define tgl_ended       ref_ended
#define tgl_stopped     ref_stopped
#define tgl_run_open    ref_run_open
#define tgl_run_close   ref_run_close
#define tgl_run_frame   ref_run_frame
#define tgl_run_pixels  ref_run_pixels
#define tgl_run_show    ref_run_show
#define tgl_run_metrics ref_run_metrics
#define tgl_run_fps     ref_run_fps
void ref_run_close(tgl_run_t *r);
#include "../../../lib/tgl/run.c"
