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

// Adapted from Node.js v26.15.1 internal/webstreams/adapters.
// Use node:stream.finished for each half independently. Worker-backed
// destinations finish only after publishing or discarding the stage.
import {Readable,Writable,Duplex,finished} from "node:stream";
import {validateObject,validateBoolean,ERR_INVALID_ARG_TYPE,AbortError} from "./validators.js";

// A controller error alone doesn't notify the underlying source or sink.
// When addAbortSignal targets an adapter, destroy its Node owner and let
// finished() forward the error after pending I/O has been cleaned up.
const controllerError=Symbol.for("nodejs.stream.controllerError");
function owned(stream,owner) {
    Object.defineProperty(stream,controllerError,{
        configurable:true,
        value(error){owner.destroy(error);}
    });
    return stream;
}

function toReadable(source,options={}) {
    if (!(source instanceof Readable)) throw new ERR_INVALID_ARG_TYPE("source","Readable");
    validateObject(options,"options");
    const {type}=options;
    if (type!==undefined && type!=="bytes")
        throw Object.assign(new TypeError("Invalid stream type"),{code:"ERR_INVALID_ARG_VALUE"});
    const highWaterMark=source.readableHighWaterMark;
    const strategy=type==="bytes" ? {highWaterMark} : options.strategy ??
        (source.readableObjectMode ? new CountQueuingStrategy({highWaterMark}) :
         {highWaterMark,size:chunk=>chunk.byteLength ?? chunk.length});
    let controller, canceled=false;
    const stream=new ReadableStream({
        type,
        start(c) { controller=c; },
        pull() { source.resume(); },
        cancel(reason) {
            canceled=true;
            source.destroy(reason);
        }
    },strategy);
    function onData(chunk) {
        if (canceled) return;
        try {
            // A byte controller transfers its input. Buffers and subviews
            // may still be visible to another pipe or to the producer.
            if (type==="bytes" || (!source.readableObjectMode && Buffer.isBuffer(chunk)))
                chunk=new Uint8Array(chunk);
            controller.enqueue(chunk);
            if (controller.desiredSize<=0) source.pause();
        } catch (error) { source.destroy(error); }
    }
    finished(source,{writable:false},error=>{
        delete stream[controllerError];
        source.off("data",onData);
        if (canceled) return;
        canceled=true;
        if (error) return controller.error(error);
        controller.close();
        if (type==="bytes") controller.byobRequest?.respond(0);
    });
    if (source.readable) {
        source.on("data",onData);
        source.pause();
    }
    return owned(stream,source);
}

function toWritable(dest) {
    if (typeof dest?.write!=="function" || typeof dest.on!=="function")
        throw new ERR_INVALID_ARG_TYPE("dest","Writable");
    if (dest.destroyed || dest.writableEnded || dest.writable===false) {
        const closed=new WritableStream();
        closed.close();
        return closed;
    }
    const highWaterMark=dest.writableHighWaterMark ?? 16384;
    const strategy=dest.writableObjectMode ? new CountQueuingStrategy({highWaterMark}) :
        {highWaterMark,size:chunk=>chunk?.byteLength ?? chunk?.length ?? 1};
    let controller,drain,closed,aborted;
    function onDrain() {
        drain?.resolve();
        drain=undefined;
    }
    finished(dest,{readable:false},error=>{
        delete stream[controllerError];
        dest.off("drain",onDrain);
        if (aborted) return aborted.resolve();
        if (closed && !error) return closed.resolve();
        error ??= new AbortError();
        drain?.reject(error);
        closed?.reject(error);
        controller.error(error);
    });
    dest.on("drain",onDrain);
    const stream=new WritableStream({
        start(c) { controller=c; },
        write(chunk) {
            if (!dest.writableObjectMode && chunk instanceof ArrayBuffer) chunk=new Uint8Array(chunk);
            try {
                if (!dest.write(chunk) && dest.writableNeedDrain) {
                    drain=Promise.withResolvers();
                    return drain.promise;
                }
            } catch (error) {
                dest.destroy(error);
                throw error;
            }
        },
        abort(reason) {
            if (dest.closed) return;
            aborted=Promise.withResolvers();
            dest.destroy(reason);
            return aborted.promise;
        },
        close() {
            closed=Promise.withResolvers();
            dest.end();
            return closed.promise;
        }
    },strategy);
    return owned(stream,dest);
}

function toPair(stream,options={}) {
    if (!(stream instanceof Duplex)) throw new ERR_INVALID_ARG_TYPE("stream","Duplex");
    validateObject(options,"options");
    return {
        readable:toReadable(stream,{type:options.readableType ?? options.type}),
        writable:toWritable(stream)
    };
}

function fromPair(pair,options={}) {
    validateObject(pair,"pair");
    if (typeof pair.readable?.getReader!=="function")
        throw new ERR_INVALID_ARG_TYPE("pair.readable","ReadableStream");
    return adaptWriter(pair.writable,options,pair.readable);
}
function fromWritable(sink,options={}) { return adaptWriter(sink,options); }
function adaptWriter(sink,options,source) {
    if (typeof sink?.getWriter!=="function") throw new ERR_INVALID_ARG_TYPE("sink","WritableStream");
    validateObject(options,"options");
    const {highWaterMark,objectMode=false,decodeStrings=true,signal}=options;
    validateBoolean(objectMode,"options.objectMode");
    validateBoolean(decodeStrings,"options.decodeStrings");
    const writer=sink.getWriter();
    let closed=false,writable,reader;
    try {
        reader=source?.getReader();
        const Target=reader ? Duplex : Writable;
        writable=new Target({
            highWaterMark,objectMode,decodeStrings,signal,
            allowHalfOpen:options.allowHalfOpen ?? false,
            encoding:options.encoding,
            read() {
                reader.read().then(({value,done})=>{
                    if (!this.destroyed) this.push(done ? null : value);
                }).catch(error=>this.destroy(error));
            },
            write(chunk,encoding,callback) {
                // Writable already serializes calls, including corked writes.
                // A zero highWaterMark never resolves ready before the first write.
                writer.write(chunk).then(()=>callback(),callback);
            },
            final(callback) {
                writer.close().then(()=>callback(),callback);
            },
            destroy(error,callback) {
                const done=()=>callback(error);
                if (reader) {
                    Promise.allSettled([reader.cancel(error),closed ? undefined : writer.abort(error)]).then(done);
                } else if (closed) done();
                else (error==null ? writer.close() : writer.abort(error)).then(done,done);
            }
        });
    } catch (error) {
        reader?.releaseLock();
        writer.releaseLock();
        throw error;
    }
    reader?.closed.catch(error=>writable.destroy(error));
    writer.closed.then(()=>{
        closed=true;
        if (!writable.writableEnded)
            writable.destroy(Object.assign(Error("Premature close"),{code:"ERR_STREAM_PREMATURE_CLOSE"}));
    },error=>{
        closed=true;
        writable.destroy(error);
    });
    return writable;
}
export default {toReadable,toWritable,fromWritable,toPair,fromPair};
