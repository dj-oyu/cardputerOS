// What a target must do on the real V3D, one check a frame; the CPU of QEMU
// passes the same.  tests/device/target.czb runs it.
enum { W = 320, H = 192 };
static const char *place = R"(
void main() {       // each pixel says where it is
    vec2 p = floor(gl_FragCoord.xy);
    gl_FragColor = vec4(mod(p.x, 256.), p.y, floor(p.x / 256.) * 40. + 7., 255. - p.y) / 255.;
}
)";
static const char *copy = R"(
uniform sampler2D from;
void main() { gl_FragColor = texelFetch(from, ivec2(gl_FragCoord.xy), 0); }
)";
static const char *corners = R"(
void main() {
    bool right = gl_FragCoord.x > iResolution.x * .5, low = gl_FragCoord.y > iResolution.y * .5;
    gl_FragColor = vec4(right ? 200. : 20., low ? 180. : 40., right && low ? 255. : 0., 128.) / 255.;
}
)";
static const char *spread = R"(
uniform vec4 at;    // scale, offset
uniform sampler2D from;
void main() { gl_FragColor = texture(from, gl_FragCoord.xy / iResolution.xy * at.xy + at.zw); }
)";
static const char *four = R"(
uniform sampler2D a, b, c, d;
void main() {
    vec2 uv = gl_FragCoord.xy / iResolution.xy;
    gl_FragColor = vec4(texture(a, uv).r, texture(b, uv).g, texture(c, uv).b, texture(d, uv).a);
}
)";
static const char *count_up = R"(
uniform sampler2D from;
void main() { gl_FragColor = texelFetch(from, ivec2(gl_FragCoord.xy), 0) + vec4(1., 2., 3., 0.) / 255.; }
)";
int s_place, s_copy, s_corners, s_spread, s_four, s_up, big[2], wide, tall, small, mid[2], failed, checked;

