/* C30/C32: exercise reflection, uploads and the fragment result together. */
static int probe_c30(cz_tty_t *tty)
{
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec2 pos;void main(){gl_Position=vec4(pos,0.,1.);}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision highp float;struct L{vec3 color;float power;};"
        "uniform L lights[2];uniform bvec3 enabled;"
        "layout(std140) uniform Scene{float exposure;L src[2];} scene;"
        "void main(){vec3 x=lights[1].color*scene.src[1].power;"
        "bvec3 low=lessThanEqual(x,vec3(.5));"
        "vec3 rgb=mix(vec3(0.),vec3(1.),vec3(low));"
        "gl_FragColor=vec4(mix(vec3(0.),rgb,enabled),1.);}");
    if (!vs || !fs) return 1;
    unsigned p=glCreateProgram();
    glAttachShader(p,vs);
    glAttachShader(p,fs);
    glBindAttribLocation(p,0,"pos");
    glLinkProgram(p);
    int ok=0;
    glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if (!ok) return 2;
    glUseProgram(p);
    int color=glGetUniformLocation(p,"lights[1].color");
    int enabled=glGetUniformLocation(p,"enabled");
    if (color<0 || enabled<0 || glGetUniformLocation(p,"lights[2].color")!=-1 ||
        glGetUniformLocation(p,"lights[0].color")==color) return 3;
    glUniform3f(color,.25f,.5f,1.f);
    glUniform3i(enabled,0,1,1);
    int mask[3]={0};
    glGetUniformiv(p,enabled,mask);
    if (mask[0] || mask[1]!=1 || mask[2]!=1) return 4;
    const char *names[]={"Scene.src[1].power"};
    unsigned member, block=glGetUniformBlockIndex(p,"Scene");
    glGetUniformIndices(p,1,names,&member);
    if (block==GL_INVALID_INDEX || member==GL_INVALID_INDEX) return 5;
    int offset=-1;
    glGetActiveUniformsiv(p,1,&member,GL_UNIFORM_OFFSET,&offset);
    if (offset!=44) return 6;
    const float data[12]={[11]=1.f};
    unsigned buffers[2];
    glGenBuffers(2,buffers);
    glBindBuffer(GL_UNIFORM_BUFFER,buffers[0]);
    glBufferData(GL_UNIFORM_BUFFER,sizeof data,data,GL_STATIC_DRAW);
    glUniformBlockBinding(p,block,1);
    glBindBufferBase(GL_UNIFORM_BUFFER,1,buffers[0]);
    const float pos[]={-1,-1,1,-1,0,1};
    glBindBuffer(GL_ARRAY_BUFFER,buffers[1]);
    glBufferData(GL_ARRAY_BUFFER,sizeof pos,pos,GL_STATIC_DRAW);
    glVertexAttribPointer(0,2,GL_FLOAT,false,0,NULL);
    glEnableVertexAttribArray(0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES,0,3);
    u8 pixel[4]={0};
    glReadPixels(32,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    return pixel[0]==0 && pixel[1]>=248 && pixel[2]==0 ? 0 : 7;
}
