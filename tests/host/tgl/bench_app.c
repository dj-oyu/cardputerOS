/* userapps/v3d_bench itself, compiled for the host: its frames are what the
 * sketch examples/tinygl/v3dbench.c must send to the GPU. */
#include <cz/ui.h>
#include <cz/tty.h>
#include <cz/shapo.h>
#include <cz/gfx.h>
#undef CZ_APP
#undef CZ_SHELL_CMD
#define CZ_APP(...) struct unused_app
#define CZ_SHELL_CMD(...) struct unused_cmd
#include "../../../userapps/v3d_bench/v3d_bench.c"

/* scene 0..5, or 6 for `v3dbench stress` with n triangles; leaves the frame in the driver */
int bench_app_frame(int scene, int n, float angle, cz_gl_ctx_t **out)
{
    static u16 picture[BENCH_W * BENCH_H];
    const float dist = scene == 1 ? 5.2f : 3.9f;
    cz_gl_ctx_t *ctx = bench_create_ctx();
    *out = ctx;
    if (!ctx) return -1;
    if (scene < 6 && IS_RT(scene)) return submit_rt_scene(scene, picture, angle, dist);
    if (scene == 6) setup_stress_frame(ctx, (u32)n, 0.03f, angle);
    else setup_scene_frame(ctx, scene, angle, dist);
    return cz_gl_end_frame(ctx, NULL);
}

#ifndef __CARDPUTER_OS__
/* the parts of the app that are not run here */
bool cz_ui_should_quit(void) { return true; }
int cz_ui_get_event(cz_ui_event_t *e, int ms) { return 0; }
void cz_ui_set_title(const char *s) { }
void cz_gfx_present(void) { }
cz_shapo_t *cz_shapo_screen(void) { return NULL; }
#endif
