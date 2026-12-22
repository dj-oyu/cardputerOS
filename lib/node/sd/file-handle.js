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

// Adapted from Node.js v26.15.1 internal/fs/promises.js.
// Each handle serializes requests against one worker-owned file or stage.
import EventEmitter from "node:events";
import {validateObject,validateBoolean,validateInteger,validateAbortSignal,AbortError,ERR_INVALID_ARG_TYPE,kEmptyObject} from "./validators.js";
import {StringDecoder} from "node:string_decoder";

// Node internal/fs/utils.stringToFlags with the supported cz/vfs.h flags.
export const constants = Object.freeze({
  O_RDONLY:0, O_WRONLY:1, O_RDWR:2, O_CREAT:0x40, O_EXCL:0x80,
  O_TRUNC:0x200, O_APPEND:0x400, F_OK:0,
  COPYFILE_EXCL:1, COPYFILE_FICLONE:2, COPYFILE_FICLONE_FORCE:4
});
const {O_RDONLY,O_WRONLY,O_RDWR,O_CREAT,O_EXCL,O_TRUNC,O_APPEND} = constants;
export function stringToFlags(flags) {
  if (flags == null) return O_RDONLY;
  switch (flags) {
    case 'r': return O_RDONLY;
    case 'r+': return O_RDWR;
    case 'w': return O_TRUNC | O_CREAT | O_WRONLY;
    case 'wx': case 'xw': return O_TRUNC | O_CREAT | O_WRONLY | O_EXCL;
    case 'w+': return O_TRUNC | O_CREAT | O_RDWR;
    case 'wx+': case 'xw+': return O_TRUNC | O_CREAT | O_RDWR | O_EXCL;
    case 'a': return O_APPEND | O_CREAT | O_WRONLY;
    case 'ax': case 'xa': return O_APPEND | O_CREAT | O_WRONLY | O_EXCL;
    case 'a+': return O_APPEND | O_CREAT | O_RDWR;
    case 'ax+': case 'xa+': return O_APPEND | O_CREAT | O_RDWR | O_EXCL;
  }
  if (typeof flags === 'number' && allowedFlags.has(flags)) return flags;
  throw Object.assign(new TypeError("Unsupported open flags"), {code:"ERR_INVALID_ARG_VALUE"});
}
const allowedFlags = new Set(["r","r+","w","w+","wx","wx+","a","a+","ax","ax+"].map(stringToFlags));

const isArrayBufferView = ArrayBuffer.isView;

