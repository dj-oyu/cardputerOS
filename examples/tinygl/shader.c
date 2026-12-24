// A fragment shader of your own: the V3D's 12 QPUs compute every pixel, the C
// code only passes numbers.  GLSL as on Shadertoy, without textures.
static const char *glsl = R"(
uniform vec2 look;
uniform float melt;

float map(vec3 p) {                     // three balls that melt into each other
    float d = 9.;
    for (int i = 0; i < 3; i++) {
        float a = iTime * .7 + float(i) * 2.1;
        float b = length(p - vec3(sin(a) * 1.1, .25 + .5 * sin(a * 1.7), cos(a) * 1.1)) - .6;
        float h = clamp(.5 + .5 * (d - b) / melt, 0., 1.);
        d = mix(d, b, h) - melt * h * (1. - h);
    }
    return min(d, p.y + .9);
}
float march(vec3 ro, vec3 rd, float far) {
    float t = .02;
    for (int i = 0; i < 60; i++) {
        float d = map(ro + rd * t);
        t += d;
        if (d < .005 || t > far) break;
    }
    return t;
}
void mainImage(out vec4 color, in vec2 at) {
    vec2 uv = (at * 2. - iResolution.xy) / iResolution.y;
    float c = cos(look.x), s = sin(look.x);
    mat2 turn = mat2(c, s, -s, c);
    vec3 ro = vec3(0., look.y, -4.), rd = normalize(vec3(uv.x, uv.y - look.y * .25, 1.9));
    ro.xz = turn * ro.xz;
    rd.xz = turn * rd.xz;
    vec3 sky = mix(vec3(.95, .75, .6), vec3(.25, .4, .7), clamp(rd.y * 2. + .3, 0., 1.)), col = sky;
    float t = march(ro, rd, 14.);
    if (t < 14.) {
        vec3 p = ro + rd * t, sun = vec3(.53, .74, -.42);
        vec2 e = vec2(.004, -.004);
        vec3 n = normalize(e.xyy * map(p + e.xyy) + e.yyx * map(p + e.yyx) + e.yxy * map(p + e.yxy) + e.xxx * map(p + e.xxx));
        bool floored = p.y < -.88;
        vec3 base = floored ? vec3(mod(floor(p.x) + floor(p.z), 2.) < 1. ? .35 : .6) : .55 + .45 * cos(p.y * 3. + vec3(0., 2., 4.));
        float light = max(dot(n, sun), 0.);
        if (light > 0. && march(p + n * .02, sun, 5.) < 5.) light = 0.;
        float shine = floored ? 0. : pow(max(dot(reflect(rd, n), sun), 0.), 40.);
        col = mix(base * (light + .3) + shine * light, sky, smoothstep(6., 14., t));
    }
    color = vec4(sqrt(col), 1.);
}
)";
int shader;
float turn, high = 1.2f;

void setup(void) { shader = tglFragmentShader(glsl); }     // a mistake in it shows its line

void draw(float t)
{
    turn += tglDelta() * (.2f + (tglKey(KEY_RIGHT) - tglKey(KEY_LEFT)) * 2.f);
    high += tglDelta() * (tglKey(KEY_UP) - tglKey(KEY_DOWN));
    high = fminf(fmaxf(high, 0), 3);
    float uniforms[] = { turn, high, .35f + .3f * sinf(t) };    // look.x, look.y, melt
    tglShader(shader, uniforms, 3);
}
