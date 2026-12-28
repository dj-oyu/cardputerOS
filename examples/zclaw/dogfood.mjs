// ZClaw agent on the PC, to try many tasks quickly: the real agent.mjs with
// the device's calls replaced.  Sketches run in the host build of lib/tgl
// (tests/host/tgl/sketch.c); type checks, builds and git are stand-ins.
//   node examples/zclaw/dogfood.mjs OUT TREE_DIR "task"
// OUT gets log.jsonl (every reply, tool call and time), the files and the picture.
// Endpoint: $ZCLAW_INFERENCE (the JSON of /sd/zclaw/inference.json), sketch
// runner: $ZCLAW_SKETCH (a command, run with sh -c in WSL on Windows).
import {registerHooks} from "node:module";
import {spawnSync} from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import {pathToFileURL, fileURLToPath} from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const [out, seed, task] = process.argv.slice(2).map((a, i) => i < 2 ? path.resolve(a) : a);
if (!task) throw Error("node dogfood.mjs OUT TREE_DIR TASK");
const tree = "lab", work = path.join(out, "tree"), LIMIT = +(process.env.ZCLAW_LIMIT || 300) * 1000;
fs.mkdirSync(out, {recursive: true});
fs.cpSync(seed, work, {recursive: true});
const log = fs.createWriteStream(path.join(out, "log.jsonl"));
const start = Date.now();
const note = (kind, data) => log.write(JSON.stringify({ms: Date.now() - start, kind, ...data}) + "\n");

const map = p => typeof p !== "string" ? p : p.startsWith("/wt/" + tree + "/") ? path.join(work, p.slice(5 + tree.length)) :
    p === "/sd/zclaw/inference.json" ? process.env.ZCLAW_INFERENCE : p === "/sd/zclaw/ui.d.ts" ? path.join(here, "../../lib/typescript/ui.d.ts") :
    p.startsWith("/sd/") ? path.join(out, path.basename(p)) : p;
globalThis.deviceFs = Object.fromEntries(["readFileSync", "writeFileSync", "existsSync", "mkdirSync", "readdirSync"]
    .map(n => [n, (p, ...rest) => fs[n](map(p), ...rest)]));
registerHooks({
    resolve(name, context, next) {
        if (name === "node:fs" && context.parentURL?.includes("/zclaw/")) return {url: "device:fs", shortCircuit: true};
        if (name === "./shared/expression.js") return next("./avatar/shared/expression.js", context);
        return next(name, context);
    },
    load(url, context, next) {
        if (url !== "device:fs") return next(url, context);
        return {format: "module", shortCircuit: true, source: Object.keys(deviceFs).map(n => `export const ${n}=deviceFs.${n};`).join("")};
    }
});

const wsl = p => process.platform === "win32" ? "/mnt/" + p[0].toLowerCase() + p.slice(2).replaceAll("\\", "/") : p;
const sh = (command, input) => {
    const r = process.platform === "win32" ? spawnSync("wsl.exe", ["-e", "bash", "-c", command], {input, encoding: "utf8", timeout: 60000}) :
        spawnSync("bash", ["-c", command], {input, encoding: "utf8", timeout: 60000});
    if (!r.stdout) throw Error("sketch runner: " + (r.stderr || r.error || "signal " + r.signal));
    return r.stdout;
};
let runs = 0;
globalThis.tglRun = (source, {frames = 30, shot = ""} = {}) => {
    const png = shot ? map(shot) : "", [report, extra] = sh(`${process.env.ZCLAW_SKETCH} -n ${frames}` + (png ? ` -o '${wsl(png)}'` : ""), source).trim().split("\n");
    const r = JSON.parse(report), e = JSON.parse(extra);
    if (r.frames) Object.assign(r, {renderer: "v3d", bin_us: 11, render_us: e.shader_us || 80 + (r.triangles >> 1)});
    fs.writeFileSync(path.join(out, `run${++runs}.c`), source);
    if (r.shot) fs.copyFileSync(png, path.join(out, `run${runs}.png`));
    note("run", {n: runs, ...r, ...e});
    return r;
};
const apis = sh(`${process.env.ZCLAW_SKETCH} --api`).trim().split("\n");
globalThis.tglApi = () => apis;

const first = Object.fromEntries(fs.readdirSync(work).map(f => [f, fs.readFileSync(path.join(work, f), "utf8")]));
const changedFiles = () => fs.readdirSync(work).filter(f => fs.readFileSync(path.join(work, f), "utf8") !== first[f]);
globalThis.zclawTool = (name, where, text, at) => {
    if (name === "replace") return fs.writeFileSync(map(where), Buffer.from(text).subarray(at));
    if (name === "git") {
        if (/^status/.test(text)) return changedFiles().map(f => (f in first ? " M " : "?? ") + f).join("\n");
        if (/^diff/.test(text)) return changedFiles().map(f => `diff --git a/${f} b/${f}\n--- ${f in first ? "a/" + f : "/dev/null"}\n+++ b/${f}\n` +
            fs.readFileSync(path.join(work, f), "utf8").split("\n").map(l => "+" + l).join("\n")).join("\n");
        if (/^ls-files/.test(text)) return Object.keys(first).join("\n");
        return "";
    }
    if (name === "check") return "";
    throw Error("not on the PC: " + name);
};
globalThis.zclawGate = () => true;
globalThis.zclawLog = (kind, label, body, file, patch, model, tokens) => note("event", {label, body, tokens});
globalThis.zclawExchange = (...a) => { if (a[1] === "完了" || a[1] === "失敗") { note("end", {result: a[1], text: a[0]}); console.log(a[1], a[0]); } };
const real = globalThis.fetch;
globalThis.fetch = async (url, options) => {
    if (Date.now() - start > LIMIT) throw Error("dogfood: time limit");
    const t = Date.now(), res = await real(url, options), body = await res.text();
    let j = {};
    try { j = JSON.parse(body); } catch {}
    const m = j.choices?.[0];
    note("infer", {took: Date.now() - t, status: res.status, usage: j.usage, finish: m?.finish_reason, message: m?.message, ...(res.ok ? {} : {body: body.slice(0, 500)})});
    return new Response(body, {status: res.status, headers: {"content-type": "application/json"}});
};
process.argv = ["node", "agent.mjs", tree, task, "auto"];
await import(pathToFileURL(path.join(here, "agent.mjs")));
log.end();
