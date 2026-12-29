/* Pixi-style sampler array. Units in reverse order distinguish the array
 * element, its static slot and the texture unit assigned at draw time. */
static int probe_samplers(cz_tty_t *tty)
{
    const char *src[] = {
        "attribute vec2 pos;void main(){gl_Position=vec4(pos,0.,1.);}",
        "precision mediump float;uniform sampler2D images[3];"
        "void main(){vec4 c=texture2D(images[2],vec2(.5));"
        "for(int i=0;i<3;++i){c+=texture2D(images[i],vec2(.5));}"
        "gl_FragColor=c*.25;}"
    };
    unsigned p = glCreateProgram();
    int ok = 0;
    for (int i = 0; i < 2; ++i) {
        unsigned sh = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(sh,1,&src[i],NULL);
        glCompileShader(sh);
        glGetShaderiv(sh,GL_COMPILE_STATUS,&ok);
        if (!ok) {
            char log[192] = {0};
            glGetShaderInfoLog(sh,sizeof(log),NULL,log);
            cz_tty_printf(tty,"sampler array shader %d %s\n",i,log);
            return 1+i;
        }
        glAttachShader(p,sh);
        glDeleteShader(sh);
    }
    glBindAttribLocation(p,0,"pos");
    glLinkProgram(p);
    glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if (!ok) return 3;
    glUseProgram(p);
    int loc = glGetUniformLocation(p,"images");
    if (loc < 0 || glGetUniformLocation(p,"images[0]") != loc ||
        glGetUniformLocation(p,"images[2]") != loc+2 ||
        glGetUniformLocation(p,"images[3]") != -1) return 4;
    char name[32] = {0};
    unsigned type = 0;
    int count = 0;
    glGetActiveUniform(p,0,sizeof(name),NULL,&count,&type,name);
    if (type != GL_SAMPLER_2D || count != 3 || strcmp(name,"images[0]")) return 5;
    glUniform1iv(loc,3,(int[]){2,1,0});
    glUniform1iv(loc+1,2,(int[]){0,8});
    if (glGetError() != GL_INVALID_VALUE) return 6;
    const u8 rgb[3][4] = {{255,0,0,255},{0,255,0,255},{0,0,255,255}};
    unsigned textures[3] = {0};
    glGenTextures(3,textures);
    for (int i = 0; i < 3; ++i) {
        int unit = -1;
        glGetUniformiv(p,loc+i,&unit);
        if (unit != 2-i) return 7;
        glActiveTexture(GL_TEXTURE0+i);
        glBindTexture(GL_TEXTURE_2D,textures[i]);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,rgb[i]);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    }
    const float pos[] = {-1,-1,1,-1,-1,1};
    glVertexAttribPointer(0,2,GL_FLOAT,false,0,pos);
    glEnableVertexAttribArray(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    for (int i = 0; i < 2; ++i) {
        if (i) glUniform1iv(loc+1,2,(int[]){0,1});
        glDrawArrays(GL_TRIANGLES,0,3);
        u8 pixel[4] = {0};
        glReadPixels(16,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
        if (pixel[i] < 120 || pixel[i] > 136 || pixel[1-i] < 56 ||
            pixel[1-i] > 72 || pixel[2] < 56 || pixel[2] > 72) {
            cz_tty_printf(tty,"sampler draw %d rgb=%d/%d/%d\n",i,pixel[0],pixel[1],pixel[2]);
            return 8+i;
        }
    }
    return 0;
}
