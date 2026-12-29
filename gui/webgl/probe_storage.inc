/* Exercise the public ES texture API from an ordinary 64x64 context. */
static int probe_storage(cz_tty_t *tty)
{
    unsigned tex[3] = {0}, fbo = 0, sampler = 0;
    int v = 0;
    glGenTextures(3, tex);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, 64);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_IMMUTABLE_LEVELS, &v);
    if (v != 1 || glGetError()) return 1;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    if (glGetError() != GL_INVALID_OPERATION) return 2;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[0], 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return 3;
    glClearColor(1,0,0,1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawBuffers(1, (int[]){GL_NONE});
    glClearColor(0,1,0,1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawBuffers(1, (int[]){GL_COLOR_ATTACHMENT0});
    u8 pixel[4] = {0};
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    if (pixel[0] != 255 || pixel[1] || glGetError()) return 4;
    glGenSamplers(1, &sampler);
    glBindSampler(0, sampler);
    glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glGetSamplerParameteriv(sampler, GL_TEXTURE_WRAP_R, &v);
    if (v != GL_CLAMP_TO_EDGE || glGetError()) return 5;
    const u8 colors[] = {0,0,255,255, 0,255,0,255};
    glBindTexture(GL_TEXTURE_3D, tex[1]);
    glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA8, 1,1,2);
    glTexSubImage3D(GL_TEXTURE_3D, 0,0,0,0,1,1,2, GL_RGBA, GL_UNSIGNED_BYTE, colors);
    glBindTexture(GL_TEXTURE_2D_ARRAY, tex[2]);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1,1,2,0, GL_RGBA, GL_UNSIGNED_BYTE, colors);
    if (glGetError()) return 6;
    glBindTexture(GL_TEXTURE_2D, 0);
    const char *vs = "#version 300 es\nin vec2 pos;void main(){gl_Position=vec4(pos,0.0,1.0);}";
    const char *fragment[] = {
        "#version 300 es\nprecision mediump float;uniform highp sampler3D tex;"
        "out vec4 col;void main(){col=texture(tex,vec3(0.5,0.5,1.0));}",
        "#version 300 es\nprecision mediump float;uniform highp sampler2DArray tex;"
        "out vec4 col;void main(){col=texture(tex,vec3(0.5,0.5,0.0));}",
        "#version 300 es\nprecision highp float;uniform sampler2D tex;"
        "out vec4 col;void main(){col=texture(tex,vec2(0.5));}"
    };
    const float pos[] = {-1,-1, 1,-1, -1,1};
    glVertexAttribPointer(0,2,GL_FLOAT,false,0,pos);
    glEnableVertexAttribArray(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    for (int i = 0; i < 3; ++i) {
        unsigned p = glCreateProgram();
        for (int j = 0; j < 2; ++j) {
            unsigned sh = glCreateShader(j ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
            glShaderSource(sh, 1, j ? &fragment[i] : &vs, NULL);
            glCompileShader(sh);
            glGetShaderiv(sh, GL_COMPILE_STATUS, &v);
            if (!v) {
                char log[192] = {0};
                glGetShaderInfoLog(sh,sizeof(log),NULL,log);
                cz_tty_printf(tty,"storage shader %d %s\n",j,log);
                return 7;
            }
            glAttachShader(p, sh);
        }
        glBindAttribLocation(p, 0, "pos");
        glLinkProgram(p);
        glGetProgramiv(p, GL_LINK_STATUS, &v);
        if (!v) return 8;
        glUseProgram(p);
        glUniform1i(glGetUniformLocation(p, "tex"),0);
        if (i == 2) {
            unsigned ids[2];
            glGenTextures(2,ids);
            glBindTexture(GL_TEXTURE_2D,ids[0]);
            const u8 rgba[] = {128, 64, 255, 96};
            glTexImage2D(GL_TEXTURE_2D,0,GL_SRGB8_ALPHA8,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,rgba);
            glDrawArrays(GL_TRIANGLES,0,3);
            glReadPixels(16,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
            if (glGetError() || pixel[0]<54 || pixel[0]>56 || pixel[1]<12 || pixel[1]>14 ||
                pixel[2]!=255 || pixel[3]!=96) {
                cz_tty_printf(tty,"sRGB RGBA %u/%u/%u/%u\n",pixel[0],pixel[1],pixel[2],pixel[3]);
                return 12;
            }
            glBindTexture(GL_TEXTURE_2D,ids[1]);
            glTexStorage2D(GL_TEXTURE_2D,2,GL_SRGB8,2,1);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,2,1,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
            if (glGetError()!=GL_INVALID_OPERATION) return 13;
            const u8 rgb[] = {0,64,255,255,64,0};
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,2,1,GL_RGB,GL_UNSIGNED_BYTE,rgb);
            glGenerateMipmap(GL_TEXTURE_2D);
            glSamplerParameteri(sampler,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
            glSamplerParameteri(sampler,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
            for (int level=0;level<2;level++) {
                glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_BASE_LEVEL,level);
                glDrawArrays(GL_TRIANGLES,0,3);
                glReadPixels(16,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
                if (glGetError() || pixel[0]<127 || pixel[0]>128 || pixel[1]!=13 ||
                    pixel[2]<127 || pixel[2]>128 || pixel[3]!=255) {
                    cz_tty_printf(tty,"sRGB level %d %u/%u/%u/%u\n",level,pixel[0],pixel[1],pixel[2],pixel[3]);
                    return 14+level;
                }
            }
            glDeleteTextures(2,ids);
            continue;
        }
        glDrawArrays(GL_TRIANGLES,0,3);
        glReadPixels(16,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
        if (pixel[1+i] != 255 || pixel[2-i] || glGetError()) {
            cz_tty_printf(tty,"volume %d rgb=%d/%d/%d\n",i,pixel[0],pixel[1],pixel[2]);
            return 9+i;
        }
    }
    glDeleteSamplers(1, &sampler);
    glGetIntegerv(GL_SAMPLER_BINDING, &v);
    return v || glIsSampler(sampler) ? 11 : 0;
}