// Adapted from internal/fs/utils and internal/fs/promises. SD handles
// provide bounded reads and staged writes in place of binding calls.
export function checkAborted(signal) {
  if (signal?.aborted) throw new AbortError(undefined, {cause:signal.reason});
}
export function fileOptions(options, defaultFlag) {
  const encoding = typeof options === "string" ? options : options?.encoding;
  const signal = options?.signal;
  const flag = options?.flag;
  if ((defaultFlag == null && flag != null) || options?.mode != null)
    throw new TypeError("Unsupported file option");
  if (encoding && !Buffer.isEncoding(encoding))
    throw Object.assign(new TypeError("Invalid encoding: "+encoding), {code:"ERR_INVALID_ARG_VALUE"});
  validateAbortSignal(signal,"options.signal");
  checkAborted(signal);
  return {encoding,signal,flag:flag ?? defaultFlag};
}
export function isCustomIterable(obj) {
  return typeof obj !== "string" && !isArrayBufferView(obj) &&
    (typeof obj?.[Symbol.iterator] === "function" || typeof obj?.[Symbol.asyncIterator] === "function");
}
export async function readFileHandle(io, {encoding,signal}) {
  const decoder = encoding && new StringDecoder(encoding);
  const chunks = [];
  for (;;) {
    checkAborted(signal);
    const chunk = await io.read(65536);
    checkAborted(signal);
    if (!chunk.length) break;
    chunks.push(decoder ? decoder.write(chunk) : chunk);
  }
  if (decoder) {
    const last = decoder.end();
    if (last) chunks.push(last);
    return chunks.join("");
  }
  return chunks.length === 1 ? chunks[0] : Buffer.concat(chunks);
}
async function writeFileHandle(io, data, {encoding,signal}) {
  if (isCustomIterable(data)) {
    for await (const buf of data) {
      checkAborted(signal);
      const bytes = isArrayBufferView(buf) ? buf : Buffer.from(buf,encoding || "utf8");
      await io.write(new Uint8Array(bytes.buffer,bytes.byteOffset,bytes.byteLength),null,signal);
      checkAborted(signal);
    }
  } else {
    if (typeof data === "string") data = Buffer.from(data,encoding || "utf8");
    if (data instanceof ArrayBuffer) data = new Uint8Array(data);
    validateBuffer(data);
    await io.write(new Uint8Array(data.buffer,data.byteOffset,data.byteLength),null,signal);
  }
  checkAborted(signal);
}
export function validateBuffer(value) {
  if (!isArrayBufferView(value)) throw new ERR_INVALID_ARG_TYPE("buffer","ArrayBufferView");
}
function validateRange(offset, length, size) {
  validateInteger(length, "length", 0);
  if (offset > size || length > size - offset)
    throw Object.assign(new RangeError("offset + length exceeds buffer"), {code:"ERR_OUT_OF_RANGE"});
}
function badFd() {
  return Object.assign(Error("File not open for this operation"), {code:"EBADF"});
}
// internal/fs/promises.ftruncate normalizes negative lengths to zero.
export function truncateLength(len = 0) {
  validateInteger(len, "len");
  if (len > 0xffffffff)
    throw Object.assign(new RangeError("Length exceeds FAT32 file size"), {code:"EFBIG"});
  return Math.max(0, len);
}
// Worker slots 0..15 are reused immediately. Keep public descriptors
// separate and register only handles whose fd is actually requested.
const descriptors=new Map();
let ReadStream,WriteStream,Interface;
export const releaseLines=Symbol("releaseLines");
export const streamWriter=Symbol("streamWriter");
function busy() { return Object.assign(Error("File operation pending"),{code:"EBUSY",errno:-16}); }
let nextFd=3;
export const readChunk=Symbol("readChunk");
export const syncOperation=Symbol("syncOperation");
export function descriptor(fd,syscall) {
  validateInteger(fd,"fd",0);
  const handle=descriptors.get(fd);
  if (!handle) throw Object.assign(badFd(),{errno:-9,syscall});
  return handle;
}
export class FileHandle extends EventEmitter {
  #fd;
  #io;
  #tail = Promise.resolve();
  #closing;
  #failure;
  #pending=0;
  #writer=false;
  #webLocked=false;
  #discard=false;
  constructor(io) { super(); this.#io = io; }
  get fd() {
    if (this.#closing) return -1;
    if (this.#fd===undefined) {
      this.#fd=nextFd++;
      descriptors.set(this.#fd,this);
    }
    return this.#fd;
  }
  #run(method, operation) {
    if (this.#closing) return Promise.reject(badFd());
    this.#pending++;
    const task = this.#tail.then(() => {
      if (this.#failure) throw this.#failure;
      if (!this.#io[method]) throw badFd();
      return operation(this.#io);
    });
    this.#tail = task.then(()=>{this.#pending--;},err => {
      this.#pending--;
      if (this.#io.write) this.#failure = err || Error("Write failed");
    });
    return task;
  }
  [syncOperation](method,operation) {
    if (this.#closing) throw badFd();
    if (this.#pending || this.#writer) throw busy();
    if (method==="close") {
      descriptors.delete(this.#fd);
      this.#closing=Promise.resolve();
      try {
        operation(this.#io,!this.#failure);
        if (this.#failure) throw this.#failure;
      } finally {
        this.#io.release();
        this.#io=this.#tail=undefined;
        this.emit("close");
      }
      return;
    }
    if (this.#failure) throw this.#failure;
    if (!this.#io[method]) throw badFd();
    this.#pending++;
    try { return operation(this.#io); }
    catch (err) {
      if (this.#io.write) this.#failure=err || Error("Write failed");
      throw err;
    } finally { this.#pending--; }
  }
  read(...args) { return this.#run("read", io => read(io, ...args)); }
  // ReadStream takes ownership of the worker's Buffer directly.
  [readChunk](size,position) { return this.#run("read",io=>io.read(size,position)); }
  readableWebStream(options=kEmptyObject) {
    if (this.#closing || this.#webLocked)
      throw Object.assign(Error("The FileHandle is "+(this.#closing ? "closed" : "locked")),
                          {code:"ERR_INVALID_STATE"});
    this.#webLocked=true;
    validateObject(options,"options");
    const {autoClose=false}=options;
    validateBoolean(autoClose,"options.autoClose");

    // As in Node's FileHandle, the lock lasts for the handle's lifetime.
    // The worker owns the in-flight buffer. Never lend it a BYOB view
    // that a concurrent cancel or releaseLock could detach.
    let controller;
    const detach=()=>{
      this.off("close",onclose);
      controller=undefined;
    };
    const onclose=()=>{
      const c=controller;
      detach();
      c.close();
      c.byobRequest?.respond(0);
    };
    const done=()=>{
      detach();
      if (autoClose) return this.close();
    };
    const stream=new ReadableStream({
      type:"bytes",
      start(c) { controller=c; },
      pull:async c=>{
        const view=c.byobRequest?.view;
        try {
          const chunk=await this[readChunk](view ? Math.min(view.byteLength,65536) : 16384);
          if (!controller) return;
          if (!chunk.length) {
            onclose();
            if (autoClose) await this.close();
          } else if (view && c.byobRequest?.view===view) {
            view.set(chunk);
            c.byobRequest.respond(chunk.length);
          } else {
            c.enqueue(chunk);
          }
        } catch (err) {
          if (controller) await done();
          throw err;
        }
      },
      cancel:done
    });
    this.once("close",onclose);
    return stream;
  }
  createReadStream(options) {
    if (this.#closing) throw badFd();
    ReadStream ??= import.meta.readStream();
    return new ReadStream(undefined,{...options,fd:this});
  }
  readLines(options) {
    Interface ??= import.meta.readline().Interface;
    const input=this.createReadStream(options);
    const lines=new Interface({input,crlfDelay:Infinity});
    // The input belongs to this interface. Stop pulling on early return,
    // and settle pending line reads if the handle is closed externally.
    input.once("close",()=>lines.close());
    lines.once("close",()=>input[releaseLines]());
    return lines;
  }
  createWriteStream(options) {
    if (this.#closing) throw badFd();
    WriteStream ??= import.meta.writeStream();
    return new WriteStream(undefined,{...options,fd:this});
  }
  [streamWriter]() {
    if (this.#closing || !this.#io.write) throw badFd();
    if (this.#writer) throw busy();
    this.#writer=true;
    return {
      write:(entries,pos,sink)=>this.#run("write",io=>io.streamWrite(entries,pos,sink)),
      release:discard=>{
        this.#discard ||= discard;
        this.#writer=false;
      }
    };
  }
  write(...args) { return this.#run("write", io => write(io, ...args)); }
  readv(buffers, position) { return this.#run("read", io => readv(io, buffers, position)); }
  writev(buffers, position) { return this.#run("write", io => writev(io, buffers, position)); }
  sync() { return this.#run("sync", io => io.sync()); }
  stat(options) { return this.#run("stat",io=>io.stat(options)); }
  datasync() { return this.sync(); }
  truncate(len = 0) {
    return this.#run("truncate", io => io.truncate(truncateLength(len)));
  }
  appendFile(data, options) { return this.writeFile(data, options); }
  readFile(options) {
    return this.#run("read", io => readFileHandle(io,fileOptions(options)));
  }
  writeFile(data, options) {
    // A handle's access mode is fixed at open time.
    return this.#run("write", io => writeFileHandle(io,data,fileOptions(options,"w")));
  }
  async [Symbol.asyncDispose]() {
    await this.close();
  }
  // close can be passed around unbound. Drop the closure's reference to
  // its owner after close starts, retaining only the shared completion.
  static #closer(owner) {
    let completion;
    return () => {
      if (owner?.#writer) return Promise.reject(busy());
      if (owner) {
        completion=owner.#close();
        owner=undefined;
      }
      return completion;
    };
  }
  close = FileHandle.#closer(this);
  #close() {
    if (this.#closing) return this.#closing;
    if (this.#fd!==undefined) descriptors.delete(this.#fd);
    this.#closing = this.#tail.then(async () => {
      try { await this.#io.close(!this.#failure && !this.#discard); }
      finally { this.#io=this.#tail=undefined; }
      if (this.#failure) throw this.#failure;
    });
    this.emit("close");
    return this.#closing;
  }
}
export function readParams(bufferOrParams, offset, length, position) {
  let buffer = bufferOrParams;
  if (!isArrayBufferView(buffer)) {
    // This is fh.read(params)
    if (bufferOrParams != null) {
      validateObject(bufferOrParams, 'options');
    }
    ({
      buffer = Buffer.alloc(16384),
      offset = 0,
      length = buffer.byteLength - offset,
      position = null,
    } = bufferOrParams ?? kEmptyObject);

    validateBuffer(buffer);
  }

  if (offset !== null && typeof offset === 'object') {
    // This is fh.read(buffer, options)
    ({
      offset = 0,
      length = buffer.byteLength - offset,
      position = null,
    } = offset);
  }

  if (offset == null) {
    offset = 0;
  } else {
    validateInteger(offset, 'offset', 0);
  }

  length ??= buffer.byteLength - offset;
  if (position == null) {
    position = -1;
  } else {
    validateInteger(position, 'position', -1);
  }

  validateRange(offset, length, buffer.byteLength);
  return {buffer,offset,length,position};
}
async function read(handle,...args) {
  const {buffer,offset,length,position}=readParams(...args);
  if (length===0) return { __proto__: null, bytesRead: 0, buffer };
  const chunk = await handle.read(Math.min(length, 65536), position);
  const bytesRead = chunk.length;
  new Uint8Array(buffer.buffer, buffer.byteOffset + offset, length).set(chunk);
  return { __proto__: null, bytesRead, buffer };
}
export function writeParams(buffer, offsetOrOptions, length, position) {
  let offset = offsetOrOptions;
  if (isArrayBufferView(buffer)) {
    if (typeof offset === 'object') {
      ({
        offset = 0,
        length = buffer.byteLength - offset,
        position = null,
      } = offsetOrOptions ?? kEmptyObject);
    }

    if (offset == null) {
      offset = 0;
    } else {
      validateInteger(offset, 'offset', 0);
    }
    if (typeof length !== 'number')
      length = buffer.byteLength - offset;
    if (typeof position !== 'number')
      position = null;
    validateRange(offset, length, buffer.byteLength);
    if (position != null) validateInteger(position, "position", -1);
    return {bytes:new Uint8Array(buffer.buffer, buffer.byteOffset + offset, length),position};
  }
  if (typeof buffer !== "string") throw new ERR_INVALID_ARG_TYPE("buffer","string or ArrayBufferView");
  if (offset != null) validateInteger(offset, "position", -1);
  const {encoding} = fileOptions(length);
  return {bytes:Buffer.from(buffer,encoding),position:offset};
}
async function write(handle,buffer,...args) {
  const {bytes,position}=writeParams(buffer,...args);
  const bytesWritten = await handle.write(bytes, position);
  return { __proto__: null, bytesWritten, buffer };
}

// Node internal/fs/utils and internal/fs/promises. Use the same bounded
// worker transfers as read/write instead of allocating a joined buffer.
export function validateBufferArray(buffers, propName = "buffers") {
  if (!Array.isArray(buffers))
    throw new ERR_INVALID_ARG_TYPE(propName, "ArrayBufferView[]");
  for (let i = 0; i < buffers.length; i++) {
    if (!isArrayBufferView(buffers[i]))
      throw new ERR_INVALID_ARG_TYPE(propName, "ArrayBufferView[]");
  }
  return buffers.slice();
}

async function readv(handle, buffers, position) {
  const views = validateBufferArray(buffers);
  if (typeof position !== 'number') position = null;
  let bytesRead = 0;
  for (const view of views) {
    let offset = 0;
    const size = view.byteLength;
    while (offset < size) {
      const pos = position == null || position === -1 ? null : position + bytesRead;
      const result = await read(handle, view, offset, size - offset, pos);
      if (!result.bytesRead) return { __proto__: null, bytesRead, buffers };
      offset += result.bytesRead;
      bytesRead += result.bytesRead;
    }
  }
  return { __proto__: null, bytesRead, buffers };
}

async function writev(handle, buffers, position) {
  const views = validateBufferArray(buffers);
  if (typeof position !== 'number') position = null;
  let bytesWritten = 0;
  for (const view of views) {
    const pos = position == null || position === -1 ? null : position + bytesWritten;
    const result = await write(handle, view, 0, view.byteLength, pos);
    bytesWritten += result.bytesWritten;
  }
  return { __proto__: null, bytesWritten, buffers };
}