void ok(int good, const char *what) { checked++; if (!good) { failed++; printf("FAIL %s\n", what); } }
int near(unsigned a, unsigned b, int by)
{
    for (int k = 0; k < 32; k += 8) if (abs((int)(a >> k & 255) - (int)(b >> k & 255)) > by) return 0;
    return 1;
}
unsigned expect(int x, int y) { return (x & 255) | y << 8 | ((x >> 8) * 40 + 7) << 16 | (unsigned)(255 - y) << 24; }
void places(int t, int w, int h, const char *what)
{
    int off = 0, bad = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        unsigned p = tglTargetPixel(t, x, y), e = expect(x, y);
        if (p != e) { if (!off++) printf("%s: (%d, %d) is %x, not %x\n", what, x, y, p, e); bad += !near(p, e, 1); }
    }
    printf("%s %d x %d: %d pixels differ, %d by more than 1/255\n", what, w, h, off, bad);
    ok(!bad, what);
}
void setup(void)
{
    s_place = tglFragmentShader(place); s_copy = tglFragmentShader(copy); s_corners = tglFragmentShader(corners);
    s_spread = tglFragmentShader(spread); s_four = tglFragmentShader(four); s_up = tglFragmentShader(count_up);
    big[0] = tglTarget(W, H); big[1] = tglTarget(W, H);
    wide = tglTarget(96, 32); tall = tglTarget(32, 192); small = tglTarget(32, 32);
    mid[0] = tglTarget(64, 64); mid[1] = tglTarget(64, 64);
}
void draw(float t)
{
    float all[4] = { 1, 1, 0, 0 }, out[4] = { 6, 6, -2.5f, -2.5f };
    int n = tglFrame();
    if (n == 0) {
        for (int y = 0; y < 32; y++) for (int x = 0; x < 96; x++) if (tglTargetPixel(wide, x, y)) { ok(0, "a new target is empty"); return; }
        ok(1, "");
        tglPass(big[0], s_place, 0, 0); places(big[0], W, H, "place");
        tglPass(wide, s_place, 0, 0); places(wide, 96, 32, "wide");
        tglPass(tall, s_place, 0, 0); places(tall, 32, 192, "tall");
    } else if (n == 1) {
        tglTexture(0, big[0], GL_NEAREST); tglPass(big[1], s_copy, 0, 0); places(big[1], W, H, "copy");
        tglPass(mid[0], s_place, 0, 0);
        for (int i = 0; i < 65; i++) { tglTexture(0, mid[i & 1], GL_NEAREST); tglPass(mid[!(i & 1)], s_copy, 0, 0); }
        places(mid[1], 64, 64, "65 copies");
        tglTexture(0, big[1], GL_NEAREST);
        tglPass(tall, s_copy, 0, 0); places(tall, 32, 192, "big to tall");
    } else if (n == 2) {
        tglPass(small, s_corners, 0, 0);
        unsigned c[4] = { 0x80002814, 0x800028c8, 0x8000b414, 0x80ffb4c8 };
        tglTexture(0, small, GL_NEAREST);
        tglPass(wide, s_spread, all, 4);
        for (int k = 0; k < 4; k++) {
            unsigned p = tglTargetPixel(wide, k & 1 ? 95 : 0, k & 2 ? 31 : 0), q = tglTargetPixel(wide, k & 1 ? 50 : 45, k & 2 ? 17 : 14);
            if (!near(p, c[k], 1) || !near(q, c[k], 1)) printf("corner %d: %x, %x, not %x\n", k, p, q, c[k]);
            ok(near(p, c[k], 1) && near(q, c[k], 1), "corners");
        }
        tglPass(wide, s_spread, out, 4);
        for (int k = 0; k < 4; k++) ok(near(tglTargetPixel(wide, k & 1 ? 95 : 0, k & 2 ? 31 : 0), c[k], 1), "outside is the edge");
        tglTexture(0, small, GL_LINEAR);
        tglPass(big[0], s_spread, all, 4);
        unsigned p = tglTargetPixel(big[0], 159, 95), q = tglTargetPixel(big[0], 4, 4);
        printf("between the corners, linear: %x, in one: %x\n", p, q);
        ok(near(p, 0x802f6265, 12) && near(q, c[0], 1), "linear");
    } else if (n == 3) {
        float shift[4] = { 1, 1, 0, 0 };
        tglTexture(0, wide, GL_NEAREST); tglTexture(1, tall, GL_NEAREST); tglTexture(2, small, GL_NEAREST); tglTexture(3, small, GL_NEAREST);
        tglPass(mid[0], s_four, 0, 0);
        unsigned p = tglTargetPixel(mid[0], 0, 0), q = tglTargetPixel(mid[0], 63, 63);
        unsigned ep = (tglTargetPixel(wide, 0, 0) & 255) | (tglTargetPixel(tall, 0, 1) & 0xff00) | (tglTargetPixel(small, 0, 0) & 0xffff0000);
        unsigned eq = (tglTargetPixel(wide, 95, 31) & 255) | (tglTargetPixel(tall, 31, 190) & 0xff00) | (tglTargetPixel(small, 31, 31) & 0xffff0000);
        if (!near(p, ep, 2) || !near(q, eq, 2)) printf("four: %x %x, not %x %x\n", p, q, ep, eq);
        ok(near(p, ep, 2) && near(q, eq, 2), "four textures");
    } else if (n == 4) {        // each pass must see the whole picture of the one before
        tglPass(mid[0], s_corners, 0, 0);
        for (int i = 0; i < 60; i++) { tglTexture(0, mid[i & 1], GL_NEAREST); tglPass(mid[!(i & 1)], s_up, 0, 0); }
        int bad = 0;
        for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
            int r = (x < 32 ? 20 : 200) + 60, g = (y < 32 ? 40 : 180) + 120, b = (x < 32 || y < 32 ? 0 : 255) + 180;
            unsigned e = (r > 255 ? 255 : r) | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b) << 16 | 0x80000000u, p = tglTargetPixel(mid[0], x, y);
            if (p != e && !bad++) printf("count: (%d, %d) is %x, not %x\n", x, y, p, e);
        }
        printf("60 counting passes: %d pixels are wrong\n", bad);
        ok(!bad, "counting");
        printf("targets: %d checks, %d failures\n", checked, failed);
    }
    tglTexture(0, big[1], GL_NEAREST);
    tglShader(s_spread, all, 4);
}
