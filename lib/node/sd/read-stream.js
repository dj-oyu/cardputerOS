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

// Adapted from Node.js v26.15.1 internal/fs/streams. The VM pulls chunks
// from a single FIFO worker, so close is ordered after any in-flight read.
import {Readable} from "node:stream";
import {openReader} from "node:fs/promises";
import {FileHandle,readChunk,descriptor,releaseLines} from "./file-handle.js";
import {addAbortListener} from "node:events";
import {validateInteger, validateObject, validateAbortSignal, AbortError} from "./validators.js";

export class ReadStream extends Readable {
    #ready;
    #closing;
    #error;
    #iterating = false;
    #abort;
    #onClose;
    #watched;
    #positioned;
    #keepOpen=false;
    pending = true;
    fd = null;
    closed = false;
    bytesRead = 0;
    constructor(path, options = {}) {
        if (typeof options === "string") options = {encoding:options};
        validateObject(options,"options");
        const handle=options.fd==null ? null : options.fd instanceof FileHandle ?
            options.fd : descriptor(options.fd,"read");
        if (!handle && (typeof path !== "string" || !path || path.includes("\0"))) throw new TypeError("Invalid file path");
        if ((!handle && (options.flags ?? "r") !== "r") || options.fs != null)
            throw new TypeError("Expected read-only path or open descriptor");
        if (handle?.fd===-1) throw Object.assign(Error("File closed"),{code:"EBADF"});
        const autoClose=options.autoClose!==false;
        super({autoDestroy:autoClose},{[Symbol.asyncIterator]:()=>this.#chunks()});
        this.autoClose=autoClose;
        this.path = handle ? undefined : path;
        this.#positioned=!!handle && options.start!==undefined;
        this.start = options.start;
        this.end = options.end === undefined ? Infinity : options.end;
        this.pos = this.start;
        if (this.start !== undefined) validateInteger(this.start,"start",0);
        if (this.end !== Infinity) validateInteger(this.end,"end",this.start ?? 0);
        this.readableHighWaterMark = options.highWaterMark ?? 64 * 1024;
        validateInteger(this.readableHighWaterMark,"highWaterMark",0);
        if (options.encoding != null) this.setEncoding(options.encoding);
        const signal = options.signal;
        validateAbortSignal(signal,"options.signal");
        if (signal) this.#abort = addAbortListener(signal,()=>this.destroy(new AbortError(undefined,{cause:signal.reason})));
        if (handle) {
            this.fd=handle.fd;
            this.pending=false;
            this.#ready=Promise.resolve(handle);
            this.#watch(handle);
            return;
        }
        this.#ready = openReader(path,this.start ?? 0).then(io=>new FileHandle(io));
        this.#ready.then(reader=>{
            this.pending = false;
            if (!this.destroyed) {
                this.fd=reader.fd;
                if (!this.autoClose) this.#watch(reader);
                this.emit("open",this.fd);
                if (!this.destroyed) this.emit("ready");
            }
        },err=>this.destroy(err));
    }
    #watch(handle) {
        this.#watched=handle;
        this.#onClose=()=>this.destroy();
        handle.once("close",this.#onClose);
    }
    async *#chunks() {
        const reader = await this.#ready;
        while (!this.destroyed) {
            const n = Math.min(this.end - (this.pos ?? this.bytesRead) + 1,
                               this.readableHighWaterMark || 65536, 65536);
            if (n <= 0) break;
            const buf = await reader[readChunk](n,this.#positioned ? this.pos : undefined);
            if (this.destroyed || !buf.length) break;
            if (this.pos !== undefined) this.pos += buf.length;
            this.bytesRead += buf.length;
            yield buf;
        }
    }
    async *iterator({destroyOnReturn=true}={}) {
        if (this.#iterating) throw Error("Stream already consumed");
        this.#iterating = true;
        try {
            yield* super.iterator({destroyOnReturn:false});
            if (this.#error) throw this.#error;
            if (this.destroyed && !this.readableEnded)
                throw Object.assign(Error("Premature close"),{code:"ERR_STREAM_PREMATURE_CLOSE"});
        } catch (err) {
            this.destroy(err);
            throw err;
        } finally {
            if (this.destroyed || (this.readableEnded ? this.autoClose : destroyOnReturn)) {
                this.destroy();
                await this.#closing;
            }
            this.#iterating = false;
        }
        if (this.#error) throw this.#error;
    }
    [releaseLines]() {
        if (this.destroyed) return;
        this.#keepOpen=!this.autoClose;
        this.destroy();
    }
    destroy(err) {
        if (this.destroyed) return this;
        this.destroyed = true;
        // The source iterator closes over this stream. Break the cycle now
        // instead of retaining every short-lived reader until the next GC.
        this._closeBuffer(true);
        this.#error = err;
        this.#abort?.[Symbol.dispose]();
        // A caller can reuse an open handle as soon as iterator.return settles.
        // Detach now, before awaiting any pending open or close operation.
        if (this.#watched) this.#watched.off("close",this.#onClose);
        this.#watched=this.#onClose=undefined;
        this.#closing = this.#finish();
        if (this.isPaused()) this.emit("resume");
        return this;
    }
    async #finish() {
        try {
            const handle=await this.#ready;
            this.#ready=this.#abort=undefined;
            if (!this.#keepOpen) await handle.close();
        }
        catch (err) { this.#error ??= err; }
        this.pending = false;
        this.fd = null;
        this.closed = true;
        this.errored = this.#error;
        if (this.#error && (!this.#iterating || this.listenerCount("error")))
            this.emit("error",this.#error);
        this.emit("close");
    }
    close(callback) {
        if (callback) {
            if (this.closed) process.nextTick(callback);
            else this.once("close",callback);
        }
        this.destroy();
    }
}
export default ReadStream;
