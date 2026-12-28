// Ask the ZeroClaw agent for a TinyGL sketch, build and run it here, and send
// compiler errors and measurements back until it works.
//   node /sd/zclaw/gl.mjs /sd/gl/ring.c a spinning ring of coloured cubes
// An existing file is sent along and stays: the answer goes to ring-2.c.
import {existsSync, mkdirSync, readFileSync, writeFileSync} from "node:fs";
import {api, gpu, review, rules, shaderRules} from "./sketch.mjs";

const ATTEMPTS = 3, REPLY_MAX = 32768;
const [file, ...words] = process.argv.slice(2);
const goal = words.join(" ");
if (!file || !/^\/(sd|wt)\/[^:*?"<>|\\]+\.c$/.test(file) || !goal || goal.length > 1024)
    throw Error("node /sd/zclaw/gl.mjs /sd/gl/NAME.c what to draw...");
if (typeof globalThis.tglRun !== "function") throw Error("This kernel has no tglRun");

const intro = "Write one sketch in C. Answer with the C source only.\n" + rules + "\nFor effects computed per pixel (fire, water, clouds, noise, fractals, ray marching):\n" + shaderRules + "Everything available:\n" + api();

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

const start = intro + "\nTask: " + goal +
    (existsSync(file) ? "\nChange this sketch:\n" + readFileSync(file, "utf8") : "");
let message = start, best = null, report;
for (let i = 1; i <= ATTEMPTS; i++) {
    const source = strip(await ask(message));
    report = tglRun(source, {frames: 30});      // a checked VM: no files, no network
    const problem = review(report, source);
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
    (report.renderer === "v3d" ? `V3D ${gpu(report)} us, QPU ${report.qpu_percent}%` : "no V3D here"));
console.log("zcode: Ctrl+O open, F5 run");
