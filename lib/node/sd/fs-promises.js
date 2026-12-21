const submit = globalThis.__nodeFS;
delete globalThis.__nodeFS;
const errors = {1:"EPERM", 2:"ENOENT", 5:"EIO", 11:"EAGAIN", 12:"ENOMEM", 16:"EBUSY",
    17:"EEXIST", 19:"ENODEV", 20:"ENOTDIR", 21:"EISDIR", 22:"EINVAL", 28:"ENOSPC",
    38:"ENOSYS", 125:"ECANCELED"};

async function call(op, syscall, path, extra) {
    try {
        const value = await submit(op, path, extra);
        if (typeof value === "number" && value < 0) throw value;
        return value;
    } catch (errno) {
        if (typeof errno !== "number") throw errno;
        const code = errors[-errno] || "EIO";
        throw Object.assign(new Error(code + ": " + syscall + " " + path),
                            {code, errno, syscall, path});
    }
}
function text(options) {
    const enc = typeof options === "string" ? options : options?.encoding;
    if (options?.flag != null || options?.mode != null || options?.signal != null)
        throw new TypeError("Unsupported file option");
    if (enc == null) return false;
    if (!/^utf-?8$/i.test(enc)) throw new TypeError("Expected UTF-8");
    return true;
}
export async function readFile(path, options) {
    return call(text(options) ? 1 : 0, "readFile", path);
}
const streams = new Set();
async function saveBody(path, body) {
    if (body.used) throw new TypeError("Body already consumed");
    const reader = body.getReader();
    let slot = 0, opened = false;
    while (streams.has(slot)) slot++;
    streams.add(slot);
    try {
        if (slot >= 8) throw Object.assign(new Error("Too many streams"), {code:"EAGAIN"});
        await call(12, "writeFile", path, slot);
        opened = true;
        const buffer = new Uint8Array(16384);
        let filled = 0;
        for (;;) {
            const {value, done} = await reader.read();
            if (done) break;
            if (!(value instanceof Uint8Array)) throw new TypeError("Expected byte stream");
            for (let at = 0; at < value.length;) {
                const n = Math.min(buffer.length - filled, value.length - at);
                buffer.set(value.subarray(at, at + n), filled);
                filled += n;
                at += n;
                if (filled === buffer.length) {
                    await call(13, "writeFile", slot, buffer);
                    filled = 0;
                }
            }
        }
        if (filled) await call(13, "writeFile", slot, buffer.subarray(0, filled));
        await call(14, "writeFile", slot);
        opened = false;
        reader.releaseLock();
    } catch (e) {
        if (opened) await call(15, "discard", slot).catch(() => {});
        await reader.cancel(e).catch(() => {});
        if (e?.syscall === "writeFile") e.path = path;
        throw e;
    } finally {
        streams.delete(slot);
    }
}
async function write(append, path, data, options) {
    text(options);
    if (!append && typeof data?.getReader === "function") return saveBody(path, data);
    if (data instanceof ArrayBuffer) data = new Uint8Array(data);
    if (typeof data !== "string" && !(data instanceof Uint8Array)) throw new TypeError("Invalid data");
    return call(append ? 3 : 2, append ? "appendFile" : "writeFile", path, data);
}
export const writeFile = (path, data, options) => write(false, path, data, options);
export const appendFile = (path, data, options) => write(true, path, data, options);
export async function mkdir(path, options) {
    if (typeof options === "number" || options?.mode != null) throw new TypeError("No file permissions");
    return call(options?.recursive ? 5 : 4, "mkdir", path);
}
export const readdir = path => call(6, "readdir", path);
export async function stat(path) {
    const [size, dir, mtimeMs] = await call(7, "stat", path);
    return {size, mtimeMs, mtime:new Date(mtimeMs), isFile:() => !dir, isDirectory:() => dir};
}
export const unlink = path => call(8, "unlink", path);
export async function rm(path, options) {
    if (options?.recursive) throw new TypeError("Recursive removal unsupported");
    try { await call(8, "rm", path); }
    catch (e) { if (!options?.force || e.code !== "ENOENT") throw e; }
}
export const rmdir = path => call(9, "rmdir", path);
export const rename = (from, to) => call(10, "rename", from, to);
export async function access(path, mode = 0) {
    if (mode !== 0) throw new TypeError("Only existence checks supported");
    return call(11, "access", path);
}
export default {readFile, writeFile, appendFile, mkdir, readdir, stat, unlink, rm, rmdir, rename, access};
