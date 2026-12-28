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

// Adapted from Node.js v26.15.1 internal/fs/dir, internal/fs/utils and
// internal/fs/promises. Only the worker touches a VFS directory handle.
import {validateInteger,validateFunction,validateBoolean} from "./validators.js";

const kType = Symbol('type');
const UV_DIRENT_FILE = 1, UV_DIRENT_DIR = 2, UV_DIRENT_LINK = 3,
      UV_DIRENT_FIFO = 4, UV_DIRENT_SOCKET = 5, UV_DIRENT_CHAR = 6, UV_DIRENT_BLOCK = 7;
export class Dirent {
  constructor(name, type, path) {
    this.name = name;
    this.parentPath = path;
    this[kType] = type;
  }

  isDirectory() {
    return this[kType] === UV_DIRENT_DIR;
  }

  isFile() {
    return this[kType] === UV_DIRENT_FILE;
  }

  isBlockDevice() {
    return this[kType] === UV_DIRENT_BLOCK;
  }

  isCharacterDevice() {
    return this[kType] === UV_DIRENT_CHAR;
  }

  isSymbolicLink() {
    return this[kType] === UV_DIRENT_LINK;
  }

  isFIFO() {
    return this[kType] === UV_DIRENT_FIFO;
  }

  isSocket() {
    return this[kType] === UV_DIRENT_SOCKET;
  }
}


export function encoded(name, encoding) {
  if (/^utf-?8$/i.test(encoding)) return name;
  const bytes = Buffer.from(name);
  return encoding === "buffer" ? bytes : bytes.toString(encoding);
}
export function pathEncoding(options) {
  if (options != null && typeof options !== "string" && typeof options !== "object")
    throw Object.assign(new TypeError("Expected path options"),{code:"ERR_INVALID_ARG_TYPE"});
  const encoding = typeof options === "string" ? options : options?.encoding ?? "utf8";
  if (encoding !== "buffer" && !Buffer.isEncoding(encoding))
    throw Object.assign(new TypeError("Invalid encoding"),{code:"ERR_INVALID_ARG_VALUE"});
  return encoding;
}
export function optionsFor(options) {
  const encoding = pathEncoding(options);
  const recursive = options?.recursive ?? false;
  validateBoolean(recursive,"options.recursive");
  const size = options?.bufferSize ?? 32;
  validateInteger(size,"options.bufferSize",1);
  if (size > 0xffffffff) throw Object.assign(new RangeError("bufferSize"),{code:"ERR_OUT_OF_RANGE"});
  return {encoding,recursive,bufferSize:Math.min(size,128)};
}

function complete(promise, callback) {
  if (callback === undefined) return promise;
  promise.then(value=>process.nextTick(callback,null,value),err=>process.nextTick(callback,err));
}
function closedError() {
  return Object.assign(Error("Directory handle was closed"),{code:"ERR_DIR_CLOSED"});
}

export class Dir {
  #handle;
  #path;
  #current;
  #options;
  #closed = false;
  #busy = 0;
  #tail = Promise.resolve();
  #bufferedEntries = [];
  #index = 0;
  #pending = [];
  #eof = false;

