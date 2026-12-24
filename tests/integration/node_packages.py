"""Shared Node package fixtures for both guest runtimes."""


def packages(files):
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
