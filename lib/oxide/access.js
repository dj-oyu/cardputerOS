// The build emits a literal require() for each public builtin. esbuild
// caches each initializer and aliases share the same default export.
const loaders = Object.create(null);
__OXIDE_BUILTINS__
export function access(op, name) {
    if (op === undefined) return Object.keys(loaders);
    if (op === 3) return loaders[name]?.();
    if (typeof name !== "string" || name.includes("\0")) throw TypeError("Invalid module path");
    const fs = require("./fs-sync.js").default;
    let stat;
    try { stat = fs.statSync(name); }
    catch (error) { if (op === 0) return 0; throw error; }
    if (op === 0) return stat.isDirectory() ? 2 : 1;
    if (!stat.isFile() || stat.size > 1048576) throw ReferenceError("Cannot read "+name);
    let text = fs.readFileSync(name, "utf8").replace(/^\uFEFF/,"");
    if (op === 1) return JSON.parse(text);
    if (op !== 2) throw TypeError("Invalid module operation");
    if (text.startsWith("#!")) text = "//" + text.slice(2);
    return new Function("exports","require","module","__filename","__dirname",text);
}
