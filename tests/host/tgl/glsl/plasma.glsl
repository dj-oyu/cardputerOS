void mainImage(out vec4 c, in vec2 p) {
    vec2 uv = p / iResolution.xy;
    c = vec4(.5 + .5 * cos(iTime + uv.xyx + vec3(0, 2, 4)), 1.0);
}
