/* Lower only per-draw slices; verify both the selector and the TMU FIFO. */
static void volume(void)
{
    const char *body[] = {
        "texture(atlas,vec3(uv,layer))",
        "texture(atlas,vec3(uv,0.75))",
        "texture(atlas,vec3(uv,uv.x))",
        "texture(atlas,vec3(uv,layer))+texture(atlas,vec3(uv,0.75))",
        "textureLod(atlas,vec3(uv,layer),1.)"
    };
    for (int array = 0; array < 2; ++array) {
        for (unsigned i = 0; i < sizeof(body)/sizeof(body[0]); ++i) {
            char src[384];
            snprintf(src, sizeof(src),
                "#version 300 es\nprecision highp float;uniform highp %s atlas;"
                "uniform float layer;in vec2 uv;out vec4 color;void main(){color=%s;}",
                array ? "sampler2DArray" : "sampler3D", body[i]);
            sl_stage_t s = {0};
            sl_native_t n = {.vary = 2};
            sl_prog_t *p = compile(src, &s);
            bool ok = sl_native_fragment(p, &s, (u8[]){0,1}, &n);
            assert(ok == (i < 2));
            if (ok) {
                assert(n.layer_selector[0] == !i);
                if (i) assert(n.layer_bits[0] == 0x3f400000u);
                u32 words[SL_NATIVE_INPUTS] = {0};
                for (unsigned j = 0; j < n.fs.count; ++j) {
                    unsigned token = n.fs.input[j];
                    assert(!token || token == SL_NATIVE_TEX0 || token == SL_NATIVE_TEX1);
                    words[j] = !token ? 0x3f400000u : token == SL_NATIVE_TEX0 ? 17 : 42;
                }
                int calls = 0;
                qsim_t q = {.tmu = sample, .tmu_ctx = &calls, .payload = 1, .unif = words};
                for (int j = 0; j < 16; ++j) {
                    q.w[j] = 1.f;
                    q.vary[0][j] = j / 16.f;
                    q.vary[1][j] = .25f;
                }
                run(&q, &n);
                assert(calls == 1);
                for (int j = 0; j < 16; ++j) assert(q.color[j] == 0xff00ff00u);
            }
            sl_free(p);
        }
    }
}
