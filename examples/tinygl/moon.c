// The moon left out of an ink wash, and its picture on the water.  Everything
// comes from numbers: the size of the region, the seconds since the round
// began, the round's number, a seed of two 16-bit halves, the moon's centre and
// radius, how much black and white are exchanged, and how thick the fog is.
// Lengths are pixels from the top left, x to the right and y down.
static const char *glsl = R"(
uniform vec2 size;              // of the region, pixels
uniform float time, round_no;   // seconds in this round; 0, 1, 2 ...
uniform vec2 seed;              // high and low 16 bits, 0 .. 65535
uniform vec3 moon;              // centre x, y, radius
uniform float inverted, fog;    // 0 .. 1

float hash(vec2 p) {
    vec3 q = fract(vec3(p.x, p.y, p.x) * .1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}
float noise(vec2 p) {
    vec2 i = floor(p), f = p - i;
    f = f * f * (3. - 2. * f);
    return mix(mix(hash(i), hash(i + vec2(1., 0.)), f.x), mix(hash(i + vec2(0., 1.)), hash(i + vec2(1., 1.)), f.x), f.y);
}
// The light of sky and moon at a place; 1: bare paper.
float sky(vec2 p, vec2 off) {
    vec2 d = p - moon.xy;
    float r = length(d), grain = noise(p * .11 + off);
    float edge = r - moon.z + (grain - .5) * 5.;                    // the wash stops roughly
    float wash = .30 + .45 * smoothstep(0., moon.z * 2.2, edge) + (noise(p * .025 + off.yx) - .5) * .35;
    float spots = .10 * smoothstep(.45, .75, noise(d * .09 + off));
    return mix(.97 - spots, clamp(wash, .12, .9), smoothstep(-1.2, 1.2, edge));
}
void mainImage(out vec4 color, in vec2 at) {
    vec2 p = vec2(at.x, iResolution.y - at.y);                      // from the top left: the only turn
    vec2 off = floor(seed / 256.) + mod(seed, 256.) * .37 + round_no * 17.;
    float shore = size.y * .68, light;
    if (p.y < shore) light = sky(p, off);
    else {
        float deep = (p.y - shore) / (size.y - shore);
        float wave = sin(p.y * .9 - time * 2.1 + noise(p * vec2(.03, .12) + off) * 5.);
        vec2 q = vec2(p.x + wave * (1. + 7. * deep), shore - (p.y - shore) * 1.55);
        light = sky(q, off) * (.80 - .25 * deep) + .05 * wave * deep;
    }
    float mist = fog * smoothstep(.75, 0., abs(p.y - shore) / (size.y * .35)) * (.55 + .45 * noise(vec2(p.x * .02 + time * .12, p.y * .05) + off));
    light = mix(light, .86, mist);
    light = mix(light, 1. - light, inverted);
    color = vec4(vec3(1., .985, .94) * light + vec3(.02, .025, .04) * (1. - light), 1.);
}
)";
int shader;
float dark;

void setup(void) { shader = tglFragmentShader(glsl); }

void draw(float t)
{
    const float round_s = 24;           // seconds in a round
    unsigned seed = 0x5a0a1234u;
    dark += (tglKey(KEY_ENTER) - dark) * fminf(tglDelta() * 4, 1);      // hold Enter
    float w = tglWidth(), h = tglHeight(), n = floorf(t / round_s);
    float u[11] = { w, h, t - n * round_s, n, seed >> 16, seed & 65535, w * .62f, h * .34f, h * .2f, dark, .5f + .3f * sinf(t * .26f) };
    tglShader(shader, u, 11);
}
