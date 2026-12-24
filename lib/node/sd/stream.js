import EventEmitter, {once,addAbortListener} from "node:events";
import {ReadableBuffer} from "./readable-buffer.js";
import {StringDecoder} from "node:string_decoder";
import {AbortError,validateAbortSignal,validateFunction,validateInteger,ERR_INVALID_ARG_TYPE} from "./validators.js";

const FixedQueue = globalThis.__nodeFixedQueue;
let adapters;
function webAdapters() { return adapters ??= import.meta.adapters(); }
// The shared task queue reserves undefined for an empty slot.
const undefinedChunk = Symbol("undefined chunk");

// Adapted from Node.js internal/streams/{state,from,writable}. The pull
// reader fetches one item at a time. Queue limits count objects or bytes.
let objectMark=16, byteMark=16384;
export function getDefaultHighWaterMark(objectMode) { return objectMode ? objectMark : byteMark; }
export function setDefaultHighWaterMark(objectMode,value) {
    validateInteger(value,"value",0);
    if (objectMode) objectMark=value;
    else byteMark=value;
}
function highWaterMark(options,side,objects) {
    const value = options.highWaterMark ?? (side && options[side]);
    if (value == null) return getDefaultHighWaterMark(objects);
    if (!Number.isInteger(value) || value<0)
        throw Object.assign(new TypeError("Invalid highWaterMark"),{code:"ERR_INVALID_ARG_VALUE"});
    return value;
}
function nonNull(chunk) {
    if (chunk===null)
        throw Object.assign(new TypeError("May not write null values"),{code:"ERR_STREAM_NULL_VALUES"});
    return chunk;
}
function bytes(chunk, encoding) {
    if (typeof chunk === "string") return Buffer.from(chunk,encoding);
    if (Buffer.isBuffer(chunk)) return chunk;
    if (ArrayBuffer.isView(chunk)) return Buffer.from(chunk.buffer,chunk.byteOffset,chunk.byteLength);
    throw new ERR_INVALID_ARG_TYPE("chunk","string or ArrayBufferView");
}
export class Readable extends EventEmitter {
    #source;
    #reader;
    #decodeInput = false;
    #decoder;
    #defaultEncoding;
    #flowing = false;
    #paused = false;
    #pipes;
    #waiting = 0;
    readableEnded = false;
    readableDidRead = false;
    get readableAborted() { return this.destroyed && !this.readableEnded; }
    errored = null;
    closed = false;
    destroyed = false;
    // Keep the common single output inline. Allocate a queue only when
    // another chunk arrives before the first one has been pulled.
    #front;
    #outputs;
    #outputLength = 0;
    #wake;
    #needRead = false;
    #readPending = false;
    #emptyRead;
    #eof = false;
    #started = false;
    #cursor;
    #manual;
    #autoDestroy;
    constructor(options={},source) {
        super();
        this.#source = source;
        this.#autoDestroy = options.autoDestroy!==false;
        this.readableObjectMode = !!options.objectMode;
        this.#defaultEncoding = options.defaultEncoding || "utf8";
        if (this.#defaultEncoding!=="utf8" && !Buffer.isEncoding(this.#defaultEncoding))
            throw Object.assign(new TypeError("Unknown encoding"),{code:"ERR_UNKNOWN_ENCODING"});
        this.readableHighWaterMark = highWaterMark(options,undefined,this.readableObjectMode);
        if (options.encoding!=null) this.setEncoding(options.encoding);
        if (typeof options.read==="function") this._read=options.read;
        if (typeof options.destroy==="function") this._destroy=options.destroy;
        if (options.signal!==undefined) addAbortSignal(options.signal,this);
    }
    get readable() { return !this.destroyed && !this.readableEnded; }
    get readableLength() { return this.#outputLength + (this.#manual?.length ?? 0); }
    get readableEncoding() { return this.#decoder?.encoding ?? null; }
    setEncoding(name) {
        const decoder=new StringDecoder(name);
        this.#manual?.setEncoding(decoder);
        // As in internal/streams/readable, coalesce queued bytes into a
        // single string and count UTF-16 code units from this point on.
        let content="";
        while (this.#outputLength) content+=decoder.write(this.#take());
        if (this.#eof) content+=decoder.end();
        this.#decoder=decoder;
        this.#needRead=false;
        if (content) this.#enqueue(content);
        return this;
    }
    _decodeChunk(value) { return this.#decoder ? this.#decoder.write(value) : value; }
    _endEncoding() { return this.#decoder?.end(); }
    #convert(value,encoding) {
        if (value===undefined) return value;
        if (this.readableObjectMode) return this._decodeChunk(value);
        // Node readableAddChunkPushByteMode passes an already decoded
        // string through unchanged, even if it contains a lone surrogate.
        if (typeof value==="string") {
            encoding ||= this.#defaultEncoding;
            if (encoding===this.readableEncoding) return value;
        }
        return this._decodeChunk(bytes(value,encoding));
    }
    #buffer() {
        if (this.#manual) return this.#manual;
        const transform=this instanceof Transform;
        // Resume a parked pull cursor rather than reopening the iterable
        // or taking a second lock on a web reader. Push sources already
        // have their unread chunks in the queue below.
        let iterator=this.#cursor;
        this.#cursor=undefined;
        if (iterator && !transform && !this.#source) {
            iterator.return().catch(()=>{});
            iterator=undefined;
        }
        const raw=!iterator && !!this.#source;
        if (!iterator) {
            const source=transform ? this._chunks() : this.#source?.getReader ? this.#webChunks() : this.#source;
            iterator=source?.[Symbol.asyncIterator]?.() ?? source?.[Symbol.iterator]?.();
        }
        this.#manual=new ReadableBuffer(this,iterator,value=>{
            nonNull(value);
            if (!raw || value===undefined) return value;
            return this.#decodeInput ? this.#convert(value) : this._decodeChunk(value);
        },()=>{
            if (this.#started || this.readableEnded || this.destroyed) return;
            this.readableEnded=true;
            this.emit("end");
            if (this.#autoDestroy && (!(this instanceof Duplex) || this.writableFinished)) this.destroy();
            else if (!this.allowHalfOpen && this.writable)
                process.nextTick(()=>{ if (this.writable) this.end(); });
        },raw ? ()=>this._endEncoding() : undefined,this.#readPending);
        if (!transform) {
            while (this.#outputLength) this.#manual.push(this.#take());
            if (this.#eof) this.#manual.push(null);
        }
        return this.#manual;
    }
    read(size) {
        if (this.destroyed || this.readableEnded || this.#started) return null;
        const value=this.#buffer().read(size);
        if (value!==null) this.readableDidRead=true;
        if (value!==null && this.listenerCount("data")) this.emit("data",value);
        return value;
    }
    _closeBuffer(releaseSource=false) {
        this.#manual?.close();
        this.#manual=undefined;
        if (releaseSource) this.#source=undefined;
    }
    static from(source,options={}) {
        const single = typeof source === "string" || source instanceof Uint8Array;
        if (single) source = [source];
        if (!source?.[Symbol.iterator] && !source?.[Symbol.asyncIterator] && !source?.getReader)
            throw new ERR_INVALID_ARG_TYPE("source","Iterable");
        const stream = new Readable({objectMode:true,highWaterMark:single ? undefined : 1,...options},source);
        stream.#decodeInput = !stream.readableObjectMode;
        return stream;
    }
    static fromWeb(body,options={}) {
        if (typeof body?.getReader!=="function") throw new ERR_INVALID_ARG_TYPE("body","ReadableStream");
        const stream=Readable.from(body,{objectMode:false,...options});
        if (!stream.destroyed) stream.#reader=body.getReader();
        return stream;
    }
    static toWeb(source,options) { return webAdapters().toReadable(source,options); }
    async *#webChunks() {
        const reader = this.#reader ??= this.#source.getReader();
        let ended = false;
        try {
            for (;;) {
                const {done,value} = await reader.read();
                if (done) { ended = true; break; }
                yield value;
            }
        } finally {
            if (this.#reader === reader) {
                this.#reader = null;
                try { if (!ended) await reader.cancel(); }
                finally { reader.releaseLock(); }
            }
        }
    }
    [Symbol.asyncIterator]() { return this.iterator(); }
    async *iterator({destroyOnReturn=true}={}) {
        if (this.#started) throw Error("Stream already consumed");
        if (this.readableEnded) return;
        if (this.destroyed) {
            if (this.errored) throw this.errored;
            return;
        }
        this.#started=true;
        try {
            // Keep a single cursor for early returns from iterator({destroyOnReturn:false}).
            const cursor=this.#cursor ??= this.#consume();
            while (!this.destroyed) {
                if (this.#source && this.#outputLength) {
                    this.readableDidRead=true;
                    yield this.#take();
                    continue;
                }
                const next=await cursor.next();
                if (next.done || this.destroyed) break;
                this.readableDidRead=true;
                yield next.value;
            }
            if (this.errored) throw this.errored;
        } catch (err) {
            this.destroy(err);
            throw err;
        } finally {
            this.#started=false;
            if (this.readableEnded) this.#cursor=undefined;
            if ((destroyOnReturn && (!this.readableEnded || this.#autoDestroy)) ||
                (this.readableEnded && this.#autoDestroy && (!(this instanceof Duplex) || this.writableFinished)))
                this.destroy();
            else if (this.readableEnded && !this.allowHalfOpen && this.writable)
                process.nextTick(()=>{ if (this.writable) this.end(); });
            if (this.destroyed && this.#cursor) {
                const cursor=this.#cursor;
                this.#cursor=undefined;
                await cursor.return();
            }
        }
    }
    async *#consume() {
        const manual=this.#manual;
        const source = manual ? manual.chunks() : !this.#source ? this._chunks() :
            this.#source.getReader ? this.#webChunks() : this.#source;
        for await (const chunk of source) {
            if (this.destroyed) return;
            if (this.#paused) await once(this,"resume");
            // A prepend may have arrived while the source was awaiting I/O.
            while (this.#source && this.#outputLength) yield this.#take();
            if (this.destroyed) return;
            nonNull(chunk);
            if (this.#decodeInput && chunk===undefined) continue;
            if (manual || !this.#source) yield chunk;
            else {
                const value=this.#decodeInput ? this.#convert(chunk) : this._decodeChunk(chunk);
                if (!this.#decoder || this.readableObjectMode || value.length) yield value;
            }
        }
        if (!this.destroyed && !manual && this.#source) {
            while (this.#outputLength) yield this.#take();
            const tail=this._endEncoding();
            if (tail) yield tail;
            while (this.#outputLength) yield this.#take();
        }
        if (!this.destroyed && manual===this.#manual) {
            this.readableEnded = true;
            this.emit("end");
        }
    }
    async *_chunks() {
        while (!this.destroyed) {
            if (this.#front !== undefined) {
                yield this.#take();
                continue;
            }
            if (this.#eof) return;
            this.#needRead=false;
            if (!this.#readPending) {
                this.#readPending=true;
                this._read(this.readableHighWaterMark);
            }
            if (!this.#eof && !this.destroyed && this.#front === undefined)
                await new Promise(resolve=>{this.#wake=resolve;});
        }
        if (this.errored) throw this.errored;
    }
    #notify() {
        if (this.#emptyRead) {
            clearImmediate(this.#emptyRead);
            this.#emptyRead=undefined;
        }
        const wake=this.#wake;
        this.#wake=undefined;
        wake?.();
    }
    #take() {
        const output=this.#front;
        this.#front=this.#outputs?.shift() ?? undefined;
        this.#outputLength-=this.readableObjectMode ? 1 : output.length;
        return output===undefinedChunk ? undefined : output;
    }
    _read(size) {
        throw Object.assign(Error("_read is not implemented"),{code:"ERR_METHOD_NOT_IMPLEMENTED"});
    }
    // Node internal/streams/readable, readableAddChunkUnshiftByteMode.
    // Returned bytes precede the decoder's pending suffix, so never pass
    // them through its stateful write() path a second time.
    unshift(value,encoding) {
        if (this.destroyed) return false;
        if (value===null) return this.push(null);
        if (!this.readableObjectMode) {
            if (typeof value==="string") {
                encoding ||= this.#defaultEncoding;
                if (encoding!==this.readableEncoding) {
                    value=Buffer.from(value,encoding);
                    if (this.#decoder) value=value.toString(this.readableEncoding);
                }
            } else if (value!==undefined) {
                try { value=bytes(value); }
                catch (err) { this.destroy(err); return false; }
            }
            if (!value?.length) return !this.#eof && !this.#manual?.eof &&
                (!this.readableLength || this.readableLength<this.readableHighWaterMark);
        }
        if (this.readableEnded) {
            this.destroy(Object.assign(Error("unshift after end event"),{code:"ERR_STREAM_UNSHIFT_AFTER_END_EVENT"}));
            return false;
        }
        if (this.#manual || (!this.#started && (this.#source || this instanceof Transform)))
            return this.#buffer().push(value,true);
        if (this.#front !== undefined) (this.#outputs ??= new FixedQueue()).unshift(this.#front);
        this.#front=value===undefined ? undefinedChunk : value;
        this.#outputLength+=this.readableObjectMode ? 1 : value.length;
        this.#needRead=this.#outputLength>=this.readableHighWaterMark;
        this.#notify();
        return !this.#eof && !this.#needRead;
    }
    push(value,encoding) {
        if (this.destroyed) return false;
        this.#readPending=false;
        if (this.#eof) {
            if (value!==null) this.destroy(Object.assign(Error("push after EOF"),{code:"ERR_STREAM_PUSH_AFTER_EOF"}));
            return false;
        }
        if (value===null) {
            const tail=this._endEncoding();
            if (tail) this.#enqueue(tail);
            this.#eof=true;
            if (this.#manual && !(this instanceof Transform)) return this.#manual.push(null);
            this.#notify();
            return false;
        }
        return this.#enqueue(this.#convert(value,encoding));
    }
    #enqueue(output) {
        if (this.#manual && !(this instanceof Transform)) return this.#manual.push(output);
        if (!this.readableObjectMode && !output?.length) {
            // An empty push completes the outstanding read without data.
            // Yield a turn before requesting another chunk.
            if (!this.#outputLength && !this.#emptyRead)
                this.#emptyRead=setImmediate(()=>this.#notify());
            return !this.#needRead;
        }
        const item=output===undefined ? undefinedChunk : output;
        if (this.#front === undefined) this.#front=item;
        else (this.#outputs ??= new FixedQueue()).push(item);
        this.#outputLength+=this.readableObjectMode ? 1 : output.length;
        this.#needRead=this.#outputLength>=this.readableHighWaterMark;
        this.#notify();
        return !this.#needRead;
    }
    // Adapted from Node.js internal/streams/transform. Pulling the next
    // output replaces the readable side's call to _read after pressure.
    async *_step(fn, ...args) {
        let complete=false, failure;
        const done=(err,value)=>{
            if (complete || this.destroyed) return;
            complete=true;
            failure=err;
            if (!err && value!=null) {
                try { this.push(value); } catch (e) { failure=e; }
            }
            this.#notify();
        };
        try {
            fn.call(this,...args,done);
            while (!this.destroyed) {
                if (failure) throw failure;
                if (this.#front !== undefined) {
                    yield this.#take();
                    if (this.#needRead && !complete && !this.destroyed &&
                        (!this.#outputLength || this.#outputLength<this.readableHighWaterMark)) {
                        this.#needRead=false;
                        this._read(this.readableHighWaterMark);
                    }
                } else if (complete) return;
                else await new Promise(resolve=>{this.#wake=resolve;});
            }
            throw this.errored || premature();
        } finally {
            complete=true;
            this.#needRead=false;
            if (this.#front !== undefined) {
                this.#front=this.#outputs=undefined;
                this.#outputLength=0;
            }
        }
    }
    on(name, fn) {
        super.on(name,fn);
        if (name==="readable" && !this.#started && !this.destroyed && !this.readableEnded)
            this.#buffer().listen();
        if (name==="data" && !this.listenerCount("readable")) this.resume();
        return this;
    }
    pause() {
        if (!this.#paused) { this.#paused = true; this.emit("pause"); }
        return this;
    }
    isPaused() { return this.#paused; }
    resume() {
        if (this.#waiting || this.destroyed) return this;
        this.#paused = false;
        this.emit("resume");
        if (!this.#flowing && (this.listenerCount("data") || !this.#source)) {
            this.#flowing = true;
            this.#flow();
        }
        return this;
    }
    async #flow() {
        try {
            const source=this instanceof Duplex ? this.iterator({destroyOnReturn:false}) : this;
            for await (const chunk of source) {
                this.emit("data",chunk);
                // Do not pull another block from the worker while a writer
                // still owns this one. A removed destination also wakes us.
                if (this.#paused && !this.destroyed)
                    await new Promise(resolve=>this.once("resume",resolve));
                if (this.destroyed) break;
            }
        }
        catch (e) { this.destroy(e); }
    }
    // Adapted from Node.js v26.15.1 internal/streams/readable, pipe,
    // pipeOnDrain and unpipe. Keep one iterator even for multiple sinks.
    pipe(dest,options) {
        if (typeof dest?.write!=="function") throw new ERR_INVALID_ARG_TYPE("dest","Writable");
        const src=this, end=options?.end!==false;
        const pipes=this.#pipes ??= new Set();
        const link={dest,detach};
        let waiting=false;
        function drain() {
            if (!waiting) return;
            waiting=false;
            if (!--src.#waiting && src.listenerCount("data")) src.resume();
        }
        function pause() {
            if (waiting || !pipes.has(link)) return;
            waiting=true;
            src.#waiting++;
            src.pause();
        }
        function data(chunk) {
            if (!pipes.has(link)) return;
            try { if (dest.write(chunk)===false) pause(); }
            catch (e) { dest.destroy(e); }
        }
        function detach() {
            if (!pipes.delete(link)) return;
            src.off("data",data).off("end",onend).off("error",failed).off("close",closed);
            dest.off("drain",drain).off("close",stopped).off("finish",detach).off("error",stopped);
            if (!src.listenerCount("data") && !src.readableEnded) src.pause();
            drain();
            dest.emit("unpipe",src,{hasUnpiped:true});
        }
        function onend() {
            if (!pipes.has(link)) return;
            if (end) dest.end();
            else detach();
        }
        // A failed or prematurely closed source must discard staged files.
        function failed(err) {
            if (pipes.has(link) && !dest.destroyed) dest.destroy(err);
        }
        function closed() {
            if (!src.readableEnded) failed(src.errored || premature());
        }
        function stopped(err) {
            detach();
            if (!src.readableEnded && !src.listenerCount("data")) src.destroy();
            if (err && !dest.listenerCount("error")) dest.emit("error",err);
        }
        pipes.add(link);
        super.on("data",data);
        this.once("end",onend).on("error",failed).once("close",closed);
        dest.on("drain",drain).once("finish",detach).once("close",stopped);
        dest.prependListener("error",stopped);
        dest.emit("pipe",this);
        if (!pipes.has(link)) return dest;
        if (this.readableEnded) process.nextTick(onend);
        else if (this.closed) process.nextTick(closed);
        else if (dest.writableNeedDrain) pause();
        else if (!this.#flowing || this.#paused) this.resume();
        return dest;
    }
    unpipe(dest) {
        if (this.#pipes) for (const link of [...this.#pipes]) {
            if (dest===undefined || link.dest===dest) link.detach();
            if (dest!==undefined && link.dest===dest) break;
        }
        return this;
    }
    destroy(err) {
        if (this.destroyed) return this;
        this.destroyed = true;
        this._closeBuffer();
        this.#notify();
        this.#front=this.#outputs=undefined;
        this.#outputLength=0;
        if (!this.#started && this.#cursor) {
            this.#cursor.return().catch(()=>{});
            this.#cursor=undefined;
        }
        if (this.#paused) this.emit("resume");
        if (this.#reader) {
            const reader = this.#reader;
            this.#reader = null;
            // cancel() synchronously settles queued reads. Drop ownership
            // before downstream close, even if source cleanup is async.
            reader.cancel(err).catch(() => {});
            reader.releaseLock();
        } else if (!this.readableEnded && this.#source && !this.#source.locked) this.#source.cancel?.(err);
        this.errored = err;
        const close = error => {
            if (this.closed) return;
            this.closed = true;
            this.errored = error;
            if (error) this.emit("error",error);
            this.emit("close");
        };
        if (this._destroy) this._destroy(err,close);
        else close(err);
        return this;
    }
}

// Both entry points must switch a data consumer into flowing mode.
Readable.prototype.addListener = Readable.prototype.on;

// Keep operators off the startup path of file and socket streams.
let operators;
for (const name of ["drop","filter","flatMap","map","take","every","forEach","reduce","toArray","some","find"]) {
    const method = {[name](...args) {
        return (operators ??= import.meta.operators())[name].apply(this,args);
    }}[name];
    Object.defineProperty(Readable.prototype,name,{value:method,writable:true,configurable:true});
}

export class Writable extends EventEmitter {
    static toWeb(dest) { return webAdapters().toWritable(dest); }
    static fromWeb(sink,options) { return webAdapters().fromWritable(sink,options); }
    #decodeStrings;
    static [Symbol.hasInstance](value) {
        return Function.prototype[Symbol.hasInstance].call(this,value) ||
               (this===Writable && value instanceof Duplex);
    }
    #defaultEncoding = "utf8";
    #queue;
    #queued = 0;
    #corked = 0;
    get writableCorked() { return this.#corked; }
    get writable() { return !this.destroyed && !this.writableEnded; }
    get writableAborted() { return this.destroyed && !this.writableFinished; }
    errored = null;
    cork() { this.#corked++; }
    uncork() { if (this.#corked && !--this.#corked) this.#pump(); }
    #active = false;
    #drain = false;
    get writableNeedDrain() { return this.#drain && !this.destroyed && !this.writableFinished; }
    writableLength = 0;
    writableEnded = false;
    writableFinished = false;
    closed = false;
    destroyed = false;
    constructor(options = {}) {
        super();
        this.writableObjectMode = !!options.objectMode;
        this.#decodeStrings = options.decodeStrings!==false;
        this.writableHighWaterMark = highWaterMark(options,undefined,this.writableObjectMode);
        if (options.defaultEncoding) this.setDefaultEncoding(options.defaultEncoding);
        if (options.write) this._write = options.write;
        if (options.writev) this._writev = options.writev;
        if (options.final) this._final = options.final;
        if (options.destroy) this._destroy = options.destroy;
        if (options.signal !== undefined) addAbortSignal(options.signal,this);
    }
    setDefaultEncoding(encoding) {
        if (typeof encoding === "string") encoding = encoding.toLowerCase();
        if (!Buffer.isEncoding(encoding))
            throw Object.assign(new TypeError("Unknown encoding: "+encoding),{code:"ERR_UNKNOWN_ENCODING"});
        this.#defaultEncoding = encoding;
        return this;
    }
    write(chunk, enc, callback) {
        if (this.writableEnded || this.destroyed) throw this.errored || new Error("Stream closed");
        if (typeof enc==="function") { callback=enc; enc=undefined; }
        nonNull(chunk);
        const string = !this.#decodeStrings && typeof chunk==="string";
        const data = this.writableObjectMode || string ? chunk : bytes(chunk,enc || this.#defaultEncoding);
        const size=this.writableObjectMode ? 1 : data.length;
        this.writableLength += size;
        const encoding=this.writableObjectMode ? enc : string ? enc || this.#defaultEncoding : "buffer";
        (this.#queue ??= new FixedQueue()).push({data,size,callback,encoding});
        this.#queued++;
        const ready = this.writableLength < this.writableHighWaterMark;
        if (!ready) this.#drain = true;
        if (!this.#active && !this.#corked) this.#pump();
        return ready;
    }
    end(chunk, enc, callback) {
        if (typeof chunk==="function") { callback=chunk; chunk=undefined; }
        else if (typeof enc==="function") { callback=enc; enc=undefined; }
        if (callback) this.once("finish",callback);
        if (chunk != null) this.write(chunk,enc);
        this.writableEnded = true;
        this.#corked = 0;
        this.#pump();
        return this;
    }
    #pump() {
        if (this.#active || this.#corked || this.destroyed || this.writableFinished) return;
        const entry = this.#queued ? this.#queue.shift() : null;
        if (!entry && !this.writableEnded) return;
        // Node internal/streams/writable.clearBuffer. A batch owns only
        // already queued chunks. Later writes stay behind its callback.
        let batch, callbacks, length=0, resized=false;
        if (entry) {
            this.#queued--;
            if (this._writev && (this.#queued || !this._write)) {
                batch=[];
                callbacks=[];
                let item=entry;
                for (;;) {
                    batch.push({chunk:item.data,encoding:item.encoding});
                    if (!this.writableObjectMode && item.data.length!==item.size) resized=true;
                    if (item.callback) callbacks.push(item.callback);
                    length+=item.size;
                    if (!this.#queued) break;
                    this.#queued--;
                    item=this.#queue.shift();
                }
            } else length=entry.size;
        }
        this.#active = true;
        let called = false;
        const done = err => {
            if (called) return;
            called = true;
            queueMicrotask(() => {
                this.#active = false;
                if (!this.destroyed) this.writableLength-=length;
                else err ??= this.errored || Error("Destroyed");
                if (callbacks) { for (const cb of callbacks) cb(err); }
                else entry?.callback?.(err);
                if (this.destroyed) return;
                if (err) { this.destroy(err); return; }
                if (!entry) {
                    this.writableFinished = true;
                    this.emit("finish");
                    if (this._keepOpen) return;
                    this.closed = true;
                    this.emit("close");
                    return;
                }
                if (this.#drain && !this.writableLength) {
                    this.#drain = false;
                    this.emit("drain");
                }
                this.#pump();
            });
        };
        try {
            if (resized || (entry && !batch && !this.writableObjectMode && entry.data.length!==length))
                throw new TypeError("Buffer changed size during write");
            if (batch) this._writev(batch,done);
            else if (entry) this._write(entry.data,entry.encoding,done);
            else if (this._final) this._final(done);
            else done();
        } catch (e) { done(e); }
    }
    destroy(err) {
        if (this.destroyed || this.writableFinished || this._committing) return this;
        this.destroyed = true;
        this.errored = err;
        this.writableLength = 0;
        this.#queued = this.#corked = 0;
        while (this.#queue && !this.#queue.isEmpty())
            this.#queue.shift().callback?.(err || Error("Destroyed"));
        const close = error => {
            this.closed = true;
            this.errored = error;
            if (error) this.emit("error",error);
            this.emit("close");
        };
        if (this._destroy) this._destroy(err,close);
        else close(err);
        return this;
    }
}

// Adapted from Node.js internal/streams/duplex and endReadableNT. Both
// halves share one emitter. The write queue is allocated on first use.
export class Duplex extends Readable {
    static toWeb(stream,options) { return webAdapters().toPair(stream,options); }
    static fromWeb(pair,options) { return webAdapters().fromPair(pair,options); }
    #writer;
    #decodeStrings;
    #autoDestroy;
    constructor(options = {}) {
        super({
            objectMode:options.objectMode || options.readableObjectMode,
            encoding:options.encoding,
            defaultEncoding:options.defaultEncoding,
            highWaterMark:options.highWaterMark ?? options.readableHighWaterMark,
            autoDestroy:options.autoDestroy,read:options.read,destroy:options.destroy
        });
        this.writableObjectMode = !!(options.objectMode || options.writableObjectMode);
        this.#decodeStrings=options.decodeStrings;
        this.writableHighWaterMark = highWaterMark(options,"writableHighWaterMark",this.writableObjectMode);
        this.allowHalfOpen = options.allowHalfOpen!==false;
        this.#autoDestroy = options.autoDestroy!==false;
        if (options.write) this._write = options.write;
        if (options.writev) this._writev = options.writev;
        if (options.final) this._final = options.final;
        if (options.defaultEncoding) this.setDefaultEncoding(options.defaultEncoding);
        if (options.signal!==undefined) addAbortSignal(options.signal,this);
    }
    get writable() { return !this.destroyed && !this.writableEnded; }
    get writableLength() { return this.#writer?.writableLength ?? 0; }
    get writableCorked() { return this.#writer?.writableCorked ?? 0; }
    get writableAborted() { return this.destroyed && !this.writableFinished; }
    cork() { this.#sink().cork(); }
    uncork() { this.#writer?.uncork(); }
    get writableNeedDrain() { return this.#writer?.writableNeedDrain ?? false; }
    get writableEnded() { return this.#writer?.writableEnded ?? false; }
    get writableFinished() { return this.#writer?.writableFinished ?? false; }
    #sink() {
        if (this.destroyed) throw this.errored || Error("Stream closed");
        if (!this.#writer) {
            this.#writer=new Writable({
                decodeStrings:this.#decodeStrings,
                objectMode:this.writableObjectMode,
                highWaterMark:this.writableHighWaterMark,
                write:this._writev && this._write===Duplex.prototype._write ? undefined :
                    (chunk,enc,done)=>this._write(chunk,enc,done),
                writev:this._writev ? (entries,done)=>this._writev(entries,done) : undefined,
                final:done=>this._final ? this._final(done) : done()
            });
            this.#writer.on("drain",()=>this.emit("drain"));
            this.#writer.on("finish",()=>{
                this.emit("finish");
                if (this.#autoDestroy && this.readableEnded) this.destroy();
            });
            this.#writer.on("error",e=>this.destroy(e));
        }
        return this.#writer;
    }
    write(...args) { return this.#sink().write(...args); }
    end(...args) { this.#sink().end(...args); return this; }
    setDefaultEncoding(name) { this.#sink().setDefaultEncoding(name); return this; }
    _write(chunk,enc,done) {
        done(Object.assign(Error("_write is not implemented"),{code:"ERR_METHOD_NOT_IMPLEMENTED"}));
    }
    destroy(err) {
        if (this.destroyed) return this;
        this.#writer?.destroy();
        return super.destroy(err);
    }
    async *_apply(source) {
        const writing=run(source,this);
        writing.catch(err=>this.destroy(err));
        yield* this.iterator({destroyOnReturn:false});
        await writing;
    }
}

// Keep the direct pull path for pipeline. Acknowledge piped or manual
// writes only when the consumer has pulled all output for the chunk.
export class Transform extends Duplex {
    #slot;
    #final;
    constructor(options={}) {
        super(options);
        if (options.transform) this._transform=options.transform;
        if (options.flush) this._flush=options.flush;
    }
    _read(size) {}
    _write(chunk,enc,done) {
        (this.#slot ??= Promise.withResolvers()).resolve({chunk,done});
    }
    _final(done) {
        this.#final=done;
        (this.#slot ??= Promise.withResolvers()).resolve(null);
    }
    async *#input() {
        while (!this.destroyed) {
            const item=await (this.#slot ??= Promise.withResolvers()).promise;
            if (!item || this.destroyed) return;
            this.#slot=undefined;
            yield item.chunk;
            item.done();
        }
    }
    async *_chunks() {
        yield* this._apply(this.#input());
        this.#final?.();
    }
    destroy(err) {
        this.#slot?.resolve(null);
        this.#slot=this.#final=undefined;
        return super.destroy(err);
    }
    async *_apply(source) {
        for await (const chunk of source) {
            nonNull(chunk);
            yield* this._step(this._transform,this.writableObjectMode ? chunk : bytes(chunk),
                                    this.writableObjectMode ? undefined : "buffer");
        }
        if (!this.destroyed && this._flush) yield* this._step(this._flush);
        if (!this.destroyed) {
            const tail=this._endEncoding();
            if (tail) yield tail;
        }
    }
}
export class PassThrough extends Transform {
    _transform(chunk,enc,done) { done(null,chunk); }
}
// Adapted from Node's internal/streams/add-abort-signal, end-of-stream
// and pipeline. Here streams are pulled by one VM, with async file close.
const abortError = signal => new AbortError(undefined,{cause:signal.reason});
const premature = () => Object.assign(Error("Premature close"),{code:"ERR_STREAM_PREMATURE_CLOSE"});

export function addAbortSignal(signal,stream) {
    validateAbortSignal(signal,"signal");
    if (!signal) throw new ERR_INVALID_ARG_TYPE("signal","AbortSignal");
    const fail=stream?.[Symbol.for("nodejs.stream.controllerError")];
    if (fail) {
        const abort=()=>fail.call(stream,abortError(signal));
        if (signal.aborted) abort();
        else {
            const listener=addAbortListener(signal,abort);
            finished(stream,()=>listener[Symbol.dispose]());
        }
        return stream;
    }
    if (typeof stream?.destroy !== "function" || typeof stream.once !== "function")
        throw new ERR_INVALID_ARG_TYPE("stream","Stream");
    const complete=()=>stream instanceof Duplex ? stream.writableFinished && stream.readableEnded :
        stream.writableFinished || stream.readableEnded;
    if (stream.destroyed || complete()) return stream;
    const subscription = addAbortListener(signal,()=>stream.destroy(abortError(signal)));
    const release = () => {
        if (!stream.closed && !complete()) return;
        subscription[Symbol.dispose]();
        stream.off("close",release).off("end",release).off("finish",release);
    };
    stream.once("close",release).once("end",release).once("finish",release);
    return stream;
}

export function finished(stream,options,callback) {
    if (typeof options==="function") { callback=options; options=undefined; }
    validateFunction(callback,"callback");
    const signal = options?.signal;
    validateAbortSignal(signal,"options.signal");
    const observe=stream?.[Symbol.for("nodejs.stream.observeClose")];
    if (observe) {
        // Node internal/streams/end-of-stream.eosWeb. Aborting observation
        // does not cancel the stream or disturb somebody else's lock.
        let live=true,stop,listener;
        function dispose() {
            live=false;
            stop?.();
            listener?.[Symbol.dispose]();
        }
        function complete(error) {
            if (!live) return;
            dispose();
            callback.call(stream,error);
        }
        const abort=()=>complete(abortError(signal));
        if (signal?.aborted) process.nextTick(abort);
        else {
            stop=observe.call(stream,()=>process.nextTick(()=>complete(stream._storedError)));
            if (signal) listener=addAbortListener(signal,abort);
        }
        return dispose;
    }
    const read = stream instanceof Readable && options?.readable!==false;
    const write = (!(stream instanceof Readable) || stream instanceof Duplex) && options?.writable!==false;
    const complete = ()=>(!read || stream.readableEnded) && (!write || stream.writableFinished);
    let active = true, subscription;
    function cleanup() {
        active = false;
        stream.off("error",done).off("close",close).off("end",end).off("finish",end);
        subscription?.[Symbol.dispose]();
    }
    function done(err) {
        if (!active) return;
        cleanup();
        callback(err);
    }
    function end() { if (complete()) done(); }
    function close() { done(stream.errored || (complete() ? undefined : premature())); }
    stream.on("error",done).on("close",close);
    if (read) stream.on("end",end);
    if (write) stream.on("finish",end);
    if (signal) subscription = addAbortListener(signal,()=>done(abortError(signal)));
    if (stream.closed || complete()) process.nextTick(close);
    return cleanup;
}

export async function run(...steps) {
    let options;
    const last = steps[steps.length-1];
    if (last && typeof last==="object" && !last.write && !last.getWriter &&
        !last.writable?.getWriter && !Array.isArray(last))
        options = steps.pop();
    if (steps.length===1 && Array.isArray(steps[0])) steps = steps[0].slice();
    if (steps.length < 2) throw new TypeError("Expected source and destination");
    const outer = options?.signal;
    validateAbortSignal(outer,"options.signal");
    let dest = steps.pop();
    // Normalize Web stages once. The existing pump owns teardown and
    // backpressure, including the asynchronous discard of an SD writer.
    if (dest?.writable?.getWriter) dest=dest.writable;
    if (dest?.getWriter) dest=Writable.fromWeb(dest,{objectMode:true,highWaterMark:1});
    const sink = typeof dest !== "function";
    const end = options?.end !== false;
    let input = steps.shift();
    let controller, subscription, cleanup, cleanupInput, failure, pumpingDone = false;
    const watches=[];
    const context = () => ({signal:(controller ??= new AbortController()).signal});
    async function pump(fail) {
        if (typeof input==="function") input = input(context());
        if (input?.readable?.getReader) input=input.readable;
        if (input.getReader) input = Readable.fromWeb(input,{objectMode:true});
        if (input instanceof Readable)
            cleanupInput = finished(input,{writable:false},err=>{ if (err) fail(err); });
        // The pipeline owns cleanup. IteratorClose during a failed write
        // must not report a premature close ahead of the actual error.
        let source = input instanceof Readable && sink && !(input instanceof Duplex)
            ? input.iterator({destroyOnReturn:false}) : input;
        for (let i=0;i<steps.length;i++) {
            let step=steps[i];
            if (step?.readable?.getReader && step.writable?.getWriter)
                step=steps[i]=Duplex.fromWeb(step,{objectMode:true,highWaterMark:1});
            if (step instanceof Duplex) {
                const closed=()=>{
                    if (!step.readableEnded || !step.writableFinished) fail(step.errored || premature());
                };
                if (step.destroyed) throw step.errored || premature();
                step.on("error",fail).once("close",closed);
                watches.push(()=>step.off("error",fail).off("close",closed));
            }
            source = typeof step==="function" ? step(source,context()) : step._apply(source);
        }
        if (!sink) return dest(source,context());
        for await (const chunk of source) {
            if (failure) throw failure;
            if (!dest.write(chunk)) await once(dest,"drain");
        }
        if (failure) throw failure;
        if (input instanceof Readable && !input.readableEnded) throw premature();
        pumpingDone = true;
        if (end) dest.end();
    }
    try {
        return await new Promise((resolve,reject)=>{
            function fail(err) {
                if (failure) return;
                // An async destroy may already have begun while the pump
                // was waiting for input. Keep the original I/O or abort error.
                failure = dest.errored || err;
                reject(failure);
            }
            if (sink) cleanup = finished(dest,{readable:false},err=>{
                if (err) fail(err);
                else if (!pumpingDone) fail(premature());
                else resolve();
            });
            if (outer) {
                const abort = () => {
                    if (!dest._committing && !dest.writableFinished) fail(abortError(outer));
                };
                if (outer.aborted) { abort(); return; }
                subscription = addAbortListener(outer,abort);
            }
            pump(fail).then(value=>{ if (!sink || !end) resolve(value); },fail);
        });
    } catch (err) {
        controller?.abort();
        const pending = [];
        for (const step of steps) if (step instanceof Duplex && !step.closed) {
            pending.push(new Promise(resolve=>step.once("close",resolve)));
            step.destroy();
        }
        if (input instanceof Readable && !input.closed) {
            pending.push(new Promise(resolve=>input.once("close",resolve)));
            input.destroy();
        } else if (input?.getReader && !input.locked) {
            pending.push(input.cancel(err).catch(()=>{}));
        }
        if (sink && !dest.closed && !dest.writableFinished) {
            pending.push(new Promise(resolve=>dest.once("close",resolve)));
            dest.destroy(err);
        }
        await Promise.all(pending);
        throw err;
    } finally {
        cleanup?.();
        cleanupInput?.();
        for (const release of watches) release();
        subscription?.[Symbol.dispose]();
        controller?.abort();
    }
}
export function pipeline(...steps) {
    const callback = steps.pop();
    validateFunction(callback,"callback");
    run(...steps).then(value=>callback(null,value),callback);
    if (steps.length===1 && Array.isArray(steps[0])) return steps[0].at(-1);
    return steps.at(-1);
}
// Node internal/streams/utils uses shared symbols for Web Streams.
const readable=Symbol.for("nodejs.stream.readable"), writable=Symbol.for("nodejs.stream.writable");
const disturbed=Symbol.for("nodejs.stream.disturbed"), errored=Symbol.for("nodejs.stream.errored");
export function isReadable(s) {
    if (s?.[readable]!=null) return s[readable];
    if (typeof s?.readable!=="boolean") return null;
    return !s.destroyed && s.readable && !s.readableEnded &&
        typeof s.on==="function" && (typeof s.pipe==="function" || typeof s.read==="function");
}
export function isWritable(s) {
    if (s?.[writable]!=null) return s[writable];
    if (typeof s?.writable!=="boolean") return null;
    return !s.destroyed && s.writable && !s.writableEnded && typeof s.on==="function" && typeof s.write==="function";
}
export function isDisturbed(s) { return !!(s?.[disturbed] ?? (s?.readableDidRead || s?.readableAborted)); }
export function isErrored(s) { return !!(s?.[errored] ?? s?.readableErrored ?? s?.writableErrored ?? s?.errored); }
const helpers={isReadable,isWritable,isDisturbed,isErrored,getDefaultHighWaterMark,setDefaultHighWaterMark};
for (const type of [Readable,Writable]) Object.assign(type,helpers);
export default {Readable,Writable,Duplex,Transform,PassThrough,pipeline,finished,addAbortSignal,...helpers};
