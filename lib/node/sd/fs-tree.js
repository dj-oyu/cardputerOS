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

// Adapted from Node.js v26.15.1 internal/fs/cp/cp and internal/fs/rimraf.
// No links or inode numbers on this VFS. Each await submits at most one
// operation to the shared worker, including a staged copy for each file.
import {join,resolve,dirname} from "node:path";
import {stat,mkdir,opendir,readdir,copyFile,constants,rmdir,unlink} from "node:fs/promises";
import {validateObject,validateInteger,validateBoolean,validateFunction} from "./validators.js";

function failure(code,syscall,path,dest) {
    return Object.assign(Error(code+": "+syscall+" "+path),{code,syscall,path,dest});
}
export function pathKey(path,syscall) {
    if (typeof path!=="string" || !path || /[\0\\]/.test(path))
        throw failure("EINVAL",syscall,path);
    const key = resolve(path);
    // FAT folds case, trims dots/spaces and exposes short aliases. Do not
    // let a second spelling bypass the descendant check.
    if (key==="/sd" || key.startsWith("/sd/")) {
        if (key.split("/").some(part=>/[. ]$/.test(part)))
            throw failure("EINVAL",syscall,path);
        return key.toUpperCase();
    }
    return key;
}
async function exists(path) {
    try { return await stat(path); }
    catch (e) { if (e.code!=="ENOENT") throw e; }
}
async function checkSpelling(path) {
    const absolute = resolve(path);
    if (!absolute.startsWith("/sd/")) return;
    let parent = "/sd";
    for (const part of absolute.slice(4).split("/")) {
        const next = join(parent,part);
        if (!await exists(next)) break;
        const dir = await opendir(parent);
        let found = false;
        for await (const entry of dir) {
            if (entry.name.toUpperCase()===part.toUpperCase()) {
                found = true;
                break;
            }
        }
        if (!found) throw failure("ERR_FS_CP_EINVAL","cp",path);
        parent = next;
    }
}
async function checkPaths(src,dest,opts) {
    if (opts.filter && !(await opts.filter(src,dest))) return;
    const from = pathKey(src,"cp"), to = pathKey(dest,"cp");
    const source = await stat(src);
    if (from===to || (source.isDirectory() && (from==="/" || to.startsWith(from+"/"))))
        throw failure("ERR_FS_CP_EINVAL","cp",src,dest);
    const target = await exists(dest);
    if (target && source.isDirectory()!==target.isDirectory())
        throw failure(source.isDirectory() ? "ERR_FS_CP_DIR_TO_NON_DIR" :
            "ERR_FS_CP_NON_DIR_TO_DIR","cp",src,dest);
    if (source.isDirectory() && !opts.recursive) throw failure("ERR_FS_EISDIR","cp",src,dest);
    if (target && !opts.force && opts.errorOnExist)
        throw failure("ERR_FS_CP_EEXIST","cp",src,dest);
    return {source,target};
}
export async function cp(src,dest,options={}) {
    validateObject(options,"options");
    const opts = {force:true,recursive:false,errorOnExist:false,mode:0,...options};
    for (const key of ["force","recursive","errorOnExist","dereference","verbatimSymlinks","preserveTimestamps"])
        if (opts[key]!==undefined) validateBoolean(opts[key],"options."+key);
    if (opts.filter!==undefined) validateFunction(opts.filter,"options.filter");
    validateInteger(opts.mode,"options.mode",0);
    if (opts.mode>7) throw Object.assign(RangeError("mode"),{code:"ERR_OUT_OF_RANGE"});
    if (opts.preserveTimestamps || (opts.mode & constants.COPYFILE_FICLONE_FORCE))
        throw failure("ENOTSUP","cp",src,dest);
    const pending = [];
    async function visit(from,to,root) {
        const info = await checkPaths(from,to,opts);
        if (!info) return;
        if (root) {
            await checkSpelling(from);
            await checkSpelling(to);
            if (!info.target) await mkdir(dirname(to),{recursive:true});
        }
        if (info.source.isDirectory()) {
            if (!info.target) await mkdir(to);
            pending.push([from,to]);
        } else if (!info.target || opts.force) {
            // Never unlink the old file before the staged replacement.
            const mode = opts.force ? opts.mode : opts.mode | constants.COPYFILE_EXCL;
            try { await copyFile(from,to,mode); }
            catch (e) {
                if (e.code!=="EEXIST" || opts.force) throw e;
                if (opts.errorOnExist) throw failure("ERR_FS_CP_EEXIST","cp",from,to);
            }
        }
    }
    await visit(src,dest,true);
    while (pending.length) {
        const [from,to] = pending.pop();
        const dir = await opendir(from);
        for await (const {name} of dir)
            await visit(join(from,name),join(to,name),false);
    }
}

const retryCodes = new Set(["EBUSY","EMFILE","ENFILE","ENOTEMPTY","EPERM"]);
export async function remove(path,options) {
    const {force=false,maxRetries=0,retryDelay=100} = options;
    validateBoolean(force,"options.force");
    validateInteger(maxRetries,"options.maxRetries",0);
    validateInteger(retryDelay,"options.retryDelay",0);
    if (pathKey(path,"rm")==="/") throw failure("EPERM","rm",path);
    async function rimraf(current,root) {
        for (let retries=0;;retries++) {
            try {
                const info = await stat(current);
                if (!info.isDirectory()) return await unlink(current);
                // Try the native operation first. It rejects mount points
                // and the VFS root with EPERM before we visit any children.
                try { return await rmdir(current); }
                catch (e) { if (e.code!=="EBUSY") throw e; }
                // Close the directory before modifying it. RAM directory
                // indices can change after unlink.
                const names = await readdir(current);
                for (const name of names) await rimraf(join(current,name),false);
                return await rmdir(current);
            } catch (err) {
                if (err.code==="ENOENT" && (!root || force)) return;
                if (!retryCodes.has(err.code) || retries>=maxRetries) throw err;
                await new Promise(ok=>setTimeout(ok,(retries+1)*retryDelay));
            }
        }
    }
    return rimraf(path,true);
}
