
static void direct_mixed(void)
{
    sl_stage_t s = {0};
    sl_native_t n = {.vary=5};
    const u8 from[] = {2,3,4,0,1};
    sl_prog_t *p = compile("precision mediump float;varying vec3 rgb;varying vec2 uv;"
                           "uniform float gain;uniform sampler2D atlas;uniform sampler2D other;"
                           "void main(){vec4 a=texture2D(atlas,uv);vec4 b=texture2D(other,uv);"
                           "gl_FragColor=vec4((a.rgb+b.rgb)*.125+.25,1.);}", &s);
    sl_native_image_t shapes[2] = {
        {.w=3,.h=2,.depth=1,.linear=1,.word_bytes=16,.fp=4,.components=4},
        {.w=2,.h=2,.depth=1,.word_bytes=16,.fp=4,.components=4}
    };
    assert(sl_native_direct(p,&s,from,&n,shapes));
    printf("Mixed HDR: %u words\n",n.fs.words);
    u32 data[40],fifo[SL_NATIVE_INPUTS],bus = 0x20001000;
    for (int i=0; i<40; ++i) {
        float value = i<24 ? (i/4%3)*2.f-1.f : (i%4 == 1 ? 3.f : -1.f);
        memcpy(data+i,&value,4);
    }
    for (unsigned i=0; i<n.fs.count; ++i) {
        unsigned c = n.fs.input[i]-SL_NATIVE_HDR;
        assert(c < 8);
        fifo[i] = bus + 4*(c/4*24 + c%4);
    }
    qsim_t q = {.gather=data,.gather_bus=bus,.gather_words=40,.unif=fifo};
    for (int i=0; i<16; ++i) {
        q.w[i] = 1.f;
        q.vary[0][i] = (i & 3) * .25f;
        q.vary[1][i] = (i / 4) - 1.f;
    }
    run(&q,&n);
    for (int i=0; i<16; ++i) {
        unsigned level[] = {0,16,64,112};
        unsigned v = level[i&3];
        assert((q.color[i] & 255u) == v);
        assert((q.color[i] >> 16 & 255u) == v);
        unsigned green[] = {127,143,191,239};
        assert((q.color[i] >> 8 & 255u) == green[i&3]);
    }
    sl_free(p);
}

static void direct_volume(void)
{
    sl_stage_t s = {0};
    sl_native_t n = {.vary=2};
    sl_prog_t *p = compile("#version 300 es\nprecision highp float;in vec2 uv;uniform highp sampler3D atlas;"
                           "uniform float layer;out vec4 color;void main(){color=texture(atlas,vec3(uv,uv.x));}", &s);
    const u8 from[] = {0,1};
    sl_native_image_t shape = {.w=2,.h=2,.depth=2,.linear=1,.word_bytes=4,.components=4};
    assert(sl_native_direct(p,&s,from,&n,&shape));
    printf("Trilinear RGBA8: %u words\n",n.fs.words);
    u32 data[8],fifo[SL_NATIVE_INPUTS],bus = 0x20002000;
    for (int i=0; i<8; ++i)
        data[i] = 0xff000000 | ((i & 1) ? 0xc8 : 0) | ((i & 2) ? 0xc800 : 0) | ((i & 4) ? 0xc80000 : 0);
    assert(n.fs.count == 8);
    for (unsigned i=0; i<n.fs.count; ++i) {
        assert(n.fs.input[i] == SL_NATIVE_HDR);
        fifo[i] = bus;
    }
    qsim_t q = {.gather=data,.gather_bus=bus,.gather_words=8,.unif=fifo};
    for (int i=0; i<16; ++i) {
        q.w[i] = 1.f;
        q.vary[0][i] = (i & 3) * .25f;
        q.vary[1][i] = (i / 4) * .25f;
    }
    run(&q,&n);
    for (int i=0; i<16; ++i) {
        unsigned levels[] = {0,0,100,200};
        assert((q.color[i] & 255u) == levels[i&3]);
        assert((q.color[i] >> 8 & 255u) == levels[i/4]);
        assert((q.color[i] >> 16 & 255u) == levels[i&3]);
    }
    sl_free(p);
}

