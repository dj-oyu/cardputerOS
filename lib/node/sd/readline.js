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


// Node.js v26.15.1 internal/readline/{interface,callbacks,promises,utils}
// and readline/promises, adapted for byte streams and the shell console.
import EventEmitter,{on,addAbortListener} from "node:events";
import {StringDecoder} from "node:string_decoder";
import {validateInteger,validateBoolean,validateFunction,validateAbortSignal,
        ERR_INVALID_ARG_TYPE,AbortError} from "./validators.js";

const lineEnding=/\r?\n|\r(?!\n)|\u2028|\u2029/g;
const closedError=()=>Object.assign(Error("readline was closed"),{code:"ERR_USE_AFTER_CLOSE"});
const invalid=name=>Object.assign(new TypeError("Invalid "+name),{code:"ERR_INVALID_ARG_VALUE"});

class Interface extends EventEmitter {
  #decoder=new StringDecoder("utf8");
  #iterator;
  #pending="";
  #resuming=false;
  #abort;
  #questionAbort;
  #reject;
  #onError=e=>this.emit("error",e);
  #onData=b=>this.#consume(this.#decoder.write(b));
  #onEnd=()=>{
    const tail=this.#decoder.end();
    if (tail) this._lineBuffer=(this._lineBuffer || "")+tail;
    if (this._lineBuffer) this._onLine(this._lineBuffer);
    this.close();
  };
  constructor(input,output,completer,terminal) {
    super();
    const opts=input?.input ? input : {input,output,terminal};
    if (typeof opts.input?.on!=="function") throw new ERR_INVALID_ARG_TYPE("input","Readable");
    if (opts.terminal) throw Object.assign(Error("Raw terminal editing unavailable"),{code:"ERR_NOT_SUPPORTED"});
    validateAbortSignal(opts.signal,"signal");
    this.input=opts.input;
    this.output=opts.output;
    this.terminal=false;
    this.closed=this.paused=false;
    this.crlfDelay=Math.max(100,opts.crlfDelay || 100);
    this.setPrompt(opts.prompt ?? "> ");
    this.input.on("error",this.#onError);
    this.input.on("end",this.#onEnd);
    this.input.on("data",this.#onData);
    if (opts.signal) this.#abort=addAbortListener(opts.signal,()=>this.close());
    this.input.resume();
  }
  #consume(text) {
    // Bound the burst of line events even for an SD block of empty lines.
    // The iterator can pause input without losing the rest of that block.
    for (let i=0;i<text.length && !this.closed;) {
      if (this.#iterator && this.paused) { this.#pending=text.slice(i); return; }
      const end=this.#iterator ? i+1024 : text.length;
      this._split(text.slice(i,end));
      i=end;
    }
  }
  _split(string) {
    if (
      this._sawReturnAt &&
      performance.now() - this._sawReturnAt <= this.crlfDelay
    ) {
      if (string.codePointAt(0) === 10) string = string.slice(1);
      this._sawReturnAt = 0;
    }

    if (!string) {
      return;
    }

    // Split the new string chunk, not the entire line buffer: a single
    // split pass avoids allocating a match object per line ending.
    // When the chunk contains none of the rare line endings, a plain
    // string split is much cheaper than the regular expression.
    const lines =
      string.includes('\r') ||
      string.includes('\u2028') ||
      string.includes('\u2029') ?
        string.split(lineEnding) :
        string.split('\n');
    const lastIndex = lines.length - 1;
    if (lastIndex === 0) {
      // No line endings this time, save what we have for next time.
      if (this._lineBuffer) {
        this._lineBuffer += string;
      } else {
        this._lineBuffer = string;
      }
      return;
    }

    this._sawReturnAt = string.endsWith('\r') ?
      performance.now() :
      0;

    let first = lines[0];
    if (this._lineBuffer) {
      first = this._lineBuffer + first;
    }
    // Either '' or (conceivably) the unfinished portion of the next line
    this._lineBuffer = lines[lastIndex];
    this._onLine(first);
    for (let i = 1; i < lastIndex; i++) {
      this._onLine(lines[i]);
    }
  }
  _question(query, cb) {
    if (this.closed) {
      throw closedError();
    }
    if (this._callback) {
      this.prompt();
    } else {
      this._oldPrompt = this._prompt;
      this.setPrompt(query);
      this._callback = cb;
      this.prompt();
    }
  }
  _onLine(line) {
    if (this.closed) return;
    if (this._callback) {
      const cb = this._callback;
      this._callback = null;
      this.setPrompt(this._oldPrompt);
      cb(line);
    } else {
      this.emit('line', line);
    }
  }

  setPrompt(prompt) { this._prompt=prompt; }
  getPrompt() { return this._prompt; }
  prompt() {
    if (this.paused) this.resume();
    this.output?.write(this._prompt);
  }
  write(data) {
    if (this.paused) this.resume();
    if (data!==undefined) this.#onData(data);
  }
  pause() {
    if (this.closed) throw closedError();
    if (!this.paused) {
      this.paused=true;
      this.input.pause();
      this.emit("pause");
    }
    return this;
  }
  resume() {
    if (this.closed) throw closedError();
    if (this.paused) {
      this.paused=false;
      this.emit("resume");
      if (!this.#pending) this.input.resume();
      else if (!this.#resuming) {
        // Let events.on finish clearing its paused flag before emitting
        // another burst. Otherwise the next high-water mark is missed.
        this.#resuming=true;
        process.nextTick(()=>{
          this.#resuming=false;
          if (this.paused || this.closed) return;
          const pending=this.#pending;
          this.#pending="";
          this.#consume(pending);
          if (!this.paused && !this.closed) this.input.resume();
        });
      }
    }
    return this;
  }
  close() {
    if (this.closed) return;
    this.pause();
    if (this.closed) return;
    this.closed=true;
    this.input.off("error",this.#onError);
    this.input.off("end",this.#onEnd);
    this.input.off("data",this.#onData);
    this.#abort?.[Symbol.dispose]();
    this.#questionAbort?.[Symbol.dispose]();
    this.#reject?.(closedError());
    this._callback=this.#reject=undefined;
    this.#pending="";
    this.emit("close");
  }
  [Symbol.dispose]() { this.close(); }
  [Symbol.asyncIterator]() {
    if (this.closed && !this.#iterator) return (async function*(){})();
    if (!this.#iterator) {
      const iterator=this.#iterator=on(this,"line",{close:["close"],highWaterMark:1024,
          [Symbol.for("nodejs.events.firstEventParam")]:true});
      const finish=iterator.return.bind(iterator);
      iterator.return=()=>{this.close();return finish();};
    }
    return this.#iterator;
  }
  question(query,options,cb) {
    if (typeof options==="function") cb=options;
    validateFunction(cb,"callback");
    this._ask(query,options,cb);
  }
  _ask(query,options,cb,reject) {
    if (this.closed) throw closedError();
    const signal=options?.signal;
    validateAbortSignal(signal,"options.signal");
    const cancel=()=>reject?.(new AbortError(undefined,{cause:signal.reason}));
    if (signal?.aborted) return cancel();
    if (this._callback) return this.prompt();
    this.#reject=reject;
    if (signal) this.#questionAbort=addAbortListener(signal,()=>{
      this._callback=this.#reject=undefined;
      this.setPrompt(this._oldPrompt);
      cancel();
    });
    this._question(query,answer=>{
      this.#questionAbort?.[Symbol.dispose]();
      this.#questionAbort=this.#reject=undefined;
      cb(answer);
    });
  }
}
class PromiseInterface extends Interface {
  question(query,options) {
    return new Promise((resolve,reject)=>this._ask(query,options,resolve,reject));
  }
}
Interface.prototype.question[Symbol.for("nodejs.util.promisify.custom")]=PromiseInterface.prototype.question;
function createInterface(...args) { return new Interface(...args); }
function CSI(strings,...args) {
  let ret="\x1b[";
  for (let n=0;n<strings.length;n++) {
    ret+=strings[n];
    if (n<args.length) ret+=args[n];
  }
  return ret;
}
const kClearToLineBeginning=CSI`1K`, kClearToLineEnd=CSI`0K`, kClearLine=CSI`2K`, kClearScreenDown=CSI`0J`;
function cursorTo(stream, x, y, callback) {
  if (callback !== undefined) {
    validateFunction(callback, 'callback');
  }

  if (typeof y === 'function') {
    callback = y;
    y = undefined;
  }

  if (Number.isNaN(x)) throw invalid('x');
  if (Number.isNaN(y)) throw invalid('y');

  if (stream == null || (typeof x !== 'number' && typeof y !== 'number')) {
    if (typeof callback === 'function') process.nextTick(callback, null);
    return true;
  }

  if (typeof x !== 'number') throw Object.assign(new TypeError("Invalid cursor position"),{code:"ERR_INVALID_CURSOR_POS"});

  const data = typeof y !== 'number' ? CSI`${x + 1}G` : CSI`${y + 1};${x + 1}H`;
  return stream.write(data, callback);
}

/**
 * moves the cursor relative to its current location
 */

function moveCursor(stream, dx, dy, callback) {
  if (callback !== undefined) {
    validateFunction(callback, 'callback');
  }

  if (stream == null || !(dx || dy)) {
    if (typeof callback === 'function') process.nextTick(callback, null);
    return true;
  }

  let data = '';

  if (dx < 0) {
    data += CSI`${-dx}D`;
  } else if (dx > 0) {
    data += CSI`${dx}C`;
  }

  if (dy < 0) {
    data += CSI`${-dy}A`;
  } else if (dy > 0) {
    data += CSI`${dy}B`;
  }

  return stream.write(data, callback);
}

/**
 * clears the current line the cursor is on:
 *   -1 for left of the cursor
 *   +1 for right of the cursor
 *    0 for the entire line
 */

function clearLine(stream, dir, callback) {
  if (callback !== undefined) {
    validateFunction(callback, 'callback');
  }

  if (stream === null || stream === undefined) {
    if (typeof callback === 'function') process.nextTick(callback, null);
    return true;
  }

  const type =
    dir < 0 ? kClearToLineBeginning : dir > 0 ? kClearToLineEnd : kClearLine;
  return stream.write(type, callback);
}

/**
 * clears the screen from the current position of the cursor down
 */

function clearScreenDown(stream, callback) {
  if (callback !== undefined) {
    validateFunction(callback, 'callback');
  }

  if (stream === null || stream === undefined) {
    if (typeof callback === 'function') process.nextTick(callback, null);
    return true;
  }

  return stream.write(kClearScreenDown, callback);
}

class Readline {
  #autoCommit = false;
  #stream;
  #todo = [];

  constructor(stream, options = undefined) {
    if (typeof stream?.write!=="function")
      throw new ERR_INVALID_ARG_TYPE('stream', 'Writable', stream);
    this.#stream = stream;
    if (options?.autoCommit != null) {
      validateBoolean(options.autoCommit, 'options.autoCommit');
      this.#autoCommit = options.autoCommit;
    }
  }

  /**
   * Moves the cursor to the x and y coordinate on the given stream.
   * @param {integer} x
   * @param {integer} [y]
   * @returns {Readline} this
   */
  cursorTo(x, y = undefined) {
    validateInteger(x, 'x');
    if (y != null) validateInteger(y, 'y');

    const data = y == null ? CSI`${x + 1}G` : CSI`${y + 1};${x + 1}H`;
    if (this.#autoCommit) process.nextTick(() => this.#stream.write(data));
    else this.#todo.push(data);

    return this;
  }

  /**
   * Moves the cursor relative to its current location.
   * @param {integer} dx
   * @param {integer} dy
   * @returns {Readline} this
   */
  moveCursor(dx, dy) {
    if (dx || dy) {
      validateInteger(dx, 'dx');
      validateInteger(dy, 'dy');

      let data = '';

      if (dx < 0) {
        data += CSI`${-dx}D`;
      } else if (dx > 0) {
        data += CSI`${dx}C`;
      }

      if (dy < 0) {
        data += CSI`${-dy}A`;
      } else if (dy > 0) {
        data += CSI`${dy}B`;
      }
      if (this.#autoCommit) process.nextTick(() => this.#stream.write(data));
      else this.#todo.push(data);
    }
    return this;
  }

  /**
   * Clears the current line the cursor is on.
   * @param {-1|0|1} dir Direction to clear:
   *   -1 for left of the cursor
   *   +1 for right of the cursor
   *   0 for the entire line
   * @returns {Readline} this
   */
  clearLine(dir) {
    validateInteger(dir, 'dir', -1);
    if (dir>1) throw Object.assign(new RangeError('dir'),{code:'ERR_OUT_OF_RANGE'});

    const data =
      dir < 0 ? kClearToLineBeginning :
        dir > 0 ? kClearToLineEnd :
          kClearLine;
    if (this.#autoCommit) process.nextTick(() => this.#stream.write(data));
    else this.#todo.push(data);
    return this;
  }

  /**
   * Clears the screen from the current position of the cursor down.
   * @returns {Readline} this
   */
  clearScreenDown() {
    if (this.#autoCommit) {
      process.nextTick(() => this.#stream.write(kClearScreenDown));
    } else {
      this.#todo.push(kClearScreenDown);
    }
    return this;
  }

  /**
   * Sends all the pending actions to the associated `stream` and clears the
   * internal list of pending actions.
   * @returns {Promise<void>} Resolves when all pending actions have been
   *   flushed to the associated `stream`.
   */
  commit() {
    return new Promise((resolve) => {
      this.#stream.write(this.#todo.join(''), resolve);
      this.#todo = [];
    });
  }

  /**
   * Clears the internal list of pending actions without sending it to the
   * associated `stream`.
   * @returns {Readline} this
   */
  rollback() {
    this.#todo = [];
    return this;
  }
}


const promises={Interface:PromiseInterface,Readline,createInterface:(...args)=>new PromiseInterface(...args)};
export {Interface,createInterface,cursorTo,moveCursor,clearLine,clearScreenDown,promises};
export default {Interface,createInterface,cursorTo,moveCursor,clearLine,clearScreenDown,promises};
