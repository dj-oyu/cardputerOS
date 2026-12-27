// TinyGL sketches for agents: the rules to write one and the judgement of a run.
// Shared by agent.mjs (tools gl_api and run_sketch) and gl.mjs (webhook).
import {readFileSync} from "node:fs";

export const rules = `Triangle sketch: one C file for a 320x170 screen: either a GLUT program with main() and glutMainLoop(), or
void draw(float t), called every frame with the time in seconds, and optionally void setup(void), called once.
Language: C99 with function pointers, unions, malloc, printf and macros. double is float.
No bit fields, variable-length arrays or files. printf goes to the preview's log line.
OpenGL 1.x with GLU and GLUT: glBegin, vertex arrays, display lists, matrices, 8 lights and materials, textures,
blending, fog, lines, points, glutSolid* and glu quadrics, glutBitmapCharacter. No vertex shaders, buffer objects, stencil
buffer, glReadPixels or glDrawPixels. Follow the standard: glColor needs GL_COLOR_MATERIAL when lighting is on.
Fastest: triangles with one directional light GL_LIGHT0 and no specular. Keep it under 4000 triangles.
`;

// Pictures that are a function of the place: most effects people ask for.
export const shaderRules = `Fragment shader sketch: the GLSL draws every pixel of the 320x170 screen on the GPU, no triangles needed.
int s;
void setup(void) {
    s = tglFragmentShader(R"(
void mainImage(out vec4 color, in vec2 at) {
    vec2 p = (at - 0.5 * iResolution.xy) / iResolution.y;   // the centre is 0,0; x: -0.94 left, 0.94 right; y: -0.5 bottom, 0.5 top
    float up = at.y / iResolution.y;    // height above the ground: 0 at the BOTTOM edge, 1 at the top. Never 1.0 - y
    vec3 sky = mix(vec3(1.0, 0.6, 0.3), vec3(0.1, 0.2, 0.5), up);
    color = vec4(sky + 0.2 * cos(iTime + 6.0 * length(p) + vec3(0.0, 2.0, 4.0)), 1.0);
}
)");
}
void draw(float t) { tglShader(s, 0, 0); }
3D scenes: ray marching. This frame of a scene works, change map() and the colours:
vec2 map(vec3 p) {      // x: the DISTANCE from p to the nearest surface, y: which one. y is up here too
    vec2 best = vec2(p.y, 0.0);                                             // 0: the ground at height 0, p.y - height
    float ball = length(p - vec3(0.0, 0.5 + abs(sin(iTime * 3.0)), 0.0)) - 0.5;
    if (ball < best.x) best = vec2(ball, 1.0);
    return best;
}
vec3 normalAt(vec3 p) {  // one call of map() in a loop: every call written out is a copy of its code
    vec3 n = vec3(0.0);
    for (int i = 0; i < 4; i++) {
        vec3 e = i == 0 ? vec3(1.0, -1.0, -1.0) : i == 1 ? vec3(-1.0, -1.0, 1.0) : i == 2 ? vec3(-1.0, 1.0, -1.0) : vec3(1.0);
        n += e * map(p + 0.002 * e).x;
    }
    return normalize(n);
}
void mainImage(out vec4 color, in vec2 at) {
    vec2 p = (at - 0.5 * iResolution.xy) / iResolution.y;
    vec3 eye = vec3(0.0, 1.5, -4.0), look = normalize(vec3(p.x, p.y - 0.15, 1.2)), sun = normalize(vec3(-0.5, 0.8, -0.4));
    float t = 0.0;
    vec2 hit;
    for (int i = 0; i < 48; i++) { hit = map(eye + look * t); if (hit.x < 0.004 || t > 20.0) break; t += hit.x; }
    vec3 c = mix(vec3(0.7, 0.8, 0.9), vec3(0.2, 0.4, 0.8), p.y + 0.5);      // the sky
    if (t < 20.0) {
        vec3 q = eye + look * t, n = normalAt(q);
        float lit = 1.0, s = 0.05;                                          // a second, shorter march for the shadow
        for (int i = 0; i < 16; i++) { float d = map(q + n * 0.02 + sun * s).x; lit = min(lit, 8.0 * d / s); s += d; if (d < 0.004 || s > 4.0) break; }
        vec3 base = hit.y < 0.5 ? vec3(0.5) : vec3(0.9, 0.2, 0.1);
        c = mix(c, base * (0.25 + 0.9 * max(dot(n, sun), 0.0) * clamp(lit, 0.0, 1.0)), exp(-0.01 * t * t));
    }
    color = vec4(c, 1.0);
}
Shapes, negative inside, to copy into the shader (min(a, b) joins, max(a, b) keeps the common part, max(a, -b) cuts b out of a):
float box(vec2 p, vec2 half_) { vec2 d = abs(p) - half_; return length(max(d, 0.0)) + min(max(d.x, d.y), 0.0); }
float line(vec2 p, vec2 a, vec2 b, float r) { vec2 d = b - a; return length(p - a - d * clamp(dot(p - a, d) / dot(d, d), 0.0, 1.0)) - r; }
float heart(vec2 p) { p.x = abs(p.x); return min(length(p - 0.25) - 0.3536, (p.x + abs(p.y) - 0.5) * 0.7071); }     // 1.2 wide, 1.1 high
To give a shape another size: shape(p / size) * size. heart(p / 0.6) * 0.6 is SMALLER than heart(p) and fits the screen; it beats when size changes.
float box3(vec3 p, vec3 half_) { vec3 d = abs(p) - half_; return length(max(d, 0.0)) + min(max(d.x, max(d.y, d.z)), 0.0); }
float torus(vec3 p, float R, float r) { return length(vec2(length(p.xz) - R, p.y)) - r; }
float menger(vec3 p) { float d = box3(p, vec3(1.0)), s = 1.0; for (int i = 0; i < 3; i++) { vec3 r = abs(1.0 - 3.0 * abs(mod(p * s, 2.0) - 1.0)); s *= 3.0;
    d = max(d, (min(max(r.x, r.y), min(max(r.y, r.z), max(r.z, r.x))) - 1.0) / s); } return d; }
mat2 turn(float a) { return mat2(cos(a), sin(a), -sin(a), cos(a)); }     // p.xz = turn(iTime) * p.xz;
float melt(float a, float b, float k) { float h = max(k - abs(a - b), 0.0) / k; return min(a, b) - 0.25 * h * h * k; }   // min(a, b) that flows together: metaballs, k 0.5
Hills: p.y - height(p.xz) is too long a distance, march with t += 0.5 * hit.x.
Many things (stars, snow, rain, windows, Voronoi): cut the plane into cells. Everything here is in units of a cell, never mix it with p:
vec2 hash2(vec2 p) { return fract(sin(vec2(dot(p, vec2(12.9, 78.2)), dot(p, vec2(39.3, 11.1)))) * 43758.5); }
vec3 dots(vec2 q) {     // one round dot a cell. x: distance to its middle, y and z: two random numbers of the cell
    vec2 h = hash2(floor(q));
    return vec3(length(fract(q) - 0.5 - 0.35 * sin(iTime + 6.2832 * h)), h);
}
vec3 voronoi(vec2 q) {  // the same for the nearest dot, which may be in one of the 8 cells around
    vec2 id = floor(q), f = fract(q);
    vec3 best = vec3(9.0);
    for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) {
        vec2 o = vec2(float(x), float(y)), h = hash2(id + o);
        float d = length(o + 0.5 + 0.35 * sin(iTime + 6.2832 * h) - f);
        if (d < best.x) best = vec3(d, h);
    }
    return best;
}
Voronoi: vec3 v = voronoi(p * 6.0), colour from v.y. Snow: for (int i = 0; i < 6; i++) c += 0.8 * smoothstep(0.08, 0.04, dots(p * (4.0 + 2.0 * float(i)) + vec2(float(i) * 7.3, iTime)).x);
Flying through stars: for (int i = 0; i < 8; i++) { float z = fract(0.2 * iTime + float(i) / 8.0); c += z * smoothstep(0.08, 0.02, dots(p * mix(12.0, 0.5, z) + 17.0 * float(i)).x); }
float noise(vec2 p) {   // 0..1, smooth
    vec2 i = floor(p), f = fract(p), e = vec2(1.0, 0.0);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash2(i).x, hash2(i + e).x, f.x), mix(hash2(i + e.yx).x, hash2(i + 1.0).x, f.x), f.y);
}
float fbm(vec2 p) { float v = 0.0, a = 0.5; for (int i = 0; i < 4; i++) { v += a * noise(p); p *= 2.1; a *= 0.5; } return v; }     // clouds, smoke, hills, 0..0.94
Fire: float h = clamp(1.9 * fbm(vec2(4.0 * p.x, 2.5 * p.y - 1.5 * iTime)) - 1.3 * up, 0.0, 1.0); color vec3(1.6 * h, 1.6 * h * h * h, h * h * h * h * h);
A shader fills the whole picture: triangles of the same frame do not show. A solid in front of a shader's sky belongs into map().
Fractals: z = vec2(z.x * z.x - z.y * z.y, 2.0 * z.x * z.y) + c until dot(z, z) > 4.0, 80 rounds; Mandelbrot: z starts at 0, c is the place;
Julia: z starts at the place * 3.0, c is near vec2(-0.8, 0.156). Colour: 0.5 + 0.5 * cos(0.2 * rounds + vec3(0.0, 2.0, 4.0)), black inside.
A clock hand: line(p, vec2(0.0), 0.3 * vec2(sin(a), cos(a)), 0.01) with a = 6.2832 * part of the turn; that is clockwise from the top.
Soft edge of a shape with distance d: smoothstep(0.005, -0.005, d). A glow around it: 0.01 / max(d, 0.01).
GLSL ES as on Shadertoy: iTime, iResolution, iFrame, functions, #define, structs, arrays, for, while. Functions, structs and const arrays stand
before mainImage, and every helper you call (hash, noise, rot...) must be written out. One vec3 from a float is vec3(x).
Missing: picture files, fwidth, switch, 32-bit integer hashes. hash: fract(sin(dot(p, vec2(12.9, 78.2))) * 43758.5).
C values reach it as uniforms: uniform float k; ... float u[] = {1.5f}; tglShader(s, u, 1);  (all floats in order of declaration)
Speed: 33 ms a frame at most. About 60 ray marching steps through a scene of 3 shapes, or 12 noise() calls for a pixel.
`;