static void direct_half_mip(void)
{
    sl_stage_t s = {0};
    sl_native_t n = {.vary=2};
    sl_prog_t *p = compile("#version 300 es\nprecision highp float;in vec2 uv;uniform sampler2D atlas;"
                           "uniform uint seed;out vec4 color;void main(){vec4 v=textureLod(atlas,uv,1.);"
                           "color=vec4(v.rgb*.25+.25,float(seed/3u));}", &s);
    const u8 from[] = {0,1};
    sl_native_image_t shape = {.w=2,.h=2,.depth=1,.word_bytes=8,.fp=2,.components=4};
    assert(!sl_native_fragment(p,&s,from,&n));
    assert(n.lod_mask == 1 && n.lod_selector[0] == 0 && n.lod_bits[0] == 0x3f800000u);
    assert(sl_native_direct(p,&s,from,&n,&shape));
    printf("Half-float mip and uint: %u words\n",n.fs.words);
    u32 data[8],fifo[SL_NATIVE_INPUTS],bus = 0x20002000;
    for (int i=0; i<4; ++i) {
        data[2*i] = i == 0 ? 0xbc004200u : i == 1 ? 0x4200bc00u : 0xbc00bc00u;
        data[2*i+1] = i == 2 ? 0x4200u : 0xbc00u;
    }
    for (unsigned i=0; i<n.fs.count; ++i) {
        if (n.fs.input[i] == 0) fifo[i] = 3;
        else {
            unsigned ch = n.fs.input[i] - SL_NATIVE_HDR;
            assert(ch < 2);
            fifo[i] = bus+4*ch;
        }
    }
    qsim_t q = {.gather=data,.gather_bus=bus,.gather_words=8,.unif=fifo};
    for (int i=0; i<16; ++i) {
        q.w[i] = 1.f;
        q.vary[0][i] = (i & 3) * .25f;
        q.vary[1][i] = (i / 4) * .25f;
    }
    run(&q,&n);
    for (int i=0; i<16; ++i) {
        unsigned idx = ((i&3) >= 2) + (i>=8)*2;
        assert(q.color[i] == (0xff000000u | (255u << (8*idx))));
    }
    sl_free(p);
}

static void direct_unaligned(void)
{
    sl_stage_t s = {0};
    sl_native_t n = {.vary=2};
    sl_prog_t *p = compile("precision highp float;varying vec2 uv;uniform sampler2D a;"
                           "void main(){gl_FragColor=texture2D(a,uv);}", &s);
    const u8 from[] = {0,1};
    const sl_native_image_t cases[] = {
        {.w=3,.h=1,.depth=1,.word_bytes=1,.components=1},
        {.w=3,.h=1,.depth=1,.word_bytes=2,.components=2},
        {.w=3,.h=1,.depth=1,.word_bytes=2,.components=3,.channels=SL_CHANNELS_565},
        {.w=3,.h=1,.depth=1,.word_bytes=2,.components=1,.fp=2},
        {.w=3,.h=1,.depth=1,.word_bytes=6,.components=3,.fp=2},
        {.w=3,.h=1,.depth=1,.word_bytes=1,.components=1,.channels=SL_CHANNELS_ALPHA}
    };
    for (unsigned k=0; k<sizeof cases/sizeof *cases; ++k) {
        const sl_native_image_t *shape = cases+k;
        u32 data[5] = {0}, fifo[SL_NATIVE_INPUTS], bus = 0x20002000;
        assert(sl_native_direct(p,&s,from,&n,shape));
        for (unsigned i=0; i<n.fs.count; ++i) {
            assert(n.fs.input[i] == SL_NATIVE_HDR);
            fifo[i] = bus;
        }
        for (int x=0; x<3; ++x) {
            u8 *dst = (u8 *)data + x*shape->word_bytes;
            if (shape->fp) {
                if (x < shape->components) dst[2*x+1] = 0x3c;
            } else if (k == 2) {
                u16 bits = x == 0 ? 0xf800 : x == 1 ? 0x07e0 : 0x001f;
                memcpy(dst,&bits,2);
            } else if (x < shape->components) dst[x] = 0xff;
        }
        qsim_t q = {.gather=data,.gather_bus=bus,.gather_words=(3*shape->word_bytes+3u)/4,.unif=fifo};
        for (int i=0; i<16; ++i) {
            q.w[i] = 1.f;
            q.vary[0][i] = (i%3 + .5f)/3.f;
            q.vary[1][i] = .5f;
        }
        run(&q,&n);
        for (int i=0; i<16; ++i) {
            int x = i%3;
            u32 expected = 0xff000000u | (x < shape->components ? 255u << (8*x) : 0);
            if (k == 5) expected = x ? 0 : 0xff000000u;
            assert(q.color[i] == expected);
        }
    }
    sl_free(p);
}

