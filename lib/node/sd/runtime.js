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

// Return one dispatch function to the host. All callbacks run on the VM thread.
((loadConsole, now, argv, cwd, io, frame, socketIO) => {
    let network = null, preferIO = true, preferFiles = false;
    // A host without native I/O uses the same timer queue and clock.
    if (io) installBindings();
    else if (socketIO) globalThis.__nodeNetwork = init => { network = init(socketIO, frame); };
    function installBindings() {
    globalThis.__nodeNetwork = init => {
        network = init(io,frame);
    };
    globalThis.__nodeFS = (...args) => io("fs", ...args);
    globalThis.__nodeFSSync = (...args) => io("fsSync",...args);
    globalThis.__nodePack = (slot, chunk, at) => io("fsPack", slot, chunk, at);
    let webStreams;
    for (const name of ["ReadableStream","ReadableStreamDefaultReader","ReadableStreamBYOBReader",
        "TextEncoderStream","TextDecoderStream","CompressionStream","DecompressionStream",
        "ReadableStreamBYOBRequest","ReadableByteStreamController","ReadableStreamDefaultController",
        "WritableStream","WritableStreamDefaultWriter","WritableStreamDefaultController",
        "TransformStream","TransformStreamDefaultController","ByteLengthQueuingStrategy","CountQueuingStrategy"]) {
        Object.defineProperty(globalThis,name,{configurable:true,
            get:()=>(webStreams ??= io("webStreams",0))[name],
            set(value){Object.defineProperty(globalThis,name,{value,writable:true,configurable:true});}});
    }
    globalThis.__nodeNormalize = path => io("pathNormalize",0,path);
    globalThis.__nodeNow = now;
    globalThis.__perfHooks = () => io("perfHooks", 0);
    globalThis.__czJsonParseBytes = bytes => io("parseJSON", bytes);
    globalThis.__nodeExtraKeys = (value,symbols) => io("extraKeys",value,symbols);
    globalThis.__validText = (b,ascii) => io("validText",b,ascii);
    globalThis.__bytes = {encode:(s,measure=false) => io("encode",s,measure), decode:(b,mode=0) => io("decode",b,mode),
        writeText:(b,s,o,n,mode,report=false) => io("writeText",b,s,o,n,mode,report),
        fillPattern:(b,value,o,n,mode) => io("fill",b,value,o,n,mode),
        swap:(b,width) => io("swap",b,width),
        compare:(a,b) => io("compare",a,b),
        loadNumbers:() => io("numbers",0),
        search:(a,b,start,end,dir,wide) => io("search",a,b,start,end,dir,wide),
        base64:s => io("base64",s)};
    globalThis.__heap = total => io("heap", total);
    globalThis.__zlib = (...args) => io("zlib", ...args);
    globalThis.__wsFrame = (input, mode) => io("ws", input, mode);
    installCrypto(io);
    }
    function installCrypto(binding) {
    const native = globalThis.__crypto = (...args) => binding("crypto", ...args);

    function getRandomValues(view) {
        if (!ArrayBuffer.isView(view) || view instanceof DataView ||
            view instanceof Float32Array || view instanceof Float64Array)
            throw new TypeError("Expected integer typed array");
        if (view.byteLength > 65536) throw new RangeError("Random request too large");
        native(3,new Uint8Array(view.buffer,view.byteOffset,view.byteLength));
        return view;
    }
    function randomUUID() {
        const b = getRandomValues(new Uint8Array(16));
        b[6] = (b[6] & 15) | 64;
        b[8] = (b[8] & 63) | 128;
        const s = b.toHex();
        return [s.slice(0,8),s.slice(8,12),s.slice(12,16),s.slice(16,20),s.slice(20)].join("-");
    }
    globalThis.crypto = {getRandomValues, randomUUID, subtle:{
        async digest(algorithm, data) {
            if (!(data instanceof ArrayBuffer || ArrayBuffer.isView(data)))
                throw new TypeError("Expected bytes");
            if (!io) {
                const name = algorithm?.name ?? algorithm;
                const bits = /^sha[-_]?(256|384|512)$/i.exec(name);
                if (!bits) throw new TypeError("Unsupported hash");
                const d = native(0, Number(bits[1]));
                native(1,d,data instanceof ArrayBuffer ? new Uint8Array(data) :
                    new Uint8Array(data.buffer,data.byteOffset,data.byteLength));
                return native(2,d);
            }
            const copy = data instanceof ArrayBuffer ? new Uint8Array(data.slice(0))
                : new Uint8Array(data.buffer,data.byteOffset,data.byteLength).slice();
            const {createHash} = await import("node:crypto");
            return createHash(algorithm?.name ?? algorithm).update(copy).digest().buffer;
        }
    }};
    }
    if (!io && socketIO) installCrypto(socketIO);
    function dispatch() {
        if (!io) return network && network();
        if (preferFiles && io("fsComplete", 0)) { preferFiles = false; return true; }
        if (network && network()) { preferFiles = true; return true; }
        if (!preferFiles && io("fsComplete", 0)) return true;
        return false;
    }
    // Node.js v26.15.1 internal/priority_queue, internal/timers and timers.
    // The VM owns its clock and dispatches one callback per Promise checkpoint.
    // Heap entries are handles, so refreshing has no per-packet allocation.
    class PriorityQueue {
      #compare = (a, b) => a - b;
      #heap = [undefined, undefined];
      #setPosition;
      #size = 0;

      constructor(comparator, setPosition) {
        if (comparator !== undefined)
          this.#compare = comparator;
        if (setPosition !== undefined)
          this.#setPosition = setPosition;
      }

      insert(value) {
        const heap = this.#heap;
        const pos = ++this.#size;
        heap[pos] = value;
        if (pos === 1) this.#setPosition?.(value, pos);
        else this.percolateUp(pos);
      }

      peek() {
        return this.#heap[1];
      }

      peekBottom() {
        return this.#heap[this.#size];
      }

      percolateDown(pos) {
        const compare = this.#compare;
        const setPosition = this.#setPosition;
        const hasSetPosition = setPosition !== undefined;
        const heap = this.#heap;
        const size = this.#size;
        const hsize = size >> 1;
        const item = heap[pos];

        while (pos <= hsize) {
          let child = pos << 1;
          const nextChild = child + 1;
          let childItem = heap[child];

          if (nextChild <= size && compare(heap[nextChild], childItem) < 0) {
            child = nextChild;
            childItem = heap[nextChild];
          }

          if (compare(item, childItem) <= 0) break;

          if (hasSetPosition)
            setPosition(childItem, pos);

          heap[pos] = childItem;
          pos = child;
        }

        heap[pos] = item;
        if (hasSetPosition)
          setPosition(item, pos);
      }

      percolateUp(pos) {
        const heap = this.#heap;
        const compare = this.#compare;
        const setPosition = this.#setPosition;
        const hasSetPosition = setPosition !== undefined;
        const item = heap[pos];

        while (pos > 1) {
          const parent = pos >> 1;
          const parentItem = heap[parent];
          if (compare(parentItem, item) <= 0)
            break;
          heap[pos] = parentItem;
          if (hasSetPosition)
            setPosition(parentItem, pos);
          pos = parent;
        }

        heap[pos] = item;
        if (hasSetPosition)
          setPosition(item, pos);
      }

      removeAt(pos) {
        const heap = this.#heap;
        let size = this.#size;
        const last = heap[size];
        heap[size] = undefined;
        size = --this.#size;
        if (pos <= size) {
          heap[pos] = last;
          if (size === 1) { this.#setPosition?.(last, 1); return; }
          if (pos > 1 && this.#compare(heap[pos >> 1], heap[pos]) > 0)
            this.percolateUp(pos);
          else
            this.percolateDown(pos);
        }
      }

      shift() {
        const heap = this.#heap;
        const value = heap[1];
        if (value === undefined)
          return;

        this.removeAt(1);

        return value;
      }
    }

    let sequence = 0, refCount = 0;
    const knownTimersById = new Map();
    const empty = Object.freeze([]);
    const SymbolDispose = Symbol.dispose ?? Symbol.for("nodejs.dispose");
    class Timer {
        #at;
        #order;
        #position = 0;
        #refed = true;
        #callback;
        #frame = frame();
        #args;
        #delay;
        #repeat;
        #id;
        constructor(callback, ms, args, repeat) {
            if (typeof callback !== "function")
                throw Object.assign(new TypeError("Expected a callback"),{code:"ERR_INVALID_ARG_TYPE"});
            this.#callback = callback;
            this.#args = args;
            this.#delay = ms;
            this.#repeat = repeat;
            Timer.schedule(this);
        }
        static compare(a,b) { return a.#at - b.#at || a.#order - b.#order; }
        static position(timer,pos) { timer.#position = pos; }
        static deadline(timer) { return timer.#at; }
        static schedule(timer) {
            if (!timer.#callback) return;
            const previous = timer.#at;
            timer.#at = now() + timer.#delay;
            timer.#order = ++sequence;
            if (timer.#position) {
                if (timer.#at < previous) timers.percolateUp(timer.#position);
                else timers.percolateDown(timer.#position);
            } else {
                timers.insert(timer);
                if (timer.#refed) refCount++;
                if (timer.#id) knownTimersById.set(timer.#id,timer);
            }
        }
        static id(timer) {
            if (!timer.#id) {
                timer.#id = timer.#order;
                if (timer.#position) knownTimersById.set(timer.#id,timer);
            }
            return timer.#id;
        }
        static remove(timer) {
            if (!timer.#position) return;
            timers.removeAt(timer.#position);
            timer.#position = 0;
            if (timer.#refed) refCount--;
            if (timer.#id) knownTimersById.delete(timer.#id);
        }
        static cancel(timer) {
            Timer.remove(timer);
            timer.#callback = timer.#args = null;
            timer.#frame = undefined;
            if (!timer.#delay) timer.#refed = false;
        }
        static fire(timer) {
            const fn = timer.#callback, args = timer.#args, context = timer.#frame;
            if (timer.#repeat) Timer.schedule(timer);
            else if (!timer.#delay) Timer.cancel(timer);
            else Timer.remove(timer);
            const prior = frame(context);
            try { Reflect.apply(fn,timer,args); }
            finally { frame(prior); }
        }
        ref() {
            if (!this.#refed && (this.#delay || this.#position)) {
                this.#refed = true;
                if (this.#position) refCount++;
            }
            return this;
        }
        unref() {
            if (this.#refed) {
                this.#refed = false;
                if (this.#position) refCount--;
            }
            return this;
        }
        hasRef() { return this.#refed; }
        [SymbolDispose]() { Timer.cancel(this); }
    }
    class Timeout extends Timer {
        constructor(fn,after,args,repeat) {
            after = after === undefined ? 1 : after * 1;
            if (!(after >= 1 && after <= 2147483647)) after = 1;
            super(fn,Math.trunc(after),args,repeat);
        }
        refresh() { Timer.schedule(this); return this; }
        close() { Timer.cancel(this); return this; }
        [Symbol.toPrimitive]() { return Timer.id(this); }
    }
    class Immediate extends Timer {
        constructor(fn,args) { super(fn,0,args,false); }
    }
    const timers = new PriorityQueue(Timer.compare,Timer.position);
    function schedule(repeat) {
        return function (fn, delay) {
            const extra = arguments.length > 2 ? Array.prototype.slice.call(arguments,2) : empty;
            return new Timeout(fn,delay,extra,repeat);
        };
    }
    function clearTimer(timer) {
        if (typeof timer === "number" || typeof timer === "string")
            timer = knownTimersById.get(Number(timer));
        if (timer instanceof Timeout) Timer.cancel(timer);
    }
    globalThis.global = globalThis;
    function installConsole(value) {
        Object.defineProperty(globalThis,"console",{value,writable:true,configurable:true});
        return value;
    }
    if (loadConsole) Object.defineProperty(globalThis,"console",{configurable:true,
        get:()=>installConsole(loadConsole()), set:installConsole});
    const hrtime = (start = [0,0]) => {
        const ns = hrtime.bigint() - BigInt(start[0])*1000000000n - BigInt(start[1]);
        return [Number(ns/1000000000n), Number(ns%1000000000n)];
    };
    hrtime.bigint = () => BigInt(Math.round(now()*1000))*1000n;
    const launched = now();
    const proc = globalThis.process = {argv, cwd: () => cwd, platform: "cardputeros", arch: "arm64", exitCode: 0,
        env: Object.create(null), hrtime, uptime: () => (now()-launched)/1000};
    if (io) proc.memoryUsage = Object.assign(() => io("memoryUsage", false), {rss: () => io("memoryUsage", true)});
    globalThis.setTimeout = schedule(false);
    globalThis.setInterval = schedule(true);
    globalThis.clearTimeout = globalThis.clearInterval = clearTimer;
    globalThis.setImmediate = (fn, ...args) => new Immediate(fn,args);
    globalThis.clearImmediate = immediate => {
        if (immediate instanceof Immediate) Timer.cancel(immediate);
    };

    // Dispatch at most one event before the next microtask checkpoint.
    let idle = false;
    return ioActive => {
        if (preferIO && dispatch()) {
            idle = false;
            preferIO = false;
            return 0;
        }
        if (!ioActive && !refCount) {
            if (idle) return -1;
            idle = true;
            // Recheck timers and I/O after the listener and its microtasks.
            proc.emit?.("beforeExit", proc.exitCode || 0);
            return 0;
        }
        idle = false;
        const first = timers.peek();
        if (!first || Timer.deadline(first) > now()) {
            if (!preferIO && dispatch()) return 0;
            preferIO = true;
            return first ? Math.max(0, Math.ceil(Timer.deadline(first) - now())) : -1;
        }
        preferIO = true;
        Timer.fire(first);
        return 0;
    };
})
