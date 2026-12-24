import proc, {getBuiltinModule} from "node:process";
import {createRequire,builtinModules} from "node:module";
const load = createRequire(import.meta.filename);
if (builtinModules.slice().sort().join() !== "__NAMES__") throw Error("builtin inventory");
for (const id of builtinModules) {
    const value = load(id);
    if (!value || value !== load("node:"+id) || value !== getBuiltinModule(id) ||
        value !== proc.getBuiltinModule("node:"+id) || value !== process.getBuiltinModule(id))
        throw Error("builtin identity: "+id);
}
const path: string = process.getBuiltinModule("node:path").join("/sd", "ok");
if (path !== "/sd/ok" || load("path/posix") !== load("path").posix) throw Error("path");
console.log("registry-ok",builtinModules.length);