static void direct_fraction(void)
{
    sl_stage_t s = {0};
    sl_native_t n = {0};
    sl_prog_t *p = compile("#version 300 es\nprecision highp float;uniform highp sampler3D vol;"
        "uniform highp sampler2DArray layers;out vec4 color;void main(){"
        "float a=textureLod(vol,vec3(.5),1.).r;"
        "float b=texture(vol,vec3(gl_FragCoord.xy,.5)).r;"
        "vec2 c=textureLod(layers,vec3(.5,.5,1.),1.).rg;"
        "color=vec4((a+b)*.5,c,1.);}",&s);
    assert(!sl_native_fragment(p,&s,NULL,&n));
    assert(n.lod_mask == 3 && n.implicit_mask == 1 && n.gradient[0] == 9 && n.lod_selector[0] == 0);
    sl_native_image_t shapes[3] = {
        {.w=2,.h=2,.depth=2,.linear=1,.word_bytes=1,.components=1,.next_mip=3,.fraction=.5f,
         .wrap={SL_AXIS_REPEAT,SL_AXIS_REPEAT,SL_AXIS_REPEAT}},
        {.w=1,.h=1,.depth=2,.array=1,.word_bytes=4,.components=2,.fp=2},
        {.w=1,.h=1,.depth=1,.linear=1,.word_bytes=1,.components=1}
    };
    assert(sl_native_direct(p,&s,NULL,&n,shapes));
    printf("Fractional mip and RG16F array: %u words\n",n.fs.words);
    u32 data[] = {0x40404040,0x40404040,0x00003c00,0x3a003400,0xc0};
    u32 fifo[SL_NATIVE_INPUTS],bus = 0x20002000;
    for (unsigned i=0; i<n.fs.count; ++i) {
        if (n.fs.input[i] == SL_NATIVE_HEIGHT) {
            fifo[i] = 0x432a0000u; /* 170.f */
            continue;
        }
        unsigned j = n.fs.input[i]-SL_NATIVE_HDR;
        assert(j == 0 || j == 4 || j == 8);
        fifo[i] = bus + j*2;
    }
    qsim_t q = {.gather=data,.gather_bus=bus,.gather_words=5,.unif=fifo};
    run(&q,&n);
    for (int i=0; i<16; ++i) {
        assert((q.color[i]&255) == 128 && ((q.color[i]>>8)&255) == 64 && ((q.color[i]>>16)&255) == 191);
    }
    sl_free(p);
}

static void direct_xy(void)
{
    sl_stage_t s = {0};
    sl_native_t n = {0};
    sl_prog_t *p = compile("precision highp float;void main(){"
                           "gl_FragColor=vec4(gl_FragCoord.xy*.0625,0.,1.);}",&s);
    assert(sl_native_fragment(p,&s,NULL,&n));
    assert(n.fs.count == 1 && n.fs.input[0] == SL_NATIVE_HEIGHT);
    u32 height = 0x41800000u; /* 16.f */
    qsim_t q = {.unif=&height};
    for (int i=0; i<16; ++i) {
        q.x_pixel[i] = i;
        q.y_pixel[i] = i;
    }
    run(&q,&n);
    for (int i=0; i<16; ++i) {
        assert((q.color[i]&255) == (unsigned)((i+.5f)*255.f/16.f+.5f));
        assert(((q.color[i]>>8)&255) == (unsigned)((15.5f-i)*255.f/16.f+.5f));
    }
    sl_free(p);
}