  constructor(handle,path,options) {
    if (handle == null) throw new TypeError("Missing directory handle");
    this.#handle = handle;
    this.#path = this.#current = path;
    this.#options = options;
  }
  get path() { return this.#path; }

  // Keep one native cursor for recursive walks. Only pending directory
  // paths and the current batch are retained when a caller pauses.
  #batch(entries) {
    this.#bufferedEntries = entries;
    this.#index = 0;
    if (entries.length) return false;
    if (!this.#pending.length) { this.#eof = true; return false; }
    this.#current = this.#pending.pop();
    return true;
  }
  #take() {
    if (this.#eof) return null;
    const {encoding,recursive,join} = this.#options;
    const name = this.#bufferedEntries[this.#index++];
    const directory = this.#bufferedEntries[this.#index++];
    if (recursive && directory) this.#pending.push(join(this.#current,name));
    return new Dirent(encoded(name,encoding),directory ? UV_DIRENT_DIR : UV_DIRENT_FILE,this.#current);
  }

  async #next() {
    while (!this.#eof && this.#index >= this.#bufferedEntries.length) {
      if (this.#batch(await this.#handle.read(this.#options.bufferSize)))
        await this.#handle.move(this.#current);
    }
    return this.#take();
  }
  #checkSync() {
    if (this.#closed) throw closedError();
    if (this.#busy) throw Object.assign(Error("Cannot do synchronous work on directory handle with concurrent asynchronous operations"),
      {code:"ERR_DIR_CONCURRENT_OPERATION"});
  }
  readSync() {
    this.#checkSync();
    while (!this.#eof && this.#index >= this.#bufferedEntries.length) {
      if (this.#batch(this.#handle.readSync(this.#options.bufferSize)))
        this.#handle.moveSync(this.#current);
    }
    return this.#take();
  }
  closeSync() {
    this.#checkSync();
    this.#closed = true;
    this.#bufferedEntries = this.#pending = [];
    this.#handle.closeSync();
  }
  [Symbol.dispose]() {
    if (!this.#closed) this.closeSync();
  }

  read(callback) {
    if (callback !== undefined) validateFunction(callback,"callback");
    if (this.#closed) return complete(Promise.reject(closedError()),callback);
    ++this.#busy;
    const task = this.#tail.then(()=>this.#next()).finally(()=>{ --this.#busy; });
    this.#tail = task.catch(()=>{});
    return complete(task,callback);
  }
  close(callback) {
    if (callback !== undefined) validateFunction(callback,"callback");
    if (this.#closed) return complete(Promise.reject(closedError()),callback);
    this.#closed = true;
    return complete(this.#tail.then(()=>{
      this.#bufferedEntries = this.#pending = [];
      return this.#handle.close();
    }),callback);
  }
  async* entries() {
    try {
      while (true) {
        const result = await this.read();
        if (result === null) {
          break;
        }
        yield result;
      }
    } finally {
      if (!this.#closed) await this.close();
    }
  }


  async [Symbol.asyncDispose ?? Symbol.for("nodejs.asyncDispose")]() {
    if (!this.#closed) await this.close();
  }
}
Dir.prototype[Symbol.asyncIterator] = Dir.prototype.entries;

export async function openDirectory(path,options,open) {
  const opts = optionsFor(options);
  if (opts.recursive) opts.join = (await import("node:path")).join;
  return new Dir(await open(path),path,opts);
}

// Adapted from readdirRecursiveWithPermissionModel. Keep paths in UTF-8
// until each result is emitted so encoded names never feed back into VFS.
export function listing(path,options,join) {
  const {recursive,encoding} = optionsFor(options);
  const typed = !!options?.withFileTypes;
  const results = [];
  const dirs = [path], prefixes = [""];
  return {
    dirs,
    add(i,name,directory,entry) {
      const relative = prefixes[i]+name;
      if (recursive && directory) {
        dirs.push(join(dirs[i],name));
        prefixes.push(relative+"/");
      }
      if (typed) {
        entry ??= new Dirent(name,directory ? UV_DIRENT_DIR : UV_DIRENT_FILE,dirs[i]);
        entry.name = encoded(name,encoding);
        results.push(entry);
      } else {
        results.push(encoded(relative,encoding));
      }
    },
    finish() {
      if (!recursive && !typed) results.sort(encoding==="buffer" ? Buffer.compare : undefined);
      return results;
    }
  };
}
export async function collectDirectory(path,options,open) {
  const list=listing(path,options,options?.recursive && (await import("node:path")).join);
  for (let i=0;i<list.dirs.length;++i) {
    const dir = await open(list.dirs[i]);
    for await (const entry of dir) list.add(i,entry.name,entry.isDirectory(),entry);
  }
  return list.finish();
}
