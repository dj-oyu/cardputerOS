static int probe_derivatives(cz_tty_t *tty)
{
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec2 p; varying vec2 uv;void main(){uv=p*.5+.5;gl_Position=vec4(p,0.,1.);}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "#extension GL_OES_standard_derivatives : enable\n"
        "precision mediump float; varying vec2 uv;"
        "void main(){vec2 dx=dFdx(uv); vec2 dy=dFdy(uv);"
        "gl_FragColor=vec4(dx.x*32.,dy.y*16.,fwidth(uv.x-uv.y)*24.,1.);}");
    if (!vs || !fs) return 1;
    unsigned p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    glUseProgram(p);
    const float xy[] = {-1,-1, 1,-1, -1,1};
    glVertexAttribPointer(0,2,GL_FLOAT,false,0,xy);
    glEnableVertexAttribArray(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDrawArrays(GL_TRIANGLES,0,3);
    u8 rgba[16] = {0};
    glReadPixels(12,12,2,2,GL_RGBA,GL_UNSIGNED_BYTE,rgba);
    for (int i = 0; i < 16; i += 4)
        if (rgba[i] < 120 || rgba[i] > 136 || rgba[i+1] < 58 || rgba[i+1] > 70 ||
            rgba[i+2] < 184 || rgba[i+2] > 200) {
            cz_tty_printf(tty,"derivative %d rgb=%u/%u/%u\n",i/4,rgba[i],rgba[i+1],rgba[i+2]);
            return 2;
        }
    return 0;
}
