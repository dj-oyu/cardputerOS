/* The V3D benchmark's own code for selftest_tgl.c. */
#ifdef CZ_SELFTEST_TGL
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "../../tests/host/tgl/bench_app.c"

int bench_app_setup(int scene, int n, float angle, cz_gl_ctx_t *c);
int bench_app_setup(int scene, int n, float angle, cz_gl_ctx_t *c)
{
    cz_gl_bind(c);
    if (scene == 6) setup_stress_frame(c, (u32)n, 0.03f, angle);
    else if (IS_RT(scene)) return submit_rt_scene(scene, NULL, angle, 3.9f);
    else setup_scene_frame(c, scene, angle, scene == 1 ? 5.2f : 3.9f);
    return 0;
}
#endif
