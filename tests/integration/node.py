"""Run JS in the guest only, from a disposable FAT card."""
import argparse
import hashlib
import re
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--typescript", action="store_true")
parser.add_argument("--trace", action="store_true")
parser.add_argument("--ms", type=Path, help="Optional unpacked ms@2.1.3 fixture, executed only in QEMU")
args = parser.parse_args()
build = args.B
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "node.img"
    files = Path(tmp) / "scripts"
    files.mkdir()
    pkg = files / "node_modules/example"
    pkg.mkdir(parents=True)
    (pkg / "package.json").write_text('{"main":"lib"}')
    (pkg / "lib").mkdir()
    (pkg / "lib/index.js").write_text("module.exports = require('../answer').value;")
    (pkg / "answer.json").write_text('{"value":42}')
    mapped = files / "node_modules/@scope/mapped"
    (mapped / "lib").mkdir(parents=True)
    (mapped / "package.json").write_text("""{
      "name":"@scope/mapped", "type":"module",
      "exports":{
        ".":{"import":"./esm.js","require":"./main.cjs","default":null},
        "./*":"./lib/*.cjs", "./feature/*":"./lib/*.json",
        "./hidden":null, "./missing":"./esm", "./esm":"./esm.js",
        "./fallback":["../outside","./main.cjs"], "./invalid":"./%2e%2e/outside",
        "./numeric":{"0":"./main.cjs"}, "./first":{"default":"./main.cjs","require":null}
      },
      "imports":{"#local/*":"./lib/*.json","#dep":"example","#path":"path"}
    }""")
    (mapped / "lib/data.json").write_text('{"value":42}')
    (mapped / "lib/hidden.cjs").write_text("module.exports = 0")
    (mapped / "esm.js").write_text('import answer from "#dep"; export default answer + 1')
    (mapped / "main.cjs").write_text("""
const data = require("#local/data");
if (data !== require("@scope/mapped/feature/data") || data.value !== require("#dep") ||
    require("#path") !== require("node:path")) throw Error("package imports");
module.exports = data;
""")
    (files / "a.cjs").write_text("""
exports.stage = "starting";
exports.partial = require("./b").partial;
exports.stage = "ready";
""")
    (files / "b.js").write_text("exports.partial = require('./a.cjs').stage;")
    (files / "retry.js").write_text("""
if (!globalThis.first) { globalThis.first = true; throw Error("once"); }
module.exports = "ok";
""")
    (files / "entry.cjs").write_text("""#!/usr/bin/env node
if (require.main !== module || this !== exports || __dirname !== "/sd/scripts" ||
    __filename !== process.argv[1]) throw Error("entry");
if (require("perf_hooks").performance !== performance) throw Error("CJS perf");
if (!require("fs").readFileSync(__filename,"utf8").startsWith("#!")) throw Error("CJS file read");
let pending = true;
Promise.resolve().then(()=>pending=false);
const tickOrder = [];
queueMicrotask(()=>tickOrder.push("micro"));
process.nextTick(()=>{
    if (!pending) throw Error("CommonJS tick ran after promise");
    tickOrder.push("tick");
    Promise.resolve().then(()=>tickOrder.push("promise"));
    process.nextTick(()=>tickOrder.push("nested"));
});
const a = require("./a.cjs");
if (a.partial !== "starting" || a.stage !== "ready" ||
    require.cache[require.resolve("./a.cjs")].exports !== a) throw Error("cycle");
if (require("example") !== 42) throw Error("package");
const mapped = require("@scope/mapped");
if (mapped.value !== 42 || mapped !== require("@scope/mapped/fallback") ||
    mapped !== require("@scope/mapped/first") ||
    !require.resolve("@scope/mapped").endsWith("/main.cjs")) throw Error("exports");
for (const [id,code] of [
    ["@scope/mapped/hidden","ERR_PACKAGE_PATH_NOT_EXPORTED"],
    ["@scope/mapped/missing","MODULE_NOT_FOUND"],
    ["@scope/mapped/invalid","ERR_INVALID_PACKAGE_TARGET"],
    ["@scope/mapped/feature/%2e%2e/data","ERR_INVALID_MODULE_SPECIFIER"],
    ["@scope/mapped/numeric","ERR_INVALID_PACKAGE_CONFIG"],
    ["@scope/mapped/esm","ERR_REQUIRE_ESM"],
    ["#local/data","ERR_PACKAGE_IMPORT_NOT_DEFINED"]
]) {
    try { require(id); } catch(e) { if (e.code === code) continue; throw e; }
    throw Error("unexpected success " + id);
}
try { require("./retry"); } catch (e) { if (e.message !== "once") throw e; }
if (require("./retry") !== "ok") throw Error("failed cache");
let missing = false;
try { require("absent"); } catch(e) { missing = e.code === "MODULE_NOT_FOUND"; }
if (!missing || !pending || require("buffer").Buffer !== Buffer) throw Error("require");
if (typeof require("stream/consumers").bytes!=="function") throw Error("consumers require");
if (require("util").parseArgs({args:["--x"],strict:false}).values.x!==true) throw Error("parseArgs require");
if (require("diagnostics_channel")!==require("node:diagnostics_channel")) throw Error("diagnostics require");
if (require("readline").promises!==require("node:readline/promises")) throw Error("readline require");
const modules = require("node:module");
if (require("node:path/posix") !== require("path").posix) throw Error("path singleton");
for (const id of modules.builtinModules) {
    const builtin = require(id);
    if (!builtin || builtin !== require("node:"+id)) throw Error("alias "+id);
    if (builtin !== process.getBuiltinModule(id) || builtin !== process.getBuiltinModule("node:"+id))
        throw Error("builtin cache "+id);
}
for (const id of ["example","./retry","node:node:path","fs\\0","__proto__",""]) {
    if (process.getBuiltinModule(id)!==undefined) throw Error("non-builtin "+id);
}
try { process.getBuiltinModule(42); throw Error("invalid id accepted"); }
catch (e) { if (!(e instanceof TypeError) || e.code!=="ERR_INVALID_ARG_TYPE") throw e; }
require("fs/promises").readFile(require.resolve("./a.cjs"), "utf8").then(text=>{
    if (tickOrder.join() !== "tick,nested,micro,promise") throw Error("cjs order " + tickOrder);
    if (!pending && text.includes("starting")) console.log("commonjs-ok");
});
""")
    if args.ms:
        fixture = files / "node_modules/ms"
        fixture.mkdir()
        for name, digest in [
            ("index.js", "e5f0b6a946a9b2b356a28557728410717df54ea2f599edb619f9839df6b7b0e9"),
            ("package.json", "1a6b4d9739790c0b94ab96c8cc0507e281c164c311ff4fbf5e57fb8d26290b40"),
        ]:
            src = (args.ms / name).read_bytes()
            if hashlib.sha256(src).hexdigest() != digest:
                raise ValueError(f"Unexpected ms fixture {name}")
            (fixture / name).write_bytes(src)
        (fixture / "license.md").write_bytes((args.ms / "license.md").read_bytes())
        with (files / "entry.cjs").open("a") as extra:
            extra.write("""
const ms = require("ms");
if (ms("2 days") !== 172800000 || ms(5400000) !== "2h" ||
    ms !== require("ms/index.js")) throw Error("ms");
console.log("npm-ms-ok");
""")
    (files / "interop.mjs").write_text("""
import mapped from "@scope/mapped";
import example from "example";
import {createRequire, isBuiltin} from "node:module";
import net from "node:net";
import a from "./a.cjs";
const req = createRequire(import.meta.url);
if (mapped !== 43 || req("@scope/mapped").value !== 42 || example !== req("example"))
    throw Error("import conditions");
if (!import.meta.main || req("net") !== net || req("node:net") !== net ||
    !isBuiltin("net") || req("./a") !== a || req("example") !== 42) throw Error("interop");
console.log("interop-ok");
""")
    if args.ms:
        with (files / "interop.mjs").open("a") as extra:
            extra.write("""
import ms from "ms";
if (ms !== req("ms") || ms("2 days") !== 172800000) throw Error("ms cache");
console.log("ms-cache-ok");
""")
    (files / "web.mjs").write_bytes(Path("tests/integration/node_stream_web.mjs").read_bytes())
    (files / "adapters.mjs").write_bytes(Path("tests/integration/node_adapters.mjs").read_bytes())
    (files / "webpipe.mjs").write_bytes(Path("tests/integration/node_web_pipeline.mjs").read_bytes())
    (files / "codecs.mjs").write_bytes(Path("tests/integration/node_web_codecs.mjs").read_bytes())
    (files / "iterators.mjs").write_bytes(Path("tests/integration/node_iterators.mjs").read_bytes())
    (files / "response.mjs").write_bytes(Path("tests/integration/node_response.mjs").read_bytes())
    (files / "file-blob.mjs").write_bytes(Path("tests/integration/node_file_blob.mjs").read_bytes())
    (files / "agent-queue.mjs").write_bytes(Path("tests/integration/node_agent_queue.mjs").read_bytes())
    (files / "console.mjs").write_bytes(Path("tests/integration/node_console.mjs").read_bytes())
    (files / "context.mjs").write_bytes(Path("tests/integration/node_async_context.mjs").read_bytes())
    (files / "builtin.js").write_bytes(Path("tests/integration/node_builtin.js").read_bytes())
    (files / "perf.js").write_bytes(Path("tests/integration/node_perf.js").read_bytes())
    (files / "assert.mjs").write_bytes(Path("tests/integration/node_assert.mjs").read_bytes())
    (files / "timers.mjs").write_bytes(Path("tests/integration/node_timers.mjs").read_bytes())
    (files / "numbers.js").write_bytes(Path("tests/integration/node_buffer.js").read_bytes())
    (files / "text.mjs").write_bytes(Path("tests/integration/node_text.mjs").read_bytes())
    (files / "consumers.mjs").write_bytes(Path("tests/integration/node_consumers.mjs").read_bytes())
    (files / "transform.js").write_bytes(Path("tests/integration/node_transform.js").read_bytes())
    (files / "readable.js").write_bytes(Path("tests/integration/node_readable.js").read_bytes())
    (files / "unshift.mjs").write_bytes(Path("tests/integration/node_unshift.mjs").read_bytes())
    (files / "cork.mjs").write_bytes(Path("tests/integration/node_cork.mjs").read_bytes())
    (files / "writer.mjs").write_bytes(Path("tests/integration/node_writer.mjs").read_bytes())
    (files / "stat.mjs").write_bytes(Path("tests/integration/node_stat.mjs").read_bytes())
    (files / "operators.mjs").write_bytes(Path("tests/integration/node_operators.mjs").read_bytes())
    (files / "lines-large.txt").write_bytes((b"x"*1023+b"\n")*2304)
    (files / "file-lines.mjs").write_bytes(Path("tests/integration/node_file_lines.mjs").read_bytes())
    (files / "lines.mjs").write_bytes(Path("tests/integration/node_readline.mjs").read_bytes())
    (files / "question.mjs").write_text("""
import {createInterface} from "node:readline/promises";
import {stdin,stdout} from "node:process";
const rl=createInterface({input:stdin,output:stdout});
setTimeout(()=>console.log("input-timer"),20);
const first=await rl.question("input-first?");
const second=await rl.question("input-second?");
rl.close();
if (!stdin.isPaused() || stdin.listenerCount("data")) throw Error("stdin still active");
console.log("input-done",first,second);
""")
    (files / "stdin.mjs").write_text("""
import {createInterface} from "node:readline";
const lines=createInterface({input:process.stdin});
console.log("read-until",process.argv[2]);
for await (const line of lines) console.log("line-value",line);
if (!process.stdin.isPaused() || !process.stdin.readableEnded) throw Error("EOF");
console.log("stdin-ended");
""")
    (files / "fd.mjs").write_bytes(Path("tests/integration/node_fd.mjs").read_bytes())
    (files / "sync.mjs").write_bytes(Path("tests/integration/node_fs_sync.mjs").read_bytes())
    (files / "args.mjs").write_bytes(Path("tests/integration/node_parse_args.mjs").read_bytes())
    (files / "dir.js").write_bytes(Path("tests/integration/node_dir.js").read_bytes())
    fixture = files / "dir-fixture"
    fixture.mkdir()
    for index in range(193):
        (fixture / f"item{index:03d}.txt").touch()
    payload = bytes(range(256)) * 12288 + b"end"
    (files / "input.bin").write_bytes(payload)
    (files / "reader.js").write_text(Path("tests/integration/node_reader.js").read_text(encoding="utf-8")
                                     .replace("EXPECTED_HASH", hashlib.sha256(payload).hexdigest()), encoding="utf-8")
    (files / "value.js").write_text("export const value = 42;")
    (files / "demo.js").write_text("""
import process, {argv} from 'node:process';
import {setTimeout as sleep} from 'node:timers/promises';
import {setInterval, clearInterval} from 'node:timers';
import {value} from './value.js';
const events = [];
process.nextTick(()=>events.push("esm"));
clearTimeout(setTimeout(() => events.push("bad"), 1));
Promise.reject("handled").catch(() => {});
queueMicrotask(() => events.push("micro"));
setTimeout(arg => {
    events.push(arg);
    Promise.resolve().then(() => {
        events.push("job");
        process.nextTick(()=>events.push("later"));
        queueMicrotask(()=>events.push("inner"));
    });
    process.nextTick(()=>events.push("tick"));
}, 1, "first");
setTimeout(() => events.push("second"), 1);
let count = 0;
await new Promise(resolve => {
    const timer = setInterval(() => {
        if (++count === 2) { clearInterval(timer); resolve(); }
    }, 4);
});
console.log('order', events.join(','), count, await sleep(1, value), process.arch, argv[2]);
""")
    (files / "error.js").write_text("Promise.reject(new Error('unhandled-demo'));")
    (files / "pending.js").write_text("await new Promise(() => {});")
    (files / "lifecycle.js").write_text("""
import proc, {on,once} from "node:process";
import {EventEmitter} from "events";
if (proc !== process || !(proc instanceof EventEmitter)) throw Error("process identity");
const order = [];
let idle = 0;
on("beforeExit", code => {
    order.push("idle"+code);
    if (++idle === 1) setImmediate(()=>{ order.push("work"); proc.exitCode = 3; });
    else proc.nextTick(()=>order.push("tick"));
});
once("exit", code => {
    if (code !== 3 || order.join() !== "idle0,work,idle3,tick") throw Error("idle " + order);
    proc.nextTick(()=>console.log("forbidden-after-exit"));
    console.log("lifecycle-ok", code);
});
""")
    (files / "exit.cjs").write_text("""
process.once("beforeExit",()=>console.log("forbidden-before-exit"));
process.once("exit",code=>console.log("explicit-exit",code));
try { require("process").exit(7); } catch { console.log("forbidden-catch"); }
console.log("forbidden-after-exit");
""")
    (files / "wait.js").write_text("console.log('timer-ready'); setTimeout(() => {}, 60000);")
    (files / "cancel.js").write_text("""
import {writeFile} from 'node:fs/promises';
await writeFile('/sd/snapshot', 'old');
const data = new Uint8Array(1024 * 1024).fill(77);
for (let i = 0; i < 8; ++i) writeFile('/sd/snapshot', data);
setTimeout(() => console.log('write-ready'), 1);
""")
    (files / "halt.js").write_text("""
import {writeFile} from 'node:fs/promises';
import http from 'node:http';
const server = http.createServer((req, res) => res.write(new Uint8Array(32768)));
await new Promise(ok => server.listen(0, ok));
const response = await fetch('http://localhost:' + server.address().port);
if (process.argv[2] === 'exit') {
    process.once('exit', code => console.log('download-exit',code));
    setTimeout(() => process.exit(9),150);
} else setTimeout(() => console.log('download-ready'), 150);
await writeFile('/sd/snapshot', response.body);
""")
    (files / "check.js").write_text(r"""
import {readFile, readdir} from 'node:fs/promises';
const data = await readFile('/sd/snapshot');
if (!(await readFile('/sd/output.bin','utf8')).endsWith('tail')) throw Error('unclosed stage published');
if (await readFile('/sd/edit.txt','utf8') !== 'private') throw Error('unclosed edit published');
if (data.length === 3 ? await readFile('/sd/snapshot','utf8') !== 'old' :
    data.length !== 1024 * 1024 || data.some(x => x !== 77)) throw Error('torn write');
if ((await readdir('/sd')).some(n => /^CZS?\d+\.(TMP|BAK)$/i.test(n))) throw Error('leftover');
console.log('snapshot-ok');
""")
    (files / "loop.js").write_text("console.log('loop-ready'); while (true) {}")
    (files / "tick-loop.js").write_text("console.log('ticks-ready'); process.nextTick(function spin(){process.nextTick(spin)});")
    (files / "tick-error.js").write_text("process.nextTick(()=>{ throw Error('tick-failure') });")
    (files / "micro-error.js").write_text("queueMicrotask(()=>{ throw Error('micro-failure') });")
    (files / "memory.js").write_text("""
const refs = [];
for (let i = 0; i < 128; i++) refs.push(new ArrayBuffer(65536));
console.log("buffers", refs.length);
""")
    (files / "oom.js").write_text("""
const refs = [];
for (let i = 0; i < 48; i++) refs.push(new ArrayBuffer(1024 * 1024));
console.log("large-ok", refs.length);
""")
    (files / "json-oom.js").write_text("""
const payload = Array(40).fill("a".repeat(65536));
let rejected = false;
try { JSON.stringify({payload}); } catch (e) { rejected = String(e).includes("out of memory"); }
if (!rejected || JSON.stringify({ok:true}) !== '{"ok":true}') throw Error("json recovery");
console.log("json-oom-ok");
""")
    # Check the literal overloads against both module spellings. Compare the
    # declaration inventory with the running VM, including the path alias.
    declarations = Path("lib/node/runtime.d.ts").read_text(encoding="utf-8")
    names = sorted(re.findall(r'^declare module "node:([^"]+)"', declarations, re.M))
    checks = "".join(
        f'const builtin{i}: typeof import("{name}").default = getBuiltinModule("node:{name}");\n'
        f'if (builtin{i} !== proc.getBuiltinModule("{name}")) throw Error("typed {name}");\n'
        for i, name in enumerate(names))
    (files / "demo.ts").write_text("""
import {getBuiltinModule} from "node:process";
import {builtinModules} from "node:module";
if (builtinModules.slice().sort().join() !== '""" + ",".join(names) + """') throw Error("builtin inventory");
""" + checks + """
const builtinPath: string = process.getBuiltinModule("node:path").join("/sd", "ok");
if (builtinPath!=="/sd/ok") throw Error("typed builtin path");
import {Buffer} from 'node:buffer';
import {gzipSync, createGunzip} from 'node:zlib';
import {createRequire} from 'node:module';
const require = createRequire("/sd/scripts/demo.ts");
const answer: number = require("example");
const mapped: {value: number} = require("@scope/mapped");
if (mapped.value !== answer) throw Error("typed exports");
import proc from "node:process";
proc.once("exit", (code:number) => console.log("typed-exit",code));
import {nextTick, memoryUsage} from "node:process";
const memory: NodeJS.MemoryUsage = memoryUsage();
import {ReadableStream as WebInput,TransformStream as WebFilter} from "node:stream/web";
const webInput:ReadableStream<Uint8Array>=new WebInput<Uint8Array>({start(c){c.enqueue(Uint8Array.of(65));c.close();}});
const webFilter=new WebFilter<Uint8Array,Uint8Array>({transform(value,c){c.enqueue(value);}});
if(await new Response(webInput.pipeThrough(webFilter)).text()!=="A") throw Error("typed stream web");
import {CompressionStream as Compressor,TextDecoderStream as DecoderStream} from "node:stream/web";
const strings=new ReadableStream<string>({start(c){c.enqueue("変換");c.close();}});
const decoded:ReadableStream<string>=strings.pipeThrough(new TextEncoderStream())
    .pipeThrough(new Compressor("gzip")).pipeThrough(new DecompressionStream("gzip"))
    .pipeThrough(new DecoderStream("utf-8",{fatal:true}));
let decodedText="";
for await(const part of decoded) decodedText+=part;
if(decodedText!=="変換") throw Error("typed web codecs");
import printer,{Console as Logger} from "node:console";
const logger=new Logger({stdout:proc.stdout,stderr:proc.stderr,groupIndentation:2});
logger.assert(printer===console);
logger.info("typed-console %d",42);
import {AsyncLocalStorage} from "node:async_hooks";
const requestContext=new AsyncLocalStorage<string>({defaultValue:"none",name:"key"});
const getRequestContext=()=>requestContext.getStore();
const resumeContext=requestContext.run("typed",()=>AsyncLocalStorage.snapshot());
const contextValue:string|undefined=resumeContext(getRequestContext);
if (contextValue!=="typed" || getRequestContext()!=="none") throw Error("typed snapshot");
{
    using scope=requestContext.withScope("scoped");
    const getBound=AsyncLocalStorage.bind(getRequestContext);
    await Promise.resolve();
    if (getBound()!=="scoped" || getRequestContext()!=="scoped") throw Error("typed context");
}
import hooks, {PerformanceObserver, timerify} from "node:perf_hooks";
const seen = new PerformanceObserver((list, observer) => observer.disconnect());
seen.observe({type:"measure"});
const startMark: PerformanceMark = performance.mark("typed-start");
const measured: PerformanceMeasure = hooks.performance.measure("typed", startMark.name);
const timed = timerify((v:number) => structuredClone({v}));
if (timed(2).v !== 2 || seen.takeRecords()[0] !== measured) throw Error("typed perf");
seen.disconnect();
if (memoryUsage.rss() <= 0 || memory.peakRss < memory.rss) throw Error("typed memory");
const tickValue = await new Promise<number>(resolve => nextTick(resolve,42));
if (tickValue !== 42) throw Error("typed tick");
const packet = Buffer.alloc(16);
const repeated = Buffer.alloc(8).fill("ab",0,8,"utf8");
if (repeated.compare(Buffer.from("ab"),0,2,2,4)!==0 || repeated.copy(packet,0,0,2)!==2)
    throw Error("typed range");
const field = packet.swap16().swap32().swap64();
if (field.write("ABC")!==3 || field.write("ff","hex")!==1 ||
    field.write("Z",1,"ascii")!==1 || field.write("日",2,2,"utf8")!==0)
    throw Error("typed write");
const cursor:number = packet.writeBigUInt64BE(BigInt(42));
packet.writeIntLE(-42,cursor,3);
packet.writeFloatBE(1.25,11);
const id:bigint = packet.readBigUint64BE();
if (packet.indexOf(new Uint8Array([42]))!==7 || !packet.includes("2a","hex") ||
    packet.lastIndexOf(42,undefined,8)!==7) throw Error("typed search");
if (id!==BigInt(42) || packet.readIntLE(cursor,3)!==-42 || packet.readFloatBE(11)!==1.25)
    throw Error("typed packet");
import {promisify, callbackify, formatWithOptions} from "node:util";
import util, {isDeepStrictEqual,types} from "util";
import {parseArgs} from "node:util";
const cliArgs=parseArgs({args:["-tA","--tag=B","input"],allowPositionals:true,tokens:true,
    options:{tag:{type:"string",short:"t",multiple:true},debug:{type:"boolean",default:false}}});
const cliTags:string[]|undefined=cliArgs.values.tag;
const cliDebug:boolean=cliArgs.values.debug;
if (cliDebug || cliTags?.join()!=="A,B" || cliArgs.tokens[0].kind!=="option" ||
    cliArgs.positionals[0]!=="input" || util.parseArgs!==parseArgs) throw Error("typed CLI");
import {isUint8Array} from "node:util/types";
import predicates from "util/types";
function byteCount(value:unknown):number {
    if (!isUint8Array(value)) return 0;
    return value.byteLength;
}
if (util.types!==predicates || !types.isTypedArray(packet) || byteCount(packet)!==16 ||
    !isDeepStrictEqual(packet,Buffer.from(packet)) || util.isDeepStrictEqual(0,-0))
    throw Error("typed util");
import {scheduler, setTimeout as delay} from "node:timers/promises";
import timers from "node:timers";
const typedTimer:NodeJS.Timeout = timers.setTimeout(function(n:number) {
    this.unref();
    throw Error(String(n));
},5000,42);
if (typedTimer.unref().refresh().hasRef()) throw Error("typed unref");
clearTimeout(+typedTimer.ref());
const immediate:NodeJS.Immediate = timers.setImmediate(()=>{throw Error("disposed")});
immediate[Symbol.dispose]();
await timers.promises.setImmediate();
const get = Object.assign(() => {}, {[promisify.custom]: async (x:number) => x + 1});
const num: number = await promisify(get)(41);
const converted = callbackify(async (n:number)=>String(n));
await new Promise<void>((resolve,reject)=>converted(num,(error,s)=>{
    if (error || s !== formatWithOptions({}, "%d", 42)) reject(error);
    else resolve();
}));
await scheduler.yield();
await delay(1, 42, {ref:true});
import Emitter, {on, getEventListeners} from 'node:events';
import type {Socket as TCP, Server as TCPServer} from 'node:net';
function connections(server: TCPServer) { return on(server, "connection", {close:["close"]}); }
import type {IncomingMessage} from 'node:http';
function readEvents(source: TCP | IncomingMessage) {
    return on(source, "data", {close:["end"], highWaterMark:4});
}
const emitter = new Emitter({captureRejections:true}).setMaxListeners(4);
const ctrl = new AbortController();
const combinedSignal: AbortSignal = AbortSignal.any(new Set([ctrl.signal,AbortSignal.timeout(60000)]));
await delay(1,42,{signal:combinedSignal});
Emitter.addAbortListener(ctrl.signal, () => { throw Error("disposed"); })[Symbol.dispose]();
if (getEventListeners(ctrl.signal, "abort").length) throw Error("dispose");
const messages = on(emitter, "value", {close:["end"]});
emitter.emit("value", 42);
emitter.emit("end");
if ((await messages.next()).value[0] !== 42 || getEventListeners(emitter,"value").length)
    throw Error("typed events");
import assert, {AssertionError} from "node:assert";
import strictAssert, {equal as checkEqual} from "assert/strict";
const maybeWord:unknown = "word";
checkEqual(maybeWord,"word");
assert(maybeWord.toUpperCase()==="WORD");
strictAssert.throws(()=>assert.fail("typed"),AssertionError);
await strictAssert.rejects(Promise.reject(new Error("typed")),/typed/);
import {StringDecoder} from "node:string_decoder";
import decoder from "string_decoder";
const stringDecoder: StringDecoder = new decoder.StringDecoder("utf-8");
if (stringDecoder.write(Uint8Array.of(0xe7)) || stringDecoder.end(Uint8Array.of(0x8c,0xab))!=="猫")
    throw Error("typed decoder");
import qs, {type ParsedUrlQuery} from "node:querystring";
import {decode as decodeQuery} from "querystring";
const query: ParsedUrlQuery = decodeQuery(qs.encode({q:["a b","c"], limit:1}));
if (!Array.isArray(query.q) || query.q[0] !== "a b" || query.limit !== "1") throw Error("typed query");
if (answer !== 42 || createRequire(import.meta.url)("buffer").Buffer !== Buffer) throw Error("typed require");
import Socket from 'ws';
const client: WebSocket = new Socket('ws://localhost:1234');
client.close();
if (client.readyState !== WebSocket.CLOSED) throw Error('close while connecting');
import {Readable, PassThrough, Writable, Transform, Duplex, addAbortSignal} from 'stream';
const adapted:ReadableStream<number>=Readable.toWeb(Readable.from([42]));
let received=0;
const adaptedSink:Writable<number>=Writable.fromWeb(new WritableStream<number>({write(n){received=n;}}),{objectMode:true});
await adapted.pipeTo(Writable.toWeb(adaptedSink));
if(received!==42)throw Error("typed adapters");
const typedDuplex:Duplex<number,number>=Duplex.fromWeb(new TransformStream<number,number>(),{objectMode:true});
const typedPair:ReadableWritablePair<number,number>=Duplex.toWeb(typedDuplex);
await Promise.all([typedPair.writable.close(),typedPair.readable.pipeTo(new WritableStream<number>())]);
import {pipeline,finished} from 'node:stream/promises';
const webDest=new WritableStream<number>({write(n){if(n!==8)throw Error("typed pipeline");}});
const webDone:Promise<void>=finished(addAbortSignal(new AbortController().signal,webDest));
await pipeline([4],new TransformStream<number,number>({transform(n,c){c.enqueue(n*2);}}),webDest);
await webDone;
import {createReadStream, createWriteStream, promises as fs} from 'node:fs';
import type {FileHandle} from "node:fs/promises";
const fh: FileHandle = await fs.open("/sd/scripts/input.bin");
const chunk = await fh.read(Buffer.alloc(4), {position:42});
const typedParts = await fh.readv([Buffer.alloc(1), new Uint8Array(1)],42);
if (typedParts.bytesRead !== 2 || typedParts.buffers[1][0] !== 43) throw Error("typed readv");
await fh.close();
if (chunk.bytesRead !== 4 || chunk.buffer[0] !== 42) throw Error("typed read");
const typedWriter: FileHandle = await fs.open("/sd/position.txt","w+");
await typedWriter.write("0",0);
await typedWriter.writev([Buffer.from("1")],0);
await typedWriter.sync();
if (await typedWriter.readFile("utf8") !== "1") throw Error("typed w+");
await typedWriter.close();
const typedEdit = await fs.open("/sd/position.txt","r+");
await typedEdit.datasync();
await typedEdit.close();
import {constants as fileFlags} from "node:fs";
import cbfs from "fs";
const syncSource="/sd/scripts/demo.ts";
const syncText:string=cbfs.readFileSync(syncSource,"utf8");
const syncBytes:Buffer=cbfs.readFileSync(syncSource);
const syncNames:string[]=cbfs.readdirSync("/sd/scripts");
const syncDir="/sd/typed-sync";
cbfs.mkdirSync(syncDir,{recursive:true});
cbfs.writeFileSync(syncDir+"/a","東",{flush:true});
cbfs.appendFileSync(syncDir+"/a",Buffer.from("京"));
cbfs.copyFileSync(syncDir+"/a",syncDir+"/b");
cbfs.renameSync(syncDir+"/b",syncDir+"/c");
cbfs.truncateSync(syncDir+"/c",3);
if (cbfs.readFileSync(syncDir+"/c","utf8")!=="東") throw Error("sync update");
cbfs.unlinkSync(syncDir+"/a");
const syncFd:number=cbfs.openSync(syncDir+"/a","w+");
cbfs.writeSync(syncFd,"ABC",null,"utf8");
cbfs.writevSync(syncFd,[Buffer.from("D")]);
cbfs.ftruncateSync(syncFd,3);
cbfs.fsyncSync(syncFd);
cbfs.fdatasyncSync(syncFd);
const syncOut=Buffer.alloc(3);
const syncCount:number=cbfs.readSync(syncFd,syncOut,{position:0,length:1});
if (syncCount!==1 || cbfs.readvSync(syncFd,[syncOut.subarray(1)],1)!==2 ||
    syncOut.toString()!=="ABC") throw Error("sync fd");
cbfs.closeSync(syncFd);
cbfs.unlinkSync(syncDir+"/a");
cbfs.rmSync(syncDir+"/c");
cbfs.rmdirSync(syncDir);
if (!cbfs.existsSync(syncSource) || cbfs.statSync(syncSource).size!==syncBytes.length ||
    syncText!==syncBytes.toString() || !syncNames.includes("demo.ts")) throw Error("typed sync");
await new Promise<void>((resolve,reject)=>cbfs.open("/sd/typed-fd","w+",(err,fd)=>{
    if (err) return reject(err);
    cbfs.write(fd,"東",null,"utf8",(err,n,s)=>{
        if (err || n!==3 || s!=="東") return reject(err || Error("typed write"));
        cbfs.read(fd,Buffer.alloc(3),{position:0},(err,count,buf)=>{
            if (err || count!==3 || buf.toString()!=="東") return reject(err || Error("typed read"));
            cbfs.close(fd,e=>e ? reject(e) : resolve());
        });
    });
}));
const typedAppend = await fs.open("/sd/position.txt","a+");
if (await typedAppend.readFile("utf8") !== "1") throw Error("typed append view");
await typedAppend.appendFile("2");
await fs.appendFile(typedAppend,"3");
await typedAppend.close();
const typedNumeric = await fs.open("/sd/position.txt",fileFlags.O_RDWR | fs.constants.O_CREAT | fileFlags.O_APPEND);
await typedNumeric.close();
if (await fs.readFile("/sd/position.txt","utf8") !== "123") throw Error("typed append");
await fs.truncate("/sd/position.txt",2);
const typedResize = await fs.open("/sd/position.txt","r+");
await typedResize.truncate(1);
await typedResize.close();
if (await fs.readFile("/sd/position.txt","utf8") !== "1") throw Error("typed truncate");
import {copyFile as copyCallback} from "node:fs";
await fs.copyFile("/sd/position.txt","/sd/typed-copy",fileFlags.COPYFILE_EXCL);
await new Promise<void>((resolve,reject)=>copyCallback("/sd/typed-copy","/sd/position.txt",err=>err?reject(err):resolve()));
if (await fs.readFile("/sd/position.txt","utf8") !== "1") throw Error("typed copy");
await fs.unlink("/sd/typed-copy");
import {appendFile as appendCallback} from "node:fs";
async function* encodedParts() { yield "41"; yield Uint8Array.of(66); }
await fs.writeFile("/sd/typed-codec",encodedParts(),{flag:"wx",encoding:"hex",signal:new AbortController().signal});
await new Promise<void>((resolve,reject)=>appendCallback("/sd/typed-codec","Qw==","base64",err=>err?reject(err):resolve()));
const encodedResult:string = await fs.readFile("/sd/typed-codec",{encoding:"hex"});
if (encodedResult !== "414243") throw Error("typed file encoding");
const encodedStream = createWriteStream("/sd/typed-codec",{flags:"w+",encoding:"hex"});
const encodedDone = new Promise<void>((resolve,reject)=>{
    encodedStream.on("error",reject);
    encodedStream.write("41");
    encodedStream.setDefaultEncoding("base64").end("Qg==",resolve);
});
await encodedDone;
const decodedBytes:Buffer = await fs.readFile("/sd/typed-codec",{signal:new AbortController().signal});
if (decodedBytes.toString()!=="AB") throw Error("typed stream encoding");
await fs.unlink("/sd/typed-codec");
import {Dir,Dirent} from "node:fs";
import {realpath as realpathCallback} from "node:fs";
const temporary = await fs.mkdtempDisposable("/tmp/typed-",{encoding:"buffer"});
const resolvedName:string = await fs.realpath(temporary.path);
const resolvedBytes:Buffer = await new Promise<Buffer>((resolve,reject) =>
    realpathCallback.native(resolvedName,"buffer",(err,path)=>err?reject(err):resolve(path)));
if (!resolvedBytes.equals(temporary.path)) throw Error("typed realpath");
await temporary[Symbol.asyncDispose]();
const tmpName:string = await fs.mkdtemp("/tmp/tmp-");
await fs.rmdir(tmpName);
{
    await using tempScope = await fs.mkdtempDisposable("/tmp/typed-scope-");
    await using fileScope = await fs.open(tempScope.path+"/data","w");
    await fileScope.writeFile("typed");
}
{
    using syncDir:Dir<Buffer> = cbfs.opendirSync("/sd/scripts/dir-fixture",{encoding:"buffer"});
    const entry:Dirent<Buffer>|null = syncDir.readSync();
    if (!entry || !Buffer.isBuffer(entry.name)) throw Error("typed sync dir");
    syncDir.closeSync();
}
const typedDir:Dir<Buffer> = await fs.opendir("/sd/scripts/dir-fixture",{encoding:"buffer",bufferSize:3});
for await (const item of typedDir) {
    if (!(item instanceof Dirent) || !Buffer.isBuffer(item.name)) throw Error("typed dir");
    break;
}
const list:Dirent[] = await fs.readdir("/sd/scripts",{withFileTypes:true});
if (!list.some(item=>item.isDirectory() && item.name==="dir-fixture")) throw Error("typed readdir");
await fs.cp("/sd/scripts/dir-fixture","/tmp/typed-dir",{
    recursive:true,force:false,filter:async source=>!source.endsWith(".txt") || source.endsWith("item192.txt")
});
if ((await fs.readdir("/tmp/typed-dir")).join()!=="item192.txt") throw Error("typed cp");
await fs.rm("/tmp/typed-dir",{recursive:true,force:true,maxRetries:1,retryDelay:5});
import {join} from 'path';
import posix from 'node:path/posix';
const dir: string = posix.toNamespacedPath(posix.parse("//x").dir);
if (dir !== "/") throw Error("typed posix");
import os from 'os';
import {TextDecoder} from 'util';
import {File as BinaryFile,Blob as BinaryBlob} from "node:buffer";
const form=new FormData();
form.append("field","日本");
form.set("file",new BinaryBlob(["123"]),"a.txt");
const posted=new Request("http://localhost/",{method:"POST",body:form});
const entry:FormDataEntryValue|null=(await posted.clone().formData()).get("file");
if (!(entry instanceof BinaryFile) || entry.name!=="a.txt" || await entry.text()!=="123") throw Error("typed form");
import consumers, {text as consumeText} from "node:stream/consumers";
const attachment=new BinaryFile([new BinaryBlob(["hello"]),"!"],"hello.txt",{type:"TEXT/PLAIN"});
const binaryBlob:Blob=await new Response(attachment).blob();
const binaryData:Uint8Array=await consumers.bytes(binaryBlob.stream());
if (await consumeText([binaryData])!=="hello!" || binaryBlob.type!=="text/plain") throw Error("typed consumers");
import {isAscii,isUtf8,atob as decode64} from "node:buffer";
if (decode64(btoa("ÿ"))!=="ÿ" || new DOMException("", "AbortError").code!==DOMException.ABORT_ERR) throw Error("typed base64");
if (!isAscii(new Uint16Array(2)) || !isUtf8(Buffer.from("日本")) || isUtf8(Uint8Array.of(255)))
    throw Error("typed buffer checks");
const signal: EventTarget = AbortSignal.abort('typed');
const event = new CustomEvent<number>('typed', {detail: 42});
let detail: number = 0;
signal.addEventListener('typed', () => { detail = event.detail; }, {once:true});
if (!signal.dispatchEvent(event) || detail !== 42) throw Error('typed event');
const file = join(os.tmpdir(), 'typed');
type Row = {value:number};
let writtenRows=0;
const channel=new Duplex<Row,number>({
    objectMode:true,allowHalfOpen:false,
    read(size){ this.push(42); this.push(null); },
    write(row,encoding,done){ writtenRows+=row.value;done(); }
});
const pushed = new Readable<number>({objectMode:true,highWaterMark:1,read(size){
    if (size!==1 || this.push(42)) throw Error("typed push pressure");
    this.push(null);
}});
for await (const value of pushed.iterator({destroyOnReturn:false}))
    if (value!==42 || pushed.readableLength) throw Error("typed push result");
if (!pushed.readableEnded || pushed.readable) throw Error("typed push EOF");
const channelDone=finished(channel,{readable:true,writable:true});
const manualInput=Readable.from([1,2,3]);
import {getDefaultHighWaterMark,setDefaultHighWaterMark,isReadable,isWritable,isErrored} from "node:stream";
setDefaultHighWaterMark(true,getDefaultHighWaterMark(true));
let batchTotal=0;
const typedBatch=new Writable<number>({objectMode:true,writev(entries,done){
    for (const item of entries) batchTotal+=item.chunk;
    done();
}});
if (!isReadable(manualInput) || !isWritable(typedBatch) || Readable.isDisturbed(manualInput))
    throw Error("typed state");
typedBatch.cork();
typedBatch.write(20);
typedBatch.write(22);
typedBatch.uncork();
typedBatch.end();
await finished(typedBatch);
if (isErrored(typedBatch) || typedBatch.writableCorked || batchTotal!==42) throw Error("typed writev");
const canPrepend:boolean=manualInput.unshift(0);
if (manualInput.read()!==0) throw Error("typed unshift");
import {createInterface as newLines} from "node:readline/promises";
import {stdin,stdout} from "node:process";
import callbackLines from "readline";
{
    await using file=await fs.open("/tmp/typed-lines","w+");
    await file.writeFile("one\\r\\ntwo");
    const lines:import("node:readline").Interface=file.readLines({start:0,autoClose:false,highWaterMark:1});
    const values:string[]=[];
    for await (const value of lines) values.push(value);
    if (values.join(",")!=="one,two") throw Error("typed lines");
}
const typedLines=newLines({input:new PassThrough(),output:stdout});
const linePromise:Promise<string>=typedLines.question("");
typedLines.write("answer\\n");
if (await linePromise!=="answer") throw Error("typed answer");
typedLines.close();
const cliReader=callbackLines.createInterface({input:stdin,terminal:false});
cliReader.close();
if (!stdin.isPaused()) throw Error("typed stdin");
const textSource=Readable.from([Buffer.from("東")],{objectMode:false,encoding:"utf-8"});
if (textSource.setEncoding("utf8").readableEncoding!=="utf8") throw Error("typed decoder");
const character:string|null=textSource.read(1);
if (character!=="東") throw Error("typed character");
const firstNumber:number|null=manualInput.read(1);
if (firstNumber!==1) throw Error("typed manual read");
manualInput.on("readable",()=>{while (manualInput.read()!==null) {}});
await finished(manualInput);
channel.write({value:3});
for await (const answer of channel.iterator({destroyOnReturn:false}))
    if (answer!==42) throw Error("typed duplex read");
await channelDone;
if (writtenRows!==3 || channel.writable) throw Error("typed duplex write");
const rows = Readable.from([{value:20},{value:22}]);
const mappedRows:number[]=await Readable.from([{value:20},{value:22}])
    .map(async (row,{signal})=>signal.aborted ? 0 : row.value,{concurrency:2,highWaterMark:1})
    .filter(n=>n>0).flatMap(n=>[n]).drop(0).take(2).toArray();
const operatorSum:number=await Readable.from(mappedRows).reduce((sum,n)=>sum+n,0);
if (operatorSum!==42) throw Error("typed stream operators");
let resumeRows: (()=>void)|undefined;
const valuesOnly = new Transform<Row,number>({
    objectMode:true,readableHighWaterMark:1,
    read(size) {
        if (size!==1 || this.readableLength!==0) throw Error("typed demand");
        resumeRows?.();
    },
    transform(row,enc,done){
        resumeRows=()=>done(null,1);
        const more:boolean=this.push(row.value-1);
        if (more) throw Error("typed readable pressure");
    }
});
let totalRows = 0;
let objectCount = 0;
const objects = new Writable<number>({
    objectMode:true,highWaterMark:1,write(value,enc,done){
        if (this.writableLength!==1) throw Error("typed writable pressure");
        totalRows+=value;
        objectCount++;
        done();
    }
});
const consumed = finished(objects);
rows.pipe(new PassThrough<Row>({objectMode:true})).pipe(valuesOnly).pipe(objects);
await consumed;
if (objectCount!==4 || totalRows!==42 || !objects.writableObjectMode || !rows.readableObjectMode)
    throw Error("typed objects");
const passthrough = new PassThrough({highWaterMark:1});
const pipeTarget = createWriteStream(file);
const published = finished(pipeTarget);
const piped = Readable.from(["one","two"]);
piped.pipe(passthrough,{end:true}).pipe(pipeTarget);
await published;
piped.unpipe(passthrough);
if (passthrough.writableNeedDrain || !passthrough.readableEnded) throw Error("typed pipe");
const raw: Uint8Array = await new Response("42").bytes();
if (await new Response(raw).json() !== 42) throw Error("typed response");
const responseInit:ResponseInit={status:201};
const typedResponse=Response.json({ok:true},responseInit);
const responseType:ResponseType=typedResponse.type;
if(responseType!=="default" || !(await typedResponse.clone().json()).ok ||
    Response.redirect("https://example.org/").status!==302 || Response.error().body!==null)
    throw Error("typed response helpers");
await typedResponse.bytes();
const compressed: Buffer = gzipSync('42');
await pipeline(Readable.from([compressed]),createGunzip(),new PassThrough(),createWriteStream(file));
const n: number = Number(new TextDecoder().decode(await fs.readFile(file)));
const fileBlob:Blob=await cbfs.openAsBlob(file,{type:"text/plain"});
if(await fileBlob.slice(1).text()!=="2")throw Error("typed file blob");
const src = createReadStream(file,{start:0,end:1,highWaterMark:1});
const streamHandle=await fs.open(file);
const positionedStream=streamHandle.createReadStream({autoClose:false,start:1,end:1});
if ((await positionedStream.toArray()).join("")!=="2") throw Error("typed handle stream");
const sharedStream=createReadStream(null,{fd:streamHandle.fd,autoClose:false,end:0});
if ((await sharedStream.toArray()).join("")!=="4") throw Error("typed shared cursor");
const fileWeb:ReadableStream<Uint8Array>=streamHandle.readableWebStream({type:"bytes",autoClose:true});
if(await new Response(fileWeb).text()!=="2") throw Error("typed file web stream");
await streamHandle.close();
const outputHandle=await fs.open(file+".handle","w+");
const capacity:import("node:fs").BigIntStatsFs=await fs.statfs("/sd",{bigint:true});
const space:import("node:fs").StatsFs=cbfs.statfsSync("/sd");
if (capacity.blocks!==BigInt(space.blocks) || capacity.frsize<=0n) throw Error("typed statfs");
await new Promise<void>((resolve,reject)=>cbfs.statfs("/tmp",{bigint:true},(e,info)=>{
    if (e || info.bsize!==1n) reject(e || Error("statfs callback")); else resolve();
}));
const statSize:bigint=(await outputHandle.stat({bigint:true})).size;
const statTime:bigint=cbfs.fstatSync(outputHandle.fd,{bigint:true}).mtimeNs;
if (statSize!==0n || statTime<0n || !(cbfs.fstatSync(outputHandle.fd) instanceof cbfs.Stats))
    throw Error("typed fstat");
await new Promise<void>((resolve,reject)=>cbfs.fstat(outputHandle.fd,(e,info)=>{
    if (e || !info.isFile() || info.isSocket()) reject(e || Error("typed stat callback"));
    else resolve();
}));
const ownedWriter=outputHandle.createWriteStream({autoClose:false,flush:true});
ownedWriter.end("12");
await finished(ownedWriter);
const attachedWriter=createWriteStream(null,{fd:outputHandle.fd,start:0});
attachedWriter.end("4");
await finished(attachedWriter);
if (attachedWriter.bytesWritten!==1 || await fs.readFile(file+".handle","utf8")!=="42")
    throw Error("typed handle writer");
const control = new AbortController();
const copy = createWriteStream(file+".copy",{signal:control.signal});
await pipeline(addAbortSignal(control.signal,src),copy,{signal:control.signal,end:false});
const saved = finished(copy,{signal:control.signal});
copy.end();
await saved;
if (!src.closed || src.bytesRead !== 2 || await fs.readFile(file+".copy","utf8") !== "42")
    throw Error("typed file stream");
console.log('emitted', n);
""")
    extra = []
    if args.typescript:
        extra = ["--extra", f"{build / 'tools/typescript'}=tools/typescript"]
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card, "--extra", "lib/node/sd=tools/node",
                    "--extra", f"{files}=scripts", *extra], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial node /sd/scripts/demo.js test\n",
        "wait order micro,esm,first,tick,job,inner,later,second 2 42 arm64 test",
        r"sleep 0.2; serial node /sd/scripts/entry.cjs\n; " +
        ("wait npm-ms-ok; " if args.ms else "") + "wait commonjs-ok",
        r"sleep 0.2; serial node /sd/scripts/interop.mjs\n; wait interop-ok" +
        ("; wait ms-cache-ok" if args.ms else ""),
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/web.mjs\n; wait web-streams-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/adapters.mjs\n; wait adapters-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/webpipe.mjs\n; wait web-pipeline-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/codecs.mjs\n; wait web-codecs-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/iterators.mjs\n; wait iterators-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/response.mjs\n; wait response-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/file-blob.mjs\n; wait file-blob-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/agent-queue.mjs\n; wait agent-queue-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/console.mjs\n; wait console-ok 42",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/context.mjs\n; wait async-context-ok",
        r"sleep 0.2; serial node /sd/scripts/builtin.js\n; wait builtins-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/perf.js\n; wait perf-ok",
        r"sleep 0.2; serial node --memory-limit-mib=4 /sd/scripts/assert.mjs\n; wait assert-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/timers.mjs\n; wait timer-handles-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/numbers.js\n; wait buffer-numbers-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/text.mjs\n; wait byte-text-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/consumers.mjs\n; wait consumers-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/transform.js\n; wait transform-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/readable.js\n; wait readable-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/unshift.mjs\n; wait unshift-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/cork.mjs\n; wait cork-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/writer.mjs\n; wait writer-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/stat.mjs\n; wait stat-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/operators.mjs\n; wait operators-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/file-lines.mjs\n; wait file-lines-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/lines.mjs\n; wait readline-ok",
        r"sleep 0.2; serial node /sd/scripts/question.mjs\n; wait input-first; wait input-timer; serial blue\n; wait input-second; serial green\n; wait input-done blue green",
        r"sleep 0.2; serial node /sd/scripts/stdin.mjs eof\n; wait read-until eof; serial tail; serialhex 04; wait line-value tail; wait stdin-ended",
        r"sleep 0.2; serial node /sd/scripts/stdin.mjs interrupt\n; wait read-until interrupt; serialhex 03; sleep 0.3",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/fd.mjs\n; wait fd-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/sync.mjs\n; wait sync-fs-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/args.mjs -vtfirst --tag second item\n; wait args-ok",
        r"""sleep 0.2; serial node -e 'import {parseArgs} from "util"\x3b console.log("eval-args",parseArgs({strict:false}).positionals.join())' one two\n; wait eval-args one,two""",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/dir.js\n; wait dir-ok 193",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/reader.js\n; wait reader-ok",
        r"sleep 0.2; serial node --memory-limit-mib=2 /sd/scripts/json-oom.js\n; wait json-oom-ok",
        r"sleep 0.2; serial node /sd/scripts/error.js\n; wait unhandled-demo",
        r"sleep 0.2; serial node /sd/scripts/pending.js\n; wait unsettled top-level await",
        r"sleep 0.2; serial node /sd/scripts/lifecycle.js\n; wait lifecycle-ok 3",
        r"sleep 0.2; serial node /sd/scripts/exit.cjs\n; wait explicit-exit 7",
        r"sleep 0.2; serial node /sd/scripts/wait.js\n; wait timer-ready; sleep 0.2; serialhex 03",
        r"sleep 0.3; serial node /sd/scripts/cancel.js\n; wait write-ready; serialhex 03",
        r"sleep 0.5; serial node /sd/scripts/halt.js\n; wait download-ready; serialhex 03",
        r"sleep 0.5; serial node /sd/scripts/halt.js exit\n; wait download-exit 9",
        r"sleep 0.5; serial node /sd/scripts/check.js\n; wait snapshot-ok",
        r"sleep 0.3; serial node /sd/scripts/loop.js\n; wait loop-ready; sleep 0.2; serialhex 03",
        r"sleep 0.3; serial node /sd/scripts/tick-loop.js\n; wait ticks-ready; sleep 0.2; serialhex 03",
        r"sleep 0.3; serial node /sd/scripts/tick-error.js\n; wait node: Error: tick-failure",
        r"sleep 0.2; serial node /sd/scripts/micro-error.js\n; wait node: Error: micro-failure",
        r"sleep 0.3; serial node /sd/scripts/memory.js\n; wait buffers 128",
        r"sleep 0.2; serial node --memory-limit-mib=32 /sd/scripts/oom.js\n; wait out of memory",
        r"sleep 0.2; serial node /sd/scripts/oom.js\n; wait large-ok 48",
        r"""sleep 0.3; serial node -e 'console.log(7*13,process.arch)'\n; wait 91 arm64""",
    ]
    if args.typescript:
        steps += [r"sleep 0.2; serial tsc /sd/scripts/demo.ts /sd/out.js\n; wait JavaScript saved",
                  r"sleep 0.2; serial node /sd/out.js\n; wait emitted 42; wait typed-exit 0"]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "110" if args.typescript else "55",
                             "--run", "; ".join(steps + ["sleep 0.4"])],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(result.stdout.decode(errors="replace"))
    result.check_returncode()
    assert b"forbidden-" not in result.stdout
    if args.trace:
        remaining = re.findall(rb"released_remaining=(\d+)", result.stdout)
        launches = sum(step.count("serial node ") for step in steps)
        assert remaining == [b"0"] * launches, remaining
        handles = re.findall(rb"active_after_close=(\d+)", result.stdout)
        assert handles == [b"0"] * len(remaining), handles
    print("Verified CommonJS, ESM, tick and timer order, cancellation, rejection handling, exit and VM restart")
