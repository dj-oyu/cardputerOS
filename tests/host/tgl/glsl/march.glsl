// Spheres on a floor, marched: loops with break, functions, inout, a matrix.
#define STEPS 70
#define rot(a) mat2(cos(a), sin(a), -sin(a), cos(a))
float map(vec3 p) {
    vec3 q = p;
    q.xz = mod(q.xz + 1.5, 3.) - 1.5;
    q.y -= .3 + .2 * sin(iTime + floor((p.x + 1.5) / 3.) * 2.);
    return min(length(q) - .7, p.y + .6);
}
vec3 normal(vec3 p) {
    vec2 e = vec2(.01, 0.);
    float d = map(p);
    return normalize(vec3(map(p + e.xyy) - d, map(p + e.yxy) - d, map(p + e.yyx) - d));
}
float march(vec3 ro, vec3 rd) {
    float t = 0.;
    for (int i = 0; i < STEPS; i++) {
        float d = map(ro + rd * t);
        if (d < .01) break;
        t += d;
        if (t > 30.) return 30.;
    }
    return t;
}
void mainImage(out vec4 color, in vec2 at) {
    vec2 uv = (at * 2. - iResolution.xy) / iResolution.y;
    vec3 ro = vec3(0., 1.2, iTime), rd = normalize(vec3(uv, 1.6));
    rd.yz *= rot(-.2);
    rd.xz *= rot(.3 * sin(iTime * .3));
    vec3 sun = normalize(vec3(.6, .7, -.4)), sky = mix(vec3(.7, .8, .9), vec3(.2, .4, .8), clamp(rd.y * 2., 0., 1.));
    vec3 col = sky;
    float t = march(ro, rd);
    if (t < 30.) {
        vec3 p = ro + rd * t, n = normal(p);
        vec3 base = p.y < -.55 ? vec3(.4 + .3 * step(1., mod(floor(p.x) + floor(p.z), 2.))) : vec3(.9, .35, .2);
        float light = max(dot(n, sun), 0.);
        if (march(p + n * .03, sun) < 30.) light = 0.;
        col = mix(base * (light + .25), sky, 1. - exp(-t * t * .003));
    }
    color = vec4(sqrt(col), 1.);
}
