#version 300 es
precision highp float;
out vec4 fragColor;
float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 437.5453); }
float noise(in vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);
}
float fbm(vec2 p) {
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 5; ++i) { v += a * noise(p); p = p * 2.03 + 17.0; a *= 0.5; }
    return v;
}
void main() {
    vec2 p = gl_FragCoord.xy / iResolution.y * 4.0;
    vec2 q = vec2(fbm(p + iTime * 0.2), fbm(p + vec2(5.2, 1.3)));
    float f = fbm(p + q * 2.0);
    vec3 col = mix(vec3(0.1, 0.2, 0.4), vec3(0.95, 0.75, 0.45), clamp(f * f * 2.5, 0.0, 1.0));
    fragColor = vec4(mix(col, vec3(1.0), smoothstep(0.55, 0.9, q.x) * 0.5), 1.0);
}
