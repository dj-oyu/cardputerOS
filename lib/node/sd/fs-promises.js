import {FileHandle, constants, stringToFlags, truncateLength, fileOptions,
        checkAborted, isCustomIterable, readFileHandle} from "./file-handle.js";
import {validateInteger,validateAbortSignal,validateBoolean,validateObject} from "./validators.js";
import {addAbortListener} from "node:events";
import {openDirectory,collectDirectory,pathEncoding} from "./dir.js";
export {constants};
const submit = globalThis.__nodeFS;
const syncSubmit = globalThis.__nodeFSSync;
delete globalThis.__nodeFSSync;
const pack = globalThis.__nodePack;
delete globalThis.__nodePack;
delete globalThis.__nodeFS;
const errors = {1:"EPERM", 2:"ENOENT", 5:"EIO", 11:"EAGAIN", 12:"ENOMEM", 16:"EBUSY",
    17:"EEXIST", 19:"ENODEV", 20:"ENOTDIR", 21:"EISDIR", 22:"EINVAL", 28:"ENOSPC",
    38:"ENOSYS", 125:"ECANCELED"};

function failure(errno,syscall,path) {
    if (typeof errno !== "number") throw errno;
    const code = errors[-errno] || "EIO";
    throw Object.assign(new Error(code + ": " + syscall + " " + path),
                        {code, errno, syscall, path});
}
export function syncCall(op,syscall,path,extra,offset) {
    const value=syncSubmit(op,path,extra,offset);
    if (typeof value==="number" && value<0) failure(value,syscall,path);
    return value;
}
async function call(op, syscall, path, extra, offset) {
    try {
        const value = await submit(op, path, extra, offset);
        if (typeof value === "number" && value < 0) throw value;
        return value;
    } catch (errno) {
        failure(errno,syscall,path);
    }
}
export async function readFile(path, options) {
    if (path instanceof FileHandle) return path.readFile(options);
    const opts = fileOptions(options);
    if (!opts.signal) {
        if (!opts.encoding) return Object.setPrototypeOf(await call(0,"readFile",path),Buffer.prototype);
        if (/^utf-?8$/i.test(opts.encoding)) return call(1,"readFile",path);
    }
    const reader = await openReader(path,0);
    try { return await readFileHandle(reader,opts); }
    finally { await reader.close(); }
}
const streams = new Set(), readers = new Set();
function reserve(slots) {
    let slot = 0;
    while (slots.has(slot)) ++slot;
    if (slot >= 8) throw Object.assign(new Error("Too many streams"), {code:"EAGAIN"});
    slots.add(slot);
    return slot;
}
async function readChunk(op, path, slot, n, position) {
    try {
        const chunk = await call(op,"read",slot,n,position);
        return Object.setPrototypeOf(chunk,Buffer.prototype);
    } catch (e) {
        if (e?.syscall === "read") e.path = path;
        throw e;
    }
}
export async function openReader(path, start) {
    const slot = reserve(readers);
    try { await call(16,"open",path,slot,start); }
    catch (err) { readers.delete(slot); throw err; }
    return readerIO(path,slot);
}
function readerIO(path,slot) {
    let closed=false;
    return {
        slot, reader:true, release:()=>readers.delete(slot),
        signature:()=>call(29,"fstat",slot),
        stat:async options=>stats(await call(29,"fstat",slot),options),
        async read(n, position) {
            if (closed) throw Error("File closed");
            return readChunk(17,path,slot,n,position);
        },
        sync:()=>call(22,"fsync",slot),
        async close() {
            if (closed) return;
            closed = true;
            try { await call(18,"close",slot); }
            finally { readers.delete(slot); }
        }
    };
}
async function writeChunks(slot, bytes, sink, position, signal) {
    const size = bytes.length;
    const positioned = position != null && position !== -1;
    if (positioned && position + size > 0xffffffff)
        throw Object.assign(new RangeError("Write exceeds FAT32 file size"),{code:"EFBIG"});
    for (let at=0; at<size; at+=16384) {
        checkAborted(signal);
        if (sink?.destroyed) return;
        if (bytes.length !== size) throw new TypeError("Buffer changed size during write");
        await call(13,"write",slot,bytes.subarray(at,at+16384),positioned ? position+at : undefined);
    }
    return size;
}
export function openDescriptor(path,bits) {
    const reader=bits===constants.O_RDONLY;
    const slots=reader ? readers : streams;
    const slot=reserve(slots);
    try {
        syncCall(reader ? 16 : 12,"open",path,slot,reader ? 0 : bits);
        return new FileHandle(reader ? readerIO(path,slot) : writerIO(path,slot,bits)).fd;
    } catch (err) { slots.delete(slot); throw err; }
}
export async function open(path, flags = "r", mode) {
    if (mode != null) throw new TypeError("No file permissions");
    const bits = stringToFlags(flags);
    if (bits === constants.O_RDONLY) return new FileHandle(await openReader(path,0));
    const slot = reserve(streams);
    try { await call(12,"open",path,slot,bits); }
    catch (err) { streams.delete(slot); throw err; }
    return new FileHandle(writerIO(path,slot,bits));
}
function writerIO(path,slot,bits) {
    const readable = bits & constants.O_RDWR;
    const append = bits & constants.O_APPEND;
    let dirty = bits !== constants.O_RDWR;
    return {
        slot, append, markDirty:()=>{dirty=true;}, release:()=>streams.delete(slot),
        stat:async options=>stats(await call(30,"fstat",slot),options),
        closeOp:commit=>commit && dirty ? (append ? 19 : 14) : 15,
        read:readable ? (n,position)=>readChunk(20,path,slot,n,position) : undefined,
        sync:()=>call(21,"fsync",slot),
        truncate(len) {
            dirty = true;
            return call(23,"ftruncate",slot,len);
        },
        write(bytes,position,signal) {
            if (bytes.length) dirty = true;
            // O_APPEND selects EOF. A positional write still preserves the read cursor.
            return writeChunks(slot,bytes,null,append && position >= 0 && position != null ? 0 : position,signal);
        },
        async streamWrite(entries,position,sink) {
            let total=0,filled=0;
            const positioned=position!=null;
            // Reuse the fetch worker's bounded staging buffer for batches.
            for (const {chunk} of entries) {
                if (sink.destroyed) return 0;
                const size=chunk.length;
                if (size) dirty=true;
                if (positioned || entries.length===1) {
                    const pos=positioned ? (append ? 0 : position+total) : undefined;
                    await writeChunks(slot,chunk,sink,pos);
                } else {
                    for (let at=0;at<size;) {
                        if (sink.destroyed) return 0;
                        if (chunk.length!==size) throw new TypeError("Buffer changed size during write");
                        const next=pack(slot,chunk,at);
                        at+=next-filled;
                        filled=next;
                        if (filled===16384) {
                            await call(13,"write",slot);
                            filled=0;
                        }
                    }
                }
                total+=size;
            }
            if (filled && !sink.destroyed) await call(13,"write",slot);
            return total;
        },
        async close(commit) {
            try { await call(this.closeOp(commit),"close",slot); }
            catch (err) {
                if (commit) await call(15,"discard",slot).catch(()=>{});
                throw err;
            } finally { streams.delete(slot); }
        }
    };
}
// The worker can stage just the retained prefix for a path-based resize.
export async function truncate(path, len = 0) {
    return call(24,"truncate",path,truncateLength(len));
}
export function writeFlags(flag) {
    const bits = stringToFlags(flag);
    if (bits === constants.O_RDONLY)
        throw Object.assign(new Error("File opened read-only"), {code:"EBADF"});
    return bits;
}
async function saveBody(path, body, signal, bits) {
    const append = bits & constants.O_APPEND;
    if (body.used || body[Symbol.for("nodejs.stream.disturbed")]) throw new TypeError("Body already consumed");
    const syscall = append ? "appendFile" : "writeFile";
    const reader = body.getReader();
    const abort = () => reader.cancel(signal.reason).catch(()=>{});
    let slot, opened = false, listener;
    try {
        if (signal) listener = addAbortListener(signal,abort);
        slot = reserve(streams);
        await call(12, syscall, path, slot, bits);
        opened = true;
        let filled = 0;
        for (;;) {
            checkAborted(signal);
            const {value, done} = await reader.read();
            checkAborted(signal);
            if (done) break;
            if (!(value instanceof Uint8Array)) throw new TypeError("Expected byte stream");
            for (let at = 0; at < value.length;) {
                checkAborted(signal);
                const next = pack(slot,value,at);
                at += next - filled;
                filled = next;
                if (filled === 16384) {
                    await call(13, syscall, slot);
                    filled = 0;
                }
            }
        }
        if (filled) await call(13, syscall, slot);
        checkAborted(signal);
        listener?.[Symbol.dispose]();
        listener = undefined;
        await call(append ? 19 : 14, syscall, slot);
        opened = false;
    } catch (e) {
        if (opened) await call(15, "discard", slot).catch(() => {});
        await reader.cancel(e).catch(() => {});
        checkAborted(signal);
        if (e?.syscall === syscall) e.path = path;
        throw e;
    } finally {
        listener?.[Symbol.dispose]();
        streams.delete(slot);
        reader.releaseLock();
    }
}
async function write(append, path, data, options) {
    if (path instanceof FileHandle) return path.writeFile(data,options);
    const {flag, ...opts} = fileOptions(options,append ? "a" : "w");
    const bits = writeFlags(flag);
    append = !!(bits & constants.O_APPEND);
    if (typeof data?.getReader === "function") return saveBody(path,data,opts.signal,bits);
    if (bits !== stringToFlags(append ? "a" : "w") || opts.signal || isCustomIterable(data) ||
        (typeof data === "string" && opts.encoding && !/^utf-?8$/i.test(opts.encoding))) {
        const handle = await open(path,bits);
        try { await handle.writeFile(data,opts); }
        finally { await handle.close(); }
        return;
    }
    if (data instanceof ArrayBuffer) data = new Uint8Array(data);
    else if (ArrayBuffer.isView(data) && !(data instanceof Uint8Array))
        data = new Uint8Array(data.buffer,data.byteOffset,data.byteLength);
    if (typeof data !== "string" && !(data instanceof Uint8Array)) throw new TypeError("Invalid data");
    return call(append ? 3 : 2, append ? "appendFile" : "writeFile", path, data);
}
export const writeFile = (path, data, options) => write(false, path, data, options);
export const appendFile = (path, data, options) => write(true, path, data, options);
export async function mkdir(path, options) {
    if (typeof options === "number" || options?.mode != null) throw new TypeError("No file permissions");
    return call(options?.recursive ? 5 : 4, "mkdir", path);
}
// Snapshot mutable inputs before loading the helpers or submitting a job.
export function pathInput(value) {
    if (Buffer.isBuffer(value)) {
        try { value = new TextDecoder("utf8",{fatal:true,ignoreBOM:true}).decode(value); }
        catch { throw Object.assign(new TypeError("Expected a UTF-8 path"),{code:"ERR_INVALID_ARG_VALUE"}); }
    }
    else if (value instanceof URL) return new URL(value.href);
    if (typeof value !== "string")
        throw Object.assign(new TypeError("Expected string, Buffer or URL"), {code:"ERR_INVALID_ARG_TYPE"});
    if (value.includes("\0"))
        throw Object.assign(new TypeError("Path contains null bytes"), {code:"ERR_INVALID_ARG_VALUE"});
    return value;
}
export async function realpath(path, options) {
    const input = pathInput(path), encoding = pathEncoding(options);
    return (await import("./fs-paths.js")).realpath(call,input,encoding);
}
export async function mkdtemp(prefix, options) {
    const input = pathInput(prefix), encoding = pathEncoding(options);
    return (await import("./fs-paths.js")).mkdtemp(call,input,encoding,false);
}
export async function mkdtempDisposable(prefix, options) {
    const input = pathInput(prefix), encoding = pathEncoding(options);
    return (await import("./fs-paths.js")).mkdtemp(call,input,encoding,true);
}
const directories = new Set();
async function openCursor(path) {
    const slot = reserve(directories);
    try { await call(26,"opendir",path,slot); }
    catch (err) { directories.delete(slot); throw err; }
    return cursor(path,slot);
}
export function openCursorSync(path) {
    const slot = reserve(directories);
    try { syncCall(26,"opendir",path,slot); }
    catch (err) { directories.delete(slot); throw err; }
    return cursor(path,slot);
}
function cursor(path,slot) {
    let opened = true;
    return {
        readSync(size) {
            try { return syncCall(27,"readdir",slot,size); }
            catch (err) { if (err?.syscall==="readdir") err.path=path; throw err; }
        },
        moveSync(next) {
            syncCall(28,"closedir",slot);
            opened = false;
            syncCall(26,"opendir",next,slot);
            path = next;
            opened = true;
        },
        closeSync() {
            try { if (opened) syncCall(28,"closedir",slot); }
            finally { directories.delete(slot); }
        },
        async read(size) {
            try { return await call(27,"readdir",slot,size); }
            catch (err) { if (err?.syscall==="readdir") err.path=path; throw err; }
        },
        async move(next) {
            await call(28,"closedir",slot);
            opened = false;
            await call(26,"opendir",next,slot);
            path = next;
            opened = true;
        },
        async close() {
            try { if (opened) await call(28,"closedir",slot); }
            finally { directories.delete(slot); }
        }
    };
}
export const opendir = (path,options) => openDirectory(path,options,openCursor);
export async function readdir(path,options) {
    if (options == null || options === "utf8")
        return (await call(6,"readdir",path)).sort();
    return collectDirectory(path,options,opendir);
}
export async function statfs(path,options) {
    const input=pathInput(path), bigint=options?.bigint;
    const {volumeChecks,checkDir,volumeStats}=await import("./fs-paths.js");
    const checked=volumeChecks(input);
    for (const dir of checked.dirs) checkDir(await call(7,"statfs",dir),checked.path);
    return volumeStats(await call(31,"statfs",checked.path),bigint);
}
export async function stat(path,options) {
    return stats(await call(7, "stat", path),options);
}
// Node internal/fs/utils StatsBase. These backends contain only regular
// files and directories. Share the predicates across directory scans.
class StatsBase {
    #dir;
    constructor([size,dir,mtimeMs],bigint) {
        this.#dir=dir;
        this.size=bigint ? BigInt(size) : size;
        this.mtimeMs=bigint ? BigInt(mtimeMs) : mtimeMs;
        if (bigint) this.mtimeNs=this.mtimeMs*1000000n;
        this.mtime=new Date(mtimeMs);
    }
    isFile() { return !this.#dir; }
    isDirectory() { return this.#dir; }
    isSymbolicLink() { return false; }
    isBlockDevice() { return false; }
    isCharacterDevice() { return false; }
    isFIFO() { return false; }
    isSocket() { return false; }
}
export class Stats extends StatsBase {}
class BigIntStats extends StatsBase {}
export function stats(raw,options) {
    return options?.bigint ? new BigIntStats(raw,true) : new Stats(raw,false);
}
export const unlink = path => call(8, "unlink", path);
export async function rm(path, options) {
    if (options!==undefined) validateObject(options,"options");
    if (options?.recursive!==undefined) validateBoolean(options.recursive,"options.recursive");
    if (options?.recursive) return (await import("./fs-tree.js")).remove(path,options);
    if (options?.force!==undefined) validateBoolean(options.force,"options.force");
    try { await call(8, "rm", path); }
    catch (e) { if (!options?.force || e.code !== "ENOENT") throw e; }
}
export const rmdir = path => call(9, "rmdir", path);
export async function cp(src,dest,options) {
    return (await import("./fs-tree.js")).cp(src,dest,options);
}
// Node fs/promises.copyFile and internal/fs/utils.getValidMode.
const maxCopyMode = constants.COPYFILE_EXCL | constants.COPYFILE_FICLONE | constants.COPYFILE_FICLONE_FORCE;
export function copyFlags(src, dest, mode) {
    mode ??= 0;
    validateInteger(mode,"mode",0);
    if (mode > maxCopyMode) throw Object.assign(new RangeError("mode"),{code:"ERR_OUT_OF_RANGE"});
    // SD and RAM backends can fall back to a byte copy, but cannot force a reflink.
    if (mode & constants.COPYFILE_FICLONE_FORCE)
        throw Object.assign(Error("ENOTSUP: copyfile"),{code:"ENOTSUP",errno:-95,syscall:"copyfile",path:src,dest});
    return mode & constants.COPYFILE_EXCL;
}
export async function copyFile(src, dest, mode) {
    try { await call(25,"copyfile",src,dest,copyFlags(src,dest,mode)); }
    catch (err) {
        err.dest = dest;
        throw err;
    }
}
export const rename = (from, to) => call(10, "rename", from, to);
export async function access(path, mode = 0) {
    if (mode !== 0) throw new TypeError("Only existence checks supported");
    return call(11, "access", path);
}
export default {constants, open, truncate, cp, copyFile, readFile, writeFile, appendFile, mkdir,
                realpath, mkdtemp, mkdtempDisposable, opendir, readdir, stat, statfs, unlink, rm, rmdir, rename, access};
