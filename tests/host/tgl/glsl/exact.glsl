// Integer division and the pixel's place are exact, though 1/x and the varyings are not.
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    int n = (p.y * 320 + p.x) * 150 + 4000000, j = p.x / 16 + 3, r = n - n / j * j;
    vec2 e = fract(gl_FragCoord.xy);
    gl_FragColor = vec4(float(r) / 24., float(n % 7) / 6., e.x == .5 && e.y == .5 ? float((n / 1000) % 5) / 4. : 0., 1.);
}