// Declarations and constants that contain one of the words; all functions without a word.
// The GL_ constants have their standard names and would fill the prompt.
export function api(words = "") {
    const list = words.toLowerCase().split(/[\s,]+/).filter(Boolean);
    return tglApi().filter(d => !list.length ? d.includes("(") : list.some(w => d.toLowerCase().includes(w))).join("\n");
}

// The two passes of the last frame. r.gpu_us includes waits: it was 10 times
// higher while the chat screen was drawing, and a model took that for its own doing.
export const gpu = r => r.bin_us + r.render_us;

// Names of the API like the wrong one: "" when nothing is close.
function similar(name) {
    const far = (a, b) => {
        let row = Array.from({length: b.length + 1}, (_, i) => i);
        for (let i = 1; i <= a.length; i++) {
            const next = [i];
            for (let j = 1; j <= b.length; j++) next[j] = Math.min(row[j] + 1, next[j - 1] + 1, row[j - 1] + (a[i - 1] !== b[j - 1]));
            row = next;
        }
        return row[b.length];
    };
    const names = tglApi().map(d => /(\w+)\s*(?:\(|=|$)/.exec(d)?.[1]).filter(Boolean);
    const near = names.map(n => [far(name.toLowerCase(), n.toLowerCase()), n]).filter(([d]) => d <= Math.max(2, name.length / 4))
        .sort((a, b) => a[0] - b[0]).slice(0, 3).map(([, n]) => n);
    return near.length ? " Did you mean " + near.join(" or ") + "?" : "";
}

// The line an error means. A shader that is not one R"()" text counts its own lines.
function place(source, message, line) {
    const text = /^shader line/.test(message) ? "" : source.split("\n")[line - 1]?.trim();
    return text ? `\nline ${line} of the file: ${text.slice(0, 160)}` : "";
}

// What to change, or "" when the sketch is fine.
export function review(r, source = "") {
    if (!r.ok) {
        const {line, col, message} = r.error, name = /^(?:unknown name|unknown function|there is no function) '?(\w+)/.exec(message)?.[1];
        return (/^shader line/.test(message) ? "" : `line ${line}, column ${col}: `) + message + (name && !/^shader/.test(message) ? similar(name) : "") +
            (/'(?:[iub]?vec[234]|mat[234]|uniform|highp|precision)'/.test(message) && !/^shader/.test(message) ? " This is GLSL: it belongs into the text between R\"( and )\"." : "") + place(source, message, line);
    }
    if (r.pixels < 50) return "it runs, but the picture is one colour: " + (/tglFragmentShader/.test(source) ?
        "the whole screen is inside of a shape or outside of all. p.y goes from -0.5 to 0.5; shape(p / size) * size with a size below 1 makes a shape smaller" :
        "check the camera, the clip planes and the winding");
    if (r.dropped) return `${r.dropped} vertices were dropped: too many triangles or glBegin blocks`;
    const ms = (r.script_us + gpu(r)) / 1000;
    if (ms > 33) return `a frame takes ${ms.toFixed(1)} ms (C code ${r.script_us} us, V3D ${gpu(r)} us), 33 ms is the limit` +
        (r.triangles > 2 ? "" : `: do ${Math.ceil((1 - 30 / ms) * 100)}% less for a pixel, with fewer loop rounds or noise calls`);
    return "";
}

// The picture as 40x17 characters, for models that take no images: a letter is
// the strongest channel (lower case: dark), W/w grey. "." is the background,
// the top left colour, behind triangles, and black in a picture that a shader
// fills. The number before a row is its height as gl_FragCoord.y, which grows
// upwards. Reads the uncompressed PNG that tgl_write_png() makes.
const W = 320, H = 170, HEADER = 43, ROW = 5 + 1 + W * 3;
export function outline(png, full = false) {
    const v = new DataView(png.buffer, png.byteOffset, png.length);
    if (png.length !== HEADER + H * ROW + 4 + 4 + 12 || v.getUint32(16) !== W || v.getUint32(20) !== H)
        throw Error("Unexpected picture");
    const at = (x, y) => HEADER + y * ROW + 6 + x * 3;
    const back = at(0, 0), lines = [];
    for (let row = 0; row < 17; row++) {
        let line = "";
        for (let col = 0; col < 40; col++) {
            let n = 0, sum = [0, 0, 0];
            for (let y = row * 10; y < row * 10 + 10; y++)
                for (let x = col * 8; x < col * 8 + 8; x++) {
                    const p = at(x, y);
                    if (!full && png[p] === png[back] && png[p + 1] === png[back + 1] && png[p + 2] === png[back + 2]) continue;
                    n++;
                    for (let i = 0; i < 3; i++) sum[i] += png[p + i];
                }
            if (n < 3 || (full && Math.max(...sum) < 24 * n)) { line += "."; continue; }    // a thin line still counts
            const [r, g, b] = sum.map(s => s / n), top = Math.max(r, g, b), low = Math.min(r, g, b);
            const c = top - low < 32 ? "w" : top === r ? (g > 0.7 * r ? "y" : "r") : top === g ? "g" : "b";
            line += top >= 128 ? c.toUpperCase() : c;
        }
        lines.push(String(H - 5 - row * 10).padStart(3) + " " + line + (row ? row < 16 ? "" : " BOTTOM edge" : " TOP edge"));
    }
    return lines.join("\n");
}

// Run a sketch off screen. The answer has units so progress.mjs can ignore
// timings that change between equal runs.
export function trial(source, shot) {
    const r = tglRun(source, {frames: 30, shot});       // a checked VM: no files, no network
    const problem = review(r, source);
    let text = (problem ? "FAIL " + problem : "PASS") + "\n";
    if (r.frames) text += `${r.frames} frames, ${r.triangles} triangles, ${r.draws} draws, ${r.pixels} pixels drawn, ` +
        `C ${r.script_us} us, ` + (r.renderer === "v3d" ? `V3D ${gpu(r)} us` : "preview (no V3D here)") + "\n";
    const full = !(r.triangles > 2);
    if (r.frames > 1 && r.changed >= 0) text += "First vs last frame: " + r.changed + "/54400 pixels differ (not a loop check).\n";
    if (r.output) text += "printf: " + r.output.slice(0, 1000) + "\n";
    let png = null, cells = "";
    if (r.shot) {
        png = readFileSync(shot);
        cells = outline(png, full);
        text += `Last frame (t=0.97 s), top row first, 40x17 cells, . ${full ? "black" : "background"}, RGBYW strongest colour, lower case dark:\n` + cells;
    }
    return {ok: !problem, text, png, cells};
}