static void direct_float_filter(void)
{
    sl_stage_t s = {0};
    sl_native_t n = {0};
    sl_prog_t *p = compile("precision highp float;uniform sampler2D field;"
        "void main(){gl_FragColor=texture2D(field,vec2(.5))*vec4(-.25,.25,256.,1.);}",&s);
    assert(sl_native_fragment(p,&s,NULL,&n));
    assert(n.implicit_mask == 1 && n.gradient[0] == 0);
    u32 full[] = {0xbf800000,0x40000000,0,0x3f800000,0xc0400000,0x40800000,0x3b000000,0x3f800000};
    u32 half[] = {0x4000bc00,0x3c000000,0x4400c200,0x3c001800};
    for (unsigned fp=2; fp<=4; fp+=2) {
        sl_native_image_t shape = {.w=2,.h=1,.depth=1,.linear=1,.fp=fp,.word_bytes=4*fp,.components=4,
                                   .wrap={SL_AXIS_REPEAT,SL_AXIS_REPEAT,SL_AXIS_REPEAT}};
        assert(sl_native_direct(p,&s,NULL,&n,&shape));
        printf("RGBA%uF bilinear: %u words\n",8*fp,n.fs.words);
        u32 fifo[SL_NATIVE_INPUTS],bus = 0x20004000;
        for (unsigned i=0; i<n.fs.count; ++i) {
            unsigned j = n.fs.input[i]-SL_NATIVE_HDR;
            assert(j < fp);
            fifo[i] = bus + j*4;
        }
        qsim_t q = {.gather=fp==2 ? half : full,.gather_bus=bus,.gather_words=2*fp,.unif=fifo};
        run(&q,&n);
        for (int i=0; i<16; ++i)
            assert(q.color[i] == 0xff40bf7fu || q.color[i] == 0xff40bf80u);
    }
    sl_free(p);
}

static void hdr_sample(void)
{
    direct_float_filter();
    direct_xy();
    direct_fraction();
    direct_unaligned();
    direct_half_mip();
    direct_mixed();
    direct_volume();
    sl_stage_t s = {0};
    sl_native_t n = {.vary=2};
    sl_prog_t *p = compile("precision highp float;varying vec2 uv;uniform sampler2D atlas;"
                           "void main(){vec4 c=texture2D(atlas,uv);gl_FragColor=vec4(c.rgb*.25+.25,1.);}", &s);
    const u8 from[] = {0,1};
    sl_native_image_t im = {.w=2,.h=2,.depth=1,.word_bytes=16,.fp=4,.components=4};
    assert(sl_native_direct(p,&s,from,&n,&im));
    u32 data[16], fifo[4], bus = 0x20001000;
    assert(n.fs.count >= 3 && n.fs.count <= 4);
    for (unsigned i=0; i<n.fs.count; ++i) {
        unsigned c = n.fs.input[i] - SL_NATIVE_HDR;
        assert(c < 4);
        fifo[i] = bus + 4*c;
    }
    for (int i=0; i<16; ++i) {
        float v = i/4 == i%4 ? 3.f : -1.f;
        memcpy(data+i,&v,4);
    }
    qsim_t q = {.gather=data,.gather_bus=bus,.gather_words=16,.unif=fifo};
    for (int i=0; i<16; ++i) {
        q.vary[0][i] = ((i&3)-1)*.75f;
        q.vary[1][i] = ((i>>2)-1)*.75f;
    }
    run(&q,&n);
    for (int i=0; i<16; ++i) {
        unsigned idx = ((i&3) >= 2) + (i>=8)*2;
        assert(q.color[i] == (0xff000000u | (255u << (8*idx))));
    }
    sl_free(p);
}
