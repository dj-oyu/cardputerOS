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


// Adapted from Node.js internal/fs/promises. The VFS has no symlinks.
// All existence checks and exclusive directory creation use the FS worker.
import {resolve} from "node:path";
import {fileURLToPath} from "node:url";
import {rm} from "node:fs/promises";
import {encoded} from "./dir.js";

// Node internal/fs/utils StatFs. Neither backend has an inode quota or
// reserves free blocks for privileged writers.
class StatFs {
    constructor(type, bsize, frsize, blocks, bfree, bavail, files, ffree) {
        this.type = type;
        this.bsize = bsize;
        this.frsize = frsize;
        this.blocks = blocks;
        this.bfree = bfree;
        this.bavail = bavail;
        this.files = files;
        this.ffree = ffree;
    }
}
// The shell normalizes away trailing slashes and '..' before VFS lookup.
// Only these cases need additional directory checks.
export function volumeChecks(input) {
    const path=local(input);
    if (!path) throw fail("ENOENT",-2,"statfs",path);
    return {path,dirs:volumeDirs(path)};
}
function* volumeDirs(path) {
    yield* parentPaths(path);
    if (/\/\.?$/.test(path)) yield path;
}
export function checkDir(result,path) {
    if (!result[1]) throw fail("ENOTDIR",-20,"statfs",path);
}
export function volumeStats(values,bigint) {
    const [type,size,total,free] = bigint ? values.map(BigInt) : values;
    const zero = bigint ? 0n : 0;
    return new StatFs(type,size,size,total,free,free,zero,zero);
}

function fail(code, errno, syscall, path) {
    return Object.assign(Error(code + ": " + syscall + " " + path),{code,errno,syscall,path});
}

export function local(input) {
    const path = typeof input === "string" ? input : fileURLToPath(input);
    if (/[\0\\]/.test(path))
        throw Object.assign(new TypeError("Invalid VFS path"),{code:"ERR_INVALID_ARG_VALUE"});
    return path;
}

// Validate components that would otherwise be silently removed by resolve().
export function* parentPaths(path) {
    const dots = /(?:^|\/)\.\.(?=\/|$)/g;
    for (let match; (match = dots.exec(path));) {
        const parent = path.slice(0,match.index);
        if (parent) yield parent;
    }
}
async function parents(call, path, syscall) {
    for (const parent of parentPaths(path)) {
        if (!(await call(7,syscall,parent))[1])
            throw fail("ENOTDIR",-20,syscall,path);
    }
}

export function resolved(path,dir,encoding) {
    if (!dir && /\/\.?$/.test(path)) throw fail("ENOTDIR",-20,"realpath",path);
    return encoded(resolve(path),encoding);
}
export async function realpath(call, input, encoding) {
    const path = local(input);
    if (!path) throw fail("ENOENT",-2,"realpath",path);
    try {
        await parents(call,path,"realpath");
        const [,dir] = await call(7,"realpath",path);
        return resolved(path,dir,encoding);
    } catch (e) {
        if (e.syscall === "realpath") e.path = path;
        throw e;
    }
}

function disposable(path, fullPath) {
    const remove = async () => {
        await rm(fullPath,{recursive:true,maxRetries:0,retryDelay:0});
    };
    return {__proto__:null, path, remove, async [Symbol.asyncDispose]() { await remove(); }};
}

const alphabet = "abcdefghijklmnopqrstuvwxyz234567";
export async function mkdtemp(call, input, encoding, autoRemove) {
    const prefix = local(input);
    await parents(call,prefix,"mkdtemp");
    const bytes = new Uint8Array(6);
    for (let attempt = 0; attempt < 128; ++attempt) {
        crypto.getRandomValues(bytes);
        let name = prefix;
        for (const byte of bytes) name += alphabet[byte & 31];
        // Prepare the result before mkdir, including any encoding conversion.
        // Capture the original path for cleanup even if the caller edits .path.
        const path = encoded(name,encoding);
        const result = autoRemove ? disposable(path,resolve(name)) : path;
        try {
            await call(4,"mkdtemp",name);
            return result;
        } catch (e) {
            if (e.code !== "EEXIST") throw e;
        }
    }
    throw fail("EEXIST",-17,"mkdtemp",prefix+"XXXXXX");
}
