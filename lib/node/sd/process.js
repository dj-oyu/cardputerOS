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

// Adapted from Node.js v26.15.1 internal/bootstrap/node and
// internal/process/per_thread. The host terminates the current VM only.
import EventEmitter from "node:events";
import {ERR_INVALID_ARG_TYPE} from "./validators.js";
const proc = globalThis.process;
// Node internal/modules/helpers.getBuiltinModule. Share the VM's builtin
// cache with require() without loading the package resolver at startup.
let builtins;
export function getBuiltinModule(id) {
    if (typeof id!=="string") throw new ERR_INVALID_ARG_TYPE("id","string");
    const name=id.startsWith("node:") ? id.slice(5) : id;
    if (name.includes("\0")) return undefined;
    if (builtins?.has(name)) return builtins.get(name);
    const value=import.meta.access(3,name);
    if (value!==undefined) (builtins ??= new Map()).set(name,value);
    return value;
}
proc.getBuiltinModule=getBuiltinModule;
Object.setPrototypeOf(proc, EventEmitter.prototype);
EventEmitter.call(proc);
proc._exiting = false;
function emitExit() {
    if (!proc._exiting) {
        proc._exiting = true;
        proc.emit("exit", proc.exitCode || 0);
    }
    return proc.exitCode || 0;
}
Object.defineProperty(proc, "_emitExit", {value:emitExit});
export function exit(code) {
    if (arguments.length) proc.exitCode = code;
    import.meta.exitVM(emitExit());
}
proc.exit = exit;
// Only a resumed input keeps the VM alive. The shell supplies bytes via
// the same readiness semaphore used for sockets, files and Ctrl+C.
class Input extends EventEmitter {
    #paused=true;
    readableEnded=false;
    isPaused() { return this.#paused; }
    pause() {
        if (!this.#paused) {
            this.#paused=true;
            import.meta.ttyIO(false);
            this.emit("pause");
        }
        return this;
    }
    resume() {
        if (this.#paused && !this.readableEnded) {
            this.#paused=false;
            import.meta.ttyIO(true);
            this.emit("resume");
        }
        return this;
    }
    on(event,listener) {
        super.on(event,listener);
        if (event==="data") this.resume();
        return this;
    }
}
class Output extends EventEmitter {
    writable=true;
    write(chunk,encoding,callback) {
        if (typeof encoding==="function") { callback=encoding; encoding=undefined; }
        const data=typeof chunk==="string" ? Buffer.from(chunk,encoding) : chunk;
        if (!(data instanceof Uint8Array)) throw new TypeError("Expected string or Uint8Array");
        if (data.length) import.meta.ttyIO(data);
        if (callback) process.nextTick(callback,null);
        return true;
    }
}
export const stdin=proc.stdin=new Input();
export const stdout=proc.stdout=new Output();
export const stderr=proc.stderr=new Output();
Object.defineProperty(proc,"_stdinData",{value(bytes) {
    const eof=bytes[bytes.length-1]===4;
    if (eof) bytes=bytes.subarray(0,-1);
    if (bytes.length) stdin.emit("data",Object.setPrototypeOf(bytes,Buffer.prototype));
    if (eof) {
        stdin.readableEnded=true;
        stdin.pause();
        stdin.emit("end");
    }
}});
export const {argv, cwd, platform, arch, env, hrtime, uptime, nextTick, memoryUsage} = proc;
export const on = proc.on.bind(proc), once = proc.once.bind(proc), off = proc.off.bind(proc);
export default proc;
