// A drop of ink on wet paper: what one pass of a shader draws is what the next
// one reads.  Two targets of 64x64 take turns; each pixel holds, as bytes,
//   r water   g black ink afloat   b blue ink afloat   a black ink that stays
// Nothing flows over the edges.  After 1, 8 and 64 steps the sketch reads the
// target back, once, and prints how far it is from the same steps in C.
//   Enter: another drop
enum { N = 64, STEPS = 64 };
#define STEP (1.f / 30)                 // one step of the ink, however fast the screen is

static const char *drop = R"(
void main() {
    float d = length(gl_FragCoord.xy - iResolution.xy * .5);
    float in_it = clamp((9. - d) / 4., 0., 1.);
    gl_FragColor = vec4(clamp((22. - d) / 8., 0., 1.), in_it * .9, in_it * .6, 0.);
}
)";
static const char *step_glsl = R"(
uniform sampler2D paper;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 c = texelFetch(paper, p, 0), sum = vec4(0.);
    for (int i = 0; i < 4; i++) {               // a neighbour outside is the pixel itself: nothing flows
        vec4 n = texelFetch(paper, p + ivec2(i == 0 ? 1 : i == 1 ? -1 : 0, i == 2 ? 1 : i == 3 ? -1 : 0), 0);
        float wet = min(c.r, n.r);              // ink moves only where both are wet
        sum += (n - c) * vec4(.12, .10 * wet, .20 * wet, 0.);
    }
    c += sum;
    float stays = c.g * .02;                    // the paper takes some of the black
    gl_FragColor = vec4(c.r, c.g - stays, c.b, c.a + stays);
}
)";
static const char *show = R"(
uniform sampler2D paper;
void mainImage(out vec4 color, in vec2 at) {
    vec2 uv = (at - vec2(iResolution.x - iResolution.y, 0.) * .5) / iResolution.y;
    vec3 col = vec3(.93, .90, .83);
    if (uv.x > 0. && uv.x < 1.) {
        vec4 c = texture(paper, vec2(uv.x, 1. - uv.y));     // row 0 of a target is on top here: the one turn
        col *= 1. - .06 * c.r;
        col *= 1. - vec3(.85, .82, .75) * min(c.g + c.a, 1.);
        col *= 1. - vec3(.75, .45, .10) * c.b;
    }
    color = vec4(col, 1.);
}
)";
int first, next, last, target[2], now, steps;
float due;
float have[N][N][4], then[N][N][4];     // the same in C: bytes as the V3D keeps them

float unit(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
float byte_of(float x) { return floorf(unit(x) * 255 + .5f) / 255; }

void start(void)
{
    tglPass(target[0], first, 0, 0);
    now = steps = 0;
    due = 0;
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
        float dx = x + .5f - N / 2, dy = y + .5f - N / 2, d = sqrtf(dx * dx + dy * dy), in = unit((9 - d) / 4);
        have[y][x][0] = byte_of((22 - d) / 8);
        have[y][x][1] = byte_of(in * .9f);
        have[y][x][2] = byte_of(in * .6f);
        have[y][x][3] = 0;
    }
}

void setup(void)
{
    first = tglFragmentShader(drop);
    next = tglFragmentShader(step_glsl);
    last = tglFragmentShader(show);
    for (int i = 0; i < 2; i++) target[i] = tglTarget(N, N);
    start();
}

void step_in_c(void)
{
    static const float part[4] = { .12f, .10f, .20f, 0 };
    static const int dx[4] = { 1, -1, 0, 0 }, dy[4] = { 0, 0, 1, -1 };
    memcpy(then, have, sizeof(have));
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
        float *c = then[y][x], sum[4] = { 0, 0, 0, 0 };
        for (int i = 0; i < 4; i++) {
            int nx = x + dx[i], ny = y + dy[i];
            if (nx < 0 || ny < 0 || nx >= N || ny >= N) continue;
            float *n = then[ny][nx], wet = fminf(c[0], n[0]);
            sum[0] += (n[0] - c[0]) * part[0];
            sum[1] += (n[1] - c[1]) * (part[1] * wet);
            sum[2] += (n[2] - c[2]) * (part[2] * wet);
        }
        float g = c[1] + sum[1], stays = g * .02f;
        have[y][x][0] = byte_of(c[0] + sum[0]);
        have[y][x][1] = byte_of(g - stays);
        have[y][x][2] = byte_of(c[2] + sum[2]);
        have[y][x][3] = byte_of(c[3] + stays);
    }
}

void compare(void)
{
    static const char *name[4] = { "water", "black", "blue", "fixed" };
    int worst[4] = { 0 }, off[4] = { 0 };
    int mine[4] = { 0 }, his[4] = { 0 };
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
        unsigned p = tglTargetPixel(target[now], x, y);
        for (int k = 0; k < 4; k++) {
            int a = p >> (8 * k) & 255, b = (int)(have[y][x][k] * 255 + .5f), d = abs(a - b);
            mine[k] += a;
            his[k] += b;
            if (d) off[k]++;
            if (d > worst[k]) worst[k] = d;
        }
    }
    for (int k = 0; k < 4; k++) printf("step %d %s: sum %d, in C %d, %d pixels differ, by %d/255 at most\n", steps, name[k], mine[k], his[k], off[k], worst[k]);
}

void draw(float t)
{
    if (tglKey(KEY_ENTER)) start();
    due = fminf(due + tglDelta(), 4 * STEP);    // a slow frame does not run away
    while (due >= STEP * .999f) {
        due -= STEP;
        tglTexture(0, target[now], GL_NEAREST);
        tglPass(target[!now], next, 0, 0);
        now = !now;
        if (steps >= STEPS) continue;
        steps++;
        step_in_c();
        if (steps == 1 || steps == 8 || steps == STEPS) compare();
    }
    tglTexture(0, target[now], GL_LINEAR);
    tglShader(last, 0, 0);
}
