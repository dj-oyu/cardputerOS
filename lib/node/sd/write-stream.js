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


// Adapted from Node.js internal/fs/streams and internal/fs/promises.
// A handle owns the private file until the last write has completed.
import {Writable,addAbortSignal} from "node:stream";
import {open,writeFlags} from "node:fs/promises";
import {descriptor,FileHandle,fileOptions,streamWriter} from "./file-handle.js";
import {validateInteger,validateBoolean,validateObject,validateAbortSignal} from "./validators.js";

export class WriteStream extends Writable {
    #ready;
    #writer;
    #closing=false;
    pending=true;
    fd=null;
    bytesWritten=0;
    constructor(path,options={}) {
        if (typeof options==="string") options={encoding:options};
        validateObject(options,"options");
        if (options.atomic===false || options.mode!=null || options.fs!=null)
            throw new TypeError("Unsupported write stream option");
        const {signal,...settings}=options;
        const {encoding}=fileOptions(settings);
        validateAbortSignal(signal,"options.signal");
        if (options.start!==undefined) validateInteger(options.start,"start",0);
        if (options.flush!=null) validateBoolean(options.flush,"flush");
        if (options.autoClose!==undefined) validateBoolean(options.autoClose,"autoClose");
        const handle=options.fd==null ? null : options.fd instanceof FileHandle ?
            options.fd : descriptor(options.fd,"write");
        const flags=handle ? undefined : writeFlags(options.flags ?? "w");
        if (!handle && (typeof path!=="string" || !path || path.includes("\0")))
            throw new TypeError("Invalid file path");
        super({defaultEncoding:encoding,highWaterMark:options.highWaterMark});
        this.start=this.pos=options.start;
        this.path=handle ? undefined : path;
        this.autoClose=options.autoClose!==false;
        this.flush=options.flush ?? false;
        if (handle) {
            this.#attach(handle);
            this.#ready=Promise.resolve(handle);
        } else {
            this.#ready=open(path,flags).then(file=>{
                this.#attach(file);
                return file;
            });
            this.#ready.then(()=>{
                if (!this.destroyed) this.emit("open",this.fd);
                if (!this.destroyed) this.emit("ready");
            },err=>this.destroy(err));
        }
        if (signal) addAbortSignal(signal,this);
    }
    #attach(handle) {
        this.#writer=handle[streamWriter]();
        this.fd=handle.fd;
        this.pending=false;
    }
    _write(chunk,encoding,done) { this._writev([{chunk,encoding}],done); }
    _writev(entries,done) {
        this.#ready.then(()=>{
            if (this.destroyed) return 0;
            return this.#writer.write(entries,this.pos,this);
        }).then(n=>{
            if (!this.destroyed) {
                this.bytesWritten+=n;
                if (this.pos!==undefined) this.pos+=n;
            }
            done();
        },done);
    }
    _final(done) {
        this.#ready.then(async handle=>{
            if (this.destroyed) return;
            if (!this.autoClose && this.flush) await handle.sync();
            if (this.destroyed) return;
            // Once close is queued, a late abort cannot retract publication.
            this._committing=true;
            this.#writer.release(false);
            this.#writer=undefined;
            if (!this.autoClose) {
                this._keepOpen=true;
                handle.once("close",()=>this.#closedByOwner(handle));
                return;
            }
            try { await handle.close(); }
            finally { this.fd=null; }
        }).then(()=>done(),err=>{this._committing=false;done(err);});
    }
    async #closedByOwner(handle) {
        try { await handle.close(); }
        catch (err) {
            this.errored=err;
            if (this.listenerCount("error")) this.emit("error",err);
        }
        this.fd=null;
        this.closed=true;
        this.emit("close");
    }
    _destroy(err,done) {
        this.#ready.then(async handle=>{
            // A plain destroy() must discard too, even without an Error.
            this.#writer?.release(true);
            this.#writer=undefined;
            await handle.close();
        }).catch(e=>{err ??= e;}).then(()=>{
            this.pending=false;
            this.fd=null;
            done(err);
        });
    }
    destroy(err) {
        if (this.writableFinished && !this.autoClose && !this.closed) {
            this.close();
            return this;
        }
        return super.destroy(err);
    }
    close(callback) {
        if (callback) {
            if (this.closed) process.nextTick(callback);
            else this.once("close",callback);
        }
        if (this.#closing || this.closed || this.destroyed) return;
        this.#closing=true;
        if (!this.autoClose) {
            const close=()=>this.#ready.then(handle=>handle.close()).catch(()=>{});
            if (this.writableFinished) close();
            else this.once("finish",close);
        }
        if (!this.writableEnded) this.end();
    }
}
export default WriteStream;
