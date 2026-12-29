/* Independent explicit and gradient LOD, immutable RED volume and
 * half-float RG array. Layer 0 is distinct from layer 1 at every level. */
static int probe_formats(cz_tty_t *tty)
{
    unsigned tex[2], sm;
    glGenTextures(2, tex);
    glGenSamplers(1, &sm);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_3D, tex[0]);
    glTexStorage3D(GL_TEXTURE_3D, 2, GL_R8, 2, 2, 2);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    const u8 red[8] = {64,64,64,64,64,64,64,64};
    glTexSubImage3D(GL_TEXTURE_3D, 0, 0,0,0, 2,2,2, GL_RED, GL_UNSIGNED_BYTE, red);
    glTexSubImage3D(GL_TEXTURE_3D, 1, 0,0,0, 1,1,1, GL_RED, GL_UNSIGNED_BYTE, (u8[]){192});
    glSamplerParameteriv(sm, GL_TEXTURE_MIN_FILTER, (int[]){GL_LINEAR_MIPMAP_LINEAR});
    glSamplerParameterfv(sm, GL_TEXTURE_MAX_LOD, (float[]){.5f});
    float f = 0;
    glGetSamplerParameterfv(sm, GL_TEXTURE_MAX_LOD, &f);
    glBindSampler(0, sm);
    if (f != .5f || glGetError()) return 1;
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D_ARRAY, tex[1]);
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, 2, GL_RG16F, 2, 2, 2);
    const u16 rg[] = {0x3c00,0,0x3400,0x3a00};
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 1, 0,0,0, 1,1,2, GL_RG, GL_HALF_FLOAT, rg);
    glTexParameteriv(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, (int[]){1});
    glTexParameterfv(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_LOD, (float[]){-1.25f});
    glGetTexParameterfv(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_LOD, &f);
    if (f != -1.25f || glGetError()) return 2;
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "#version 300 es\nin vec2 pos;void main(){gl_Position=vec4(pos,0.,1.);}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "#version 300 es\nprecision highp float;uniform highp sampler3D vol;"
        "uniform highp sampler2DArray layers;out vec4 color;void main(){"
        "float a=textureLod(vol,vec3(.5),1.).r;"
        "float b=texture(vol,vec3(gl_FragCoord.xy,.5)).r;"
        "vec2 c=textureLod(layers,vec3(.5,.5,1.),1.).rg;"
        "color=vec4((a+b)*.5,c,1.);}");
    if (!vs || !fs) return 3;
    unsigned p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    int ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) return 4;
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "vol"), 0);
    glUniform1i(glGetUniformLocation(p, "layers"), 1);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    const float pos[] = {-1,-1, 1,-1, -1,1};
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, pos);
    glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    u8 pixel[4] = {0};
    glReadPixels(12, 14, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    if (glGetError() || pixel[0] < 118 || pixel[0] > 138 || pixel[1] < 54 ||
        pixel[1] > 74 || pixel[2] < 181 || pixel[2] > 201) {
        cz_tty_printf(tty, "formats rgb=%d,%d,%d\n", pixel[0], pixel[1], pixel[2]);
        return 5;
    }
    return 0;
}
