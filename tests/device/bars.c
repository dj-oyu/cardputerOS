/* For the eye: `tgl show /sd/gl/bars.c 5 --copy` and `... --live` must look the same.
 * Top: white, yellow, cyan, green, magenta, red, blue, black.  Middle: grey, red, green and blue ramps, smooth
 * from dark on the left to bright on the right.  Bottom: a white square moving over dark blue. */
int s;

void setup(void)
{
    s = tglFragmentShader(
        "void main() {"
        "  vec2 p = gl_FragCoord.xy / iResolution.xy;"
        "  float i = floor(p.x * 8.0);"
        "  vec3 c = vec3(1.0 - step(1.5, mod(i, 4.0)), 1.0 - step(3.5, i), 1.0 - mod(i, 2.0));"
        "  float r = floor((p.y - 0.25) * 12.0);"
        "  vec3 ramp = p.x * (r > 1.5 ? vec3(1.0) : r > 0.5 ? vec3(1.0, 0.0, 0.0) : r > -0.5 ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0));"
        "  vec2 d = abs(gl_FragCoord.xy - vec2(160.0 + 130.0 * sin(iTime), 14.0));"
        "  vec3 box = max(d.x, d.y) < 9.0 ? vec3(1.0) : vec3(0.0, 0.0, 0.3);"
        "  gl_FragColor = vec4(p.y > 0.6 ? c : p.y > 0.1667 ? ramp : box, 1.0);"
        "}");
}

void draw(float t) { tglShader(s, 0, 0); }
