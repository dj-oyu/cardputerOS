/* Draw the animated face and wire geometry in one depth-tested GL pass.
 * Pixel coordinates stay available to the silhouette and light simulations. */
typedef struct { avatar_cat_point pos, rgb; } cat_vertex;
_Static_assert(sizeof(cat_vertex) == 24, "interleaved cat vertex");
static unsigned cat_capacity;
#ifdef CZ_AVATAR_CAT_GL
static bool cat_use_gl = true;
#else
static bool cat_use_gl;
#endif

static bool cat_program(void)
{
    static const char *src[] = {
        "attribute vec3 p;attribute vec3 color;uniform vec2 scale;varying vec3 rgb;"
        "void main(){gl_Position=vec4(p.x*scale.x-1.,1.-p.y*scale.y,-0.125*p.z,1.);rgb=color;}",
        "precision mediump float;varying vec3 rgb;void main(){gl_FragColor=vec4(rgb,1.);}"
    };
    avatar_cat.gl=cz_gl_create(AVATAR_CAT_W,AVATAR_CAT_H);
    if(!avatar_cat.gl)return false;
    unsigned program=glCreateProgram();
    for(int i=0;i<2;i++){
        unsigned s=glCreateShader(i?GL_FRAGMENT_SHADER:GL_VERTEX_SHADER);
        glShaderSource(s,1,&src[i],NULL);
        glCompileShader(s);
        glAttachShader(program,s);
        glDeleteShader(s);
    }
    glBindAttribLocation(program,0,"p");
    glBindAttribLocation(program,1,"color");
    glLinkProgram(program);
    int linked=0;
    glGetProgramiv(program,GL_LINK_STATUS,&linked);
    if(!linked)return false;
    glUseProgram(program);
    glUniform2f(glGetUniformLocation(program,"scale"),2.f/AVATAR_CAT_W,2.f/AVATAR_CAT_H);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glClearColor(0,0,0,1);
    unsigned vbo;
    glGenBuffers(1,&vbo);
    glBindBuffer(GL_ARRAY_BUFFER,vbo);
    for(int i=0;i<2;++i){
        glVertexAttribPointer(i,3,GL_FLOAT,false,sizeof(cat_vertex),(void *)(i*sizeof(avatar_cat_point)));
        glEnableVertexAttribArray(i);
    }
    cat_capacity=0;
    return glGetError()==0;
}

static cat_vertex *cat_map(unsigned n)
{
    if(!avatar_cat.gl && !cat_program()){
        cz_gl_destroy(avatar_cat.gl);
        avatar_cat.gl=NULL;
        return NULL;
    }
    cz_gl_begin_frame(avatar_cat.gl);
    if(n>cat_capacity){
        glBufferData(GL_ARRAY_BUFFER,n*sizeof(cat_vertex),NULL,GL_STREAM_DRAW);
        if(glGetError())return NULL;
        cat_capacity=n;
    }
    return glMapBufferRange(GL_ARRAY_BUFFER,0,n*sizeof(cat_vertex),GL_MAP_WRITE_BIT);
}

static bool cat_present(u16 *pixels,unsigned n)
{
    if(!glUnmapBuffer(GL_ARRAY_BUFFER))return false;
    glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES,0,n);
    const GLenum transient=GL_DEPTH;
    glInvalidateFramebuffer(GL_FRAMEBUFFER,1,&transient);
    int rc=cz_gl_end_frame(avatar_cat.gl,pixels);
    return rc==(int)(n/3) && glGetError()==0;
}
