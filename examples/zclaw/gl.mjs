// Ask the ZeroClaw agent for a TinyGL sketch, build and run it here, and send
// compiler errors and measurements back until it works.
//   node /sd/zclaw/gl.mjs /sd/gl/ring.c a spinning ring of coloured cubes
// An existing file is sent along and stays: the answer goes to ring-2.c.
import {existsSync, mkdirSync, readFileSync, writeFileSync} from "node:fs";

const ATTEMPTS = 3, REPLY_MAX = 32768;
const [file, ...words] = process.argv.slice(2);
const goal = words.join(" ");
if (!file || !/^\/(sd|wt)\/[^:*?"<>|\\]+\.c$/.test(file) || !goal || goal.length > 1024)
    throw Error("node /sd/zclaw/gl.mjs /sd/gl/NAME.c what to draw...");
if (typeof globalThis.tglRun !== "function") throw Error("This kernel has no tglRun");

const rules = `Write one TinyGL sketch in C for a 320x170 screen. Answer with the C source only.
It defines void draw(float t), called every frame with the time in seconds, and optionally
void setup(void), called once. Clear the colour and depth buffers and call glLoadIdentity first in draw().
Language: a C subset. int, unsigned, short, char, float, bool, pointers, arrays, structs, typedef, enum,
if, for, while, do, switch, functions, global and static variables, #define of constants.
double is float. No unions, bit fields, function pointers, goto, macros with arguments, other #if or #include.
OpenGL 1.x immediate mode: filled triangles and quads, one directional light GL_LIGHT0, no textures,
no blending, no display lists, matrix stack depth 8. Triangles are flat or colour-interpolated per vertex.
Keep it under 4000 triangles and 500 glBegin blocks a frame. printf goes to the preview's log line.
Everything available:
`;

async function ask(message) {
    const {url, agent, secret} = JSON.parse(readFileSync("/sd/zclaw/config.json", "utf8"));
    if (typeof url !== "string" || !/^https?:\/\/[^?#]+\/webhook$/.test(url) ||
        typeof agent !== "string" || !/^[A-Za-z][A-Za-z0-9_-]{0,15}$/.test(agent))
        throw Error("Check url and agent in /sd/zclaw/config.json");
    const headers = {"Content-Type": "application/json"};
    if (secret) {
        if (!url.startsWith("https://")) throw Error("Use HTTPS with a secret");
        headers["X-Webhook-Secret"] = secret;
    }
    const res = await fetch(url + "?agent=" + agent, {
        method: "POST", headers, body: JSON.stringify({message}),
        signal: AbortSignal.timeout(120000), redirect: "error"
    });
    if (!res.ok || !res.body) throw Error("Webhook HTTP " + res.status);
    const reader = res.body.getReader();
    const bytes = new Uint8Array(REPLY_MAX);
    let size = 0;
    for (;;) {
        const {done, value} = await reader.read();
        if (done) break;
        if (size + value.length > bytes.length) {
            await reader.cancel();
            throw Error("Webhook response too large");
        }
        bytes.set(value, size);
        size += value.length;
    }
    const reply = JSON.parse(new TextDecoder().decode(bytes.subarray(0, size)));
    if (reply.error || typeof reply.response !== "string") throw Error("Webhook response missing");
    return reply.response;
}

// The source, without the fence that models like to put around it.
const strip = text => (/```[a-z]*\n([\s\S]*?)```/.exec(text)?.[1] ?? text).trim() + "\n";

// What the agent should change, or "" when the sketch is fine.
function review(r) {
    if (!r.ok) return `line ${r.error.line}, column ${r.error.col}: ${r.error.message}`;
    if (r.pixels < 50) return "it runs, but the picture is empty: check the camera, the clip planes and the winding";
    if (r.dropped) return `${r.dropped} vertices were dropped: too many triangles or glBegin blocks`;
    const ms = (r.script_us + r.gpu_us) / 1000;
    if (ms > 33) return `a frame takes ${ms.toFixed(1)} ms (C code ${r.script_us} us, V3D ${r.gpu_us} us), 33 ms is the limit`;
    return "";
}

const start = rules + tglApi().join("\n") + "\nTask: " + goal +
    (existsSync(file) ? "\nChange this sketch:\n" + readFileSync(file, "utf8") : "");
let message = start, best = null, report;
for (let i = 1; i <= ATTEMPTS; i++) {
    const source = strip(await ask(message));
    report = tglRun(source, {frames: 30});      // a checked VM: no files, no network
    const problem = review(report);
    if (report.ok && (!problem || report.pixels >= 50)) best = {source, report};
    if (!problem) break;
    console.log(`Attempt ${i}: ${problem}`);
    message = start + "\nYour previous sketch:\n" + source + "\nFix this problem: " + problem;
}
if (!best) throw Error("No working sketch after " + ATTEMPTS + " attempts");

let path = file;
for (let n = 2; existsSync(path); n++) path = file.slice(0, -2) + "-" + n + ".c";
const dir = path.slice(0, path.lastIndexOf("/"));
if (!existsSync(dir)) mkdirSync(dir, {recursive: true});
writeFileSync(path, best.source, {flag: "wx"});
report = best.report;
console.log(`Created ${path}: ${report.triangles} triangles, C ${report.script_us} us, ` +
    (report.renderer === "v3d" ? `V3D ${report.gpu_us} us, QPU ${report.qpu_percent}%` : "no V3D here"));
console.log("zcode: Ctrl+O open, F5 run");
