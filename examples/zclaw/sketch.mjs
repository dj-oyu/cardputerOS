// TinyGL sketches for agents: the rules to write one and the judgement of a run.
// Shared by agent.mjs (tools gl_api and run_sketch) and gl.mjs (webhook).
import {readFileSync} from "node:fs";

export const rules = `One C file for a 320x170 screen: either a GLUT program with main() and glutMainLoop(), or
void draw(float t), called every frame with the time in seconds, and optionally void setup(void), called once.
Language: C99 with function pointers, unions, malloc, printf and macros. double is float.
No bit fields, variable-length arrays or files. printf goes to the preview's log line.
OpenGL 1.x with GLU and GLUT: glBegin, vertex arrays, display lists, matrices, 8 lights and materials, textures,
blending, fog, lines, points, glutSolid* and glu quadrics, glutBitmapCharacter. No vertex shaders, buffer objects, stencil
buffer, glReadPixels or glDrawPixels. Follow the standard: glColor needs GL_COLOR_MATERIAL when lighting is on.
Fastest: triangles with one directional light GL_LIGHT0 and no specular. Keep it under 4000 triangles.
For effects computed per pixel (ray marching, noise, plasma, fractals) write a GLSL fragment shader instead of triangles:
int s; void setup(void) { s = tglFragmentShader(R"(uniform float k; void mainImage(out vec4 c, in vec2 at) { ... })"); }
void draw(float t) { float u[] = {1.5f}; tglShader(s, u, 1); }   // it fills the screen; u: all uniforms in order, or tglShader(s, 0, 0)
GLSL ES as on Shadertoy with iTime, iResolution, iFrame. No textures, arrays, structs, while or iMouse; for loops need constant
bounds. At most about 60 ray marching steps through a small scene.
`;

// Declarations and constants that contain one of the words; all functions without a word.
// The GL_ constants have their standard names and would fill the prompt.
export function api(words = "") {
    const list = words.toLowerCase().split(/[\s,]+/).filter(Boolean);
    return tglApi().filter(d => !list.length ? d.includes("(") : list.some(w => d.toLowerCase().includes(w))).join("\n");
}

// The two passes of the last frame. r.gpu_us includes waits: it was 10 times
// higher while Sora's screen was drawing, and a model took that for its own doing.
export const gpu = r => r.bin_us + r.render_us;

// What to change, or "" when the sketch is fine.
export function review(r) {
    if (!r.ok) return `line ${r.error.line}, column ${r.error.col}: ${r.error.message}`;
    if (r.pixels < 50) return "it runs, but the picture is empty: check the camera, the clip planes and the winding";
    if (r.dropped) return `${r.dropped} vertices were dropped: too many triangles or glBegin blocks`;
    const ms = (r.script_us + gpu(r)) / 1000;
    if (ms > 33) return `a frame takes ${ms.toFixed(1)} ms (C code ${r.script_us} us, V3D ${gpu(r)} us), 33 ms is the limit`;
    return "";
}

// The picture as 40x17 characters, for models that take no images: "." is
// the top left colour, a letter is the strongest channel (lower case: dark),
// W/w grey. Reads the uncompressed PNG that tgl_write_png() makes.
const W = 320, H = 170, HEADER = 43, ROW = 5 + 1 + W * 3;
export function outline(png) {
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
                    if (png[p] === png[back] && png[p + 1] === png[back + 1] && png[p + 2] === png[back + 2]) continue;
                    n++;
                    for (let i = 0; i < 3; i++) sum[i] += png[p + i];
                }
            if (n < 3) { line += "."; continue; }       // a thin line still counts
            const [r, g, b] = sum.map(s => s / n), top = Math.max(r, g, b), low = Math.min(r, g, b);
            const c = top - low < 32 ? "w" : top === r ? (g > 0.7 * r ? "y" : "r") : top === g ? "g" : "b";
            line += top >= 128 ? c.toUpperCase() : c;
        }
        lines.push(line);
    }
    return lines.join("\n");
}

// Run a sketch off screen. The answer has units so progress.mjs can ignore
// timings that change between equal runs.
export function trial(source, shot) {
    const r = tglRun(source, {frames: 30, shot});       // a checked VM: no files, no network
    const problem = review(r);
    let text = (problem ? "FAIL " + problem : "PASS") + "\n";
    if (r.frames) text += `${r.frames} frames, ${r.triangles} triangles, ${r.draws} draws, ${r.pixels} pixels drawn, ` +
        `C ${r.script_us} us, ` + (r.renderer === "v3d" ? `V3D ${gpu(r)} us` : "wireframe (no V3D here)") + "\n";
    if (r.output) text += "printf: " + r.output.slice(0, 1000) + "\n";
    let png = null;
    if (r.shot) {
        png = readFileSync(shot);
        text += "Last frame (t=0.97 s), 40x17 cells, . background, RGBYW strongest colour, lower case dark:\n" + outline(png);
    }
    return {ok: !problem, text, png};
}
