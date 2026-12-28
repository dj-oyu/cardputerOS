// Copyright Joyent, Inc. and other Node contributors.
//
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the
// "Software"), to deal in the Software without restriction, including
// without limitation the rights to use, copy, modify, merge, publish,
// distribute, sublicense, and/or sell copies of the Software, and to permit
// persons to whom the Software is furnished to do so, subject to the
// following conditions:
//
// The above copyright notice and this permission notice shall be included
// in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
// OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
// MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN
// NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
// DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
// OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
// USE OR OTHER DEALINGS IN THE SOFTWARE.

// Adapted from Node's CommonJS loader. The QuickJS context owns this
// cache. Only synchronous module reads go through import.meta.access.
import path from "node:path";
import {getBuiltinModule} from "node:process";
import {fileURLToPath} from "node:url";
import {resolveSync} from "./resolve.js";

const access = import.meta.access;
export const builtinModules = Object.freeze(access());
const names = new Set(builtinModules);
const relativeResolveCache = new Map();
let main;
const packages = new Map();
function readPackage(file) {
    if (packages.has(file)) return packages.get(file);
    if (access(0,file) !== 1) return;
    let pkg;
    try { pkg = access(1,file); }
    catch (e) {
        if (e instanceof SyntaxError) e.code = "ERR_INVALID_PACKAGE_CONFIG";
        throw e;
    }
    const {name,main,type,exports,imports} = pkg ?? {};
    const config = {name,main,type,exports,imports,pjsonPath:file};
    packages.set(file,config);
    return config;
}
function packageScope(filename) {
    let dir = path.dirname(filename);
    while (dir !== "/" && path.basename(dir) !== "node_modules") {
        const config = readPackage(path.join(dir,"package.json"));
        if (config) return config;
        dir = path.dirname(dir);
    }
}

function builtin(id) { return id.startsWith("node:") ? id.slice(5) : id; }
export function isBuiltin(id) {
    return typeof id === "string" && names.has(builtin(id));
}
function resolve(request, parent) {
    if (typeof request !== "string" || !request || request.includes("\0"))
        throw new TypeError("Invalid module name");
    if (isBuiltin(request)) return request;
    if (request.startsWith("node:"))
        throw Object.assign(Error("Unknown builtin "+request), {code:"ERR_UNKNOWN_BUILTIN_MODULE"});
    return resolveSync(request, parent.filename, p=>access(0,p), readPackage,
        packageScope, isBuiltin);
}

function makeRequireFunction(parent) {
    function require(id) { return Module._load(id,parent,false); }
    require.resolve = request => resolve(request,parent);
    require.cache = Module._cache;
    Object.defineProperty(require, "main", {get:()=>main});
    return require;
}
function updateChildren(parent, child) {
    if (parent && !parent.children.includes(child)) parent.children.push(child);
}
export class Module {
    static _cache = Object.create(null);
    constructor(filename, parent = null) {
        this.id = this.filename = filename;
        this.path = path.dirname(filename);
        this.parent = parent;
        this.children = [];
        this.loaded = false;
        this.exports = {};
        this.require = makeRequireFunction(this);
    }
    load(filename) {
        if (filename.endsWith(".json")) this.exports = access(1,filename);
        else {
            if (filename.endsWith(".mjs") || filename.endsWith(".node") ||
                (filename.endsWith(".js") && packageScope(filename)?.type === "module"))
                throw Object.assign(Error("Unsupported require: "+filename),
                    {code:filename.endsWith(".node") ? "ERR_DLOPEN_FAILED" : "ERR_REQUIRE_ESM"});
            const wrapper = access(2,filename);
            wrapper.call(this.exports,this.exports,this.require,this,filename,this.path);
        }
        this.loaded = true;
    }
    static _load(request, parent, isMain) {
        if (isBuiltin(request)) return getBuiltinModule(request);
        let byDir = parent && relativeResolveCache.get(parent.path);
        if (parent && !byDir) relativeResolveCache.set(parent.path,byDir=new Map());
        let filename = byDir?.get(request);
        if (!filename || !Module._cache[filename])
            filename = isMain ? request : resolve(request,parent);
        if (isBuiltin(filename)) return Module._load(filename,parent,false);
        const cachedModule = Module._cache[filename];
        if (cachedModule !== undefined) {
            updateChildren(parent,cachedModule);
            return cachedModule.exports;
        }
        const module = new Module(filename,parent);
        if (isMain) { main = module; module.id = "."; }
        updateChildren(parent,module);
        // Cache before evaluation so cycles see the partial exports object.
        Module._cache[filename] = module;
        byDir?.set(request,filename);
        let threw = true;
        try {
            module.load(filename);
            threw = false;
        } finally {
            if (threw) {
                delete Module._cache[filename];
                byDir?.delete(request);
                const index = parent?.children.indexOf(module);
                if (index >= 0) parent.children.splice(index,1);
                if (main === module) main = undefined;
            }
        }
        return module.exports;
    }
}
export function createRequire(filename) {
    if (filename instanceof URL || (typeof filename==="string" && filename.startsWith("file:")))
        filename = fileURLToPath(filename);
    if (!path.isAbsolute(filename)) throw new TypeError("Expected an absolute file path");
    return new Module(filename.endsWith("/") ? filename+"index.js" : filename).require;
}
export function loadCommonJS(filename,isMain) {
    return Module._load(filename, isMain ? null : new Module(filename), isMain);
}
Object.assign(Module, {Module,createRequire,builtinModules,isBuiltin});
const importConditions = new Set(["node","import"]);
Object.defineProperty(Module, "_resolveImport", {value(request, base) {
    const file = resolveSync(request,base,p=>access(0,p),readPackage,packageScope,
        isBuiltin,importConditions);
    if (isBuiltin(file)) return "node:" + builtin(file);
    if (file.endsWith(".js") && packageScope(file)?.type !== "module")
        return "cjs:" + file;
    return file;
}});
export default Module;
