// What a frame with passes costs: tests/device/passbench.czb runs it, and
// tests/device/passbench.py makes the table.  The sketch measures itself with
// clock() and needs nothing of the kernel but tglPass(): the same file runs on
// a kernel before and after a change.
//
// 11 phases, one after the other.  Every frame of a phase does the same; its
// first frame is left out (programs are compiled, checked and copied there),
// and the line of a phase is printed in its last frame, so `tgl run --frames`
// with the phase's last frame also gives that phase's bin_us and render_us.
//   frame   draw() to draw(): everything of a frame under `tgl run`
//   pass    one tglPass(), the wait for the V3D included
//   rest    frame - passes: the picture of the screen and the frame's own work
enum { N = 64, W = 320, H = 192, PHASES = 11 };

static const char *flat = R"(
void main() { gl_FragColor = vec4(gl_FragCoord.xy / iResolution.xy, .5, 1.); }
)";
static const char *copy = R"(
uniform sampler2D from;
void main() { gl_FragColor = texelFetch(from, ivec2(gl_FragCoord.xy), 0); }
)";
static const char *other = R"(
uniform sampler2D from;
void main() { gl_FragColor = texelFetch(from, ivec2(gl_FragCoord.xy), 0) + vec4(1., 0., 0., 0.) / 255.; }
)";
// the three of examples/tinygl/ink.c
static const char *drop = R"(
void main() {
    float d = length(gl_FragCoord.xy - iResolution.xy * .5);
    float in_it = clamp((9. - d) / 4., 0., 1.);
    gl_FragColor = vec4(clamp((22. - d) / 8., 0., 1.), in_it * .9, in_it * .6, 0.);
}
)";
static const char *step = R"(
uniform sampler2D paper;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 c = texelFetch(paper, p, 0), sum = vec4(0.);
    for (int i = 0; i < 4; i++) {
        vec4 n = texelFetch(paper, p + ivec2(i == 0 ? 1 : i == 1 ? -1 : 0, i == 2 ? 1 : i == 3 ? -1 : 0), 0);
        float wet = min(c.r, n.r);
        sum += (n - c) * vec4(.12, .10 * wet, .20 * wet, 0.);
    }
    c += sum;
    float stays = c.g * .02;
    gl_FragColor = vec4(c.r, c.g - stays, c.b, c.a + stays);
}
)";
static const char *show = R"(
uniform sampler2D paper;
void mainImage(out vec4 color, in vec2 at) {
    vec2 uv = (at - vec2(iResolution.x - iResolution.y, 0.) * .5) / iResolution.y;
    vec3 col = vec3(.93, .90, .83);
    if (uv.x > 0. && uv.x < 1.) {
        vec4 c = texture(paper, vec2(uv.x, 1. - uv.y));
        col *= 1. - .06 * c.r;
        col *= 1. - vec3(.85, .82, .75) * min(c.g + c.a, 1.);
        col *= 1. - vec3(.75, .45, .10) * c.b;
    }
    color = vec4(col, 1.);
}
)";

int s_flat, s_copy, s_other, s_drop, s_step, s_show, small[2], big[2], now[2];
int phase, at, last_start, sum_frame, sum_pass, counted;

void setup(void)
{
    s_flat = tglFragmentShader(flat);
    s_copy = tglFragmentShader(copy);
    s_other = tglFragmentShader(other);
    s_drop = tglFragmentShader(drop);
    s_step = tglFragmentShader(step);
    s_show = tglFragmentShader(show);
    for (int i = 0; i < 2; i++) { small[i] = tglTarget(N, N); big[i] = tglTarget(W, H); }
    tglPass(small[0], s_drop, 0, 0);
    tglPass(big[0], s_drop, 0, 0);
}

void draw(float t)
{
    static const char *name[PHASES] = {
        "screen, no texture (the old way)", "screen from a 64x64 target",
        "4 copies 64x64, the screen with the same program", "4 copies 64x64, one program", "4 copies 64x64, two programs in turn",
        "1 step 64x64", "4 steps 64x64", "16 steps 64x64", "1 step 320x192", "4 steps 320x192", "16 steps 320x192",
    };
    // tests/device/passbench.czb has the sums of these
    static const int frames[PHASES] = { 100, 100, 100, 100, 100, 100, 100, 100, 100, 40, 20 };
    static const int passes[PHASES] = { 0, 0, 4, 4, 4, 1, 4, 16, 1, 4, 16 };
    const int start = clock(), n = frames[phase], many = passes[phase], large = phase >= 8;
    if (at >= 2) { sum_frame += start - last_start; counted++; }        // the frame before this one
    if (at == n - 1 && counted) {
        int frame = sum_frame / counted, all = sum_pass / counted;
        printf("bench %d: frame %d us, %d passes of %d us, rest %d us; %s\n", phase, frame, many, many ? all / many : 0, frame - all, name[phase]);
    }
    last_start = start;
    const int *target = large ? big : small;
    const int begun = clock();
    for (int i = 0; i < many; i++) {
        tglTexture(0, target[now[large]], GL_NEAREST);
        tglPass(target[!now[large]], phase >= 5 ? s_step : phase == 4 && (i & 1) ? s_other : s_copy, 0, 0);
        now[large] = !now[large];
    }
    if (at >= 1 && at < n - 1) sum_pass += clock() - begun;
    tglTexture(0, target[now[large]], GL_LINEAR);
    tglShader(phase == 0 ? s_flat : phase == 2 ? s_copy : s_show, 0, 0);
    if (++at == n && phase < PHASES - 1) { phase++; at = sum_frame = sum_pass = counted = 0; }
}
