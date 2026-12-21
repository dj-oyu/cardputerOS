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


// Adapted from Node.js internal/perf/{usertiming,observe,timerify}.
export const performance = globalThis.performance;
const {now} = performance;
const token = Symbol(), marks = new Map();
const supported = Object.freeze(["function", "mark", "measure"]);
const observers = new Set(), pending = new Set();
const buffer = [];
let scheduled = false;

function failure(code, message = code) {
  return Object.assign(new TypeError(message), {code});
}
function validate(value, type) {
  if (typeof value !== type || value === null || Array.isArray(value))
    throw failure("ERR_INVALID_ARG_TYPE");
}
function getMark(name) {
  if (typeof name === "number") {
    if (name < 0) throw failure("ERR_PERFORMANCE_INVALID_TIMESTAMP");
    return name;
  }
  name = String(name);
  if (!marks.has(name)) throw new SyntaxError('The "' + name + '" performance mark has not been set');
  return marks.get(name);
}
function detailOf(options) {
  const detail = options?.detail;
  return detail == null ? null : structuredClone(detail);
}
export class PerformanceEntry {
  constructor(key, name, entryType, startTime, duration, detail) {
    if (key !== token) throw failure("ERR_ILLEGAL_CONSTRUCTOR");
    for (const [key,value] of Object.entries({name,entryType,startTime,duration,detail}))
      Object.defineProperty(this, key, {value, enumerable:true});
  }
  toJSON() {
    const {name,entryType,startTime,duration,detail} = this;
    return {name,entryType,startTime,duration,detail};
  }
}
export class PerformanceMark extends PerformanceEntry {
  constructor(name, options) {
    if (!arguments.length) throw failure("ERR_MISSING_ARGS");
    name = String(name);
    if (options != null) validate(options, "object");
    const start = options?.startTime ?? now();
    validate(start, "number");
    super(token, name, "mark", getMark(start), 0, detailOf(options));
    marks.set(name, start);
  }
}
export class PerformanceMeasure extends PerformanceEntry {}

function calculateStartDuration(startOrMeasureOptions, endMark) {
  startOrMeasureOptions ??= 0;
  let start;
  let end;
  let duration;
  let optionsValid = false;
  if (typeof startOrMeasureOptions === 'object') {
    ({ start, end, duration } = startOrMeasureOptions);
    optionsValid = start !== undefined || end !== undefined;
  }
  if (optionsValid) {
    if (endMark !== undefined) {
      throw failure('ERR_PERFORMANCE_MEASURE_INVALID_OPTIONS',
        'endMark must not be specified');
    }

    if (start === undefined && end === undefined) {
      throw failure('ERR_PERFORMANCE_MEASURE_INVALID_OPTIONS',
        'One of options.start or options.end is required');
    }
    if (start !== undefined && end !== undefined && duration !== undefined) {
      throw failure('ERR_PERFORMANCE_MEASURE_INVALID_OPTIONS',
        'Must not have options.start, options.end, and ' +
        'options.duration specified');
    }
  }

  if (endMark !== undefined) {
    end = getMark(endMark);
  } else if (optionsValid && end !== undefined) {
    end = getMark(end);
  } else if (optionsValid && start !== undefined && duration !== undefined) {
    end = getMark(start) + getMark(duration);
  } else {
    end = now();
  }

  if (typeof startOrMeasureOptions === 'string') {
    start = getMark(startOrMeasureOptions);
  } else if (optionsValid && start !== undefined) {
    start = getMark(start);
  } else if (optionsValid && duration !== undefined && end !== undefined) {
    start = end - getMark(duration);
  } else {
    start = 0;
  }

  duration = end - start;
  return { start, duration };
}


function byTime(a,b) { return a.startTime - b.startTime; }
function select(list, name, type) {
  return list.filter(e => (name === undefined || e.name === name) &&
                          (type === undefined || e.entryType === type)).sort(byTime);
}
function clear(type, name) {
  if (name !== undefined) name = String(name);
  if (type === "mark") {
    if (name === undefined) marks.clear();
    else marks.delete(name);
  }
  let write = 0;
  for (const entry of buffer) {
    if (entry.entryType !== type || (name !== undefined && name !== entry.name))
      buffer[write++] = entry;
  }
  buffer.length = write;
}
const dispatch = Symbol(), accept = Symbol();
function queuePending(observer) {
  pending.add(observer);
  if (scheduled) return;
  scheduled = true;
  setImmediate(() => {
    scheduled = false;
    const batch = Array.from(pending);
    pending.clear();
    for (const item of batch) item[dispatch]();
  });
}
function enqueue(entry) {
  for (const observer of observers) observer[accept](entry);
  if (entry.entryType !== "function") buffer.push(entry);
  return entry;
}

export class PerformanceObserverEntryList {
  #entries;
  constructor(key, entries) {
    if (key !== token) throw failure("ERR_ILLEGAL_CONSTRUCTOR");
    this.#entries = entries.sort(byTime);
  }
  getEntries() { return this.#entries.slice(); }
  getEntriesByType(type) { return select(this.#entries, undefined, String(type)); }
  getEntriesByName(name,type) { return select(this.#entries, String(name), type); }
}

export class PerformanceObserver {
  #buffer = [];
  #entryTypes = new Set();
  #multiple;
  #callback;
  constructor(callback) {
    validate(callback, "function");
    this.#callback = callback;
  }
  static get supportedEntryTypes() { return supported; }
  observe(options) {
    validate(options, "object");
    const {entryTypes,type,buffered} = options;
    if (entryTypes === undefined && type === undefined) throw failure("ERR_MISSING_ARGS");
    if (entryTypes != null && type != null) throw failure("ERR_INVALID_ARG_VALUE");
    const multiple = entryTypes !== undefined;
    if (this.#multiple !== undefined && this.#multiple !== multiple)
      throw Object.assign(new Error("Cannot change observation mode"), {name:"InvalidModificationError"});
    this.#multiple = multiple;
    if (multiple) {
      if (!Array.isArray(entryTypes)) throw failure("ERR_INVALID_ARG_TYPE");
      this.#entryTypes.clear();
      for (const t of entryTypes) if (supported.includes(t)) this.#entryTypes.add(t);
    } else {
      if (!supported.includes(type)) return;
      this.#entryTypes.add(type);
      if (buffered) {
        for (const entry of buffer) if (entry.entryType === type) this.#buffer.push(entry);
        queuePending(this);
      }
    }
    if (this.#entryTypes.size) observers.add(this);
    else this.disconnect();
  }
  disconnect() {
    observers.delete(this);
    pending.delete(this);
    this.#buffer = [];
    this.#entryTypes.clear();
    this.#multiple = undefined;
  }
  takeRecords() {
    const list = this.#buffer;
    this.#buffer = [];
    return list;
  }
  [accept](entry) {
    if (!this.#entryTypes.has(entry.entryType)) return;
    this.#buffer.push(entry);
    queuePending(this);
  }
  [dispatch]() {
    this.#callback(new PerformanceObserverEntryList(token, this.takeRecords()), this);
  }
}

function processComplete(name, start, args, histogram) {
  const duration = now() - start;
  if (histogram !== undefined) histogram.record(Math.ceil(duration * 1e6));
  if (!observers.size) return;
  const entry = new PerformanceEntry(token, name, "function", start, duration, args);
  for (let i = 0; i < args.length; i++) entry[i] = args[i];
  enqueue(entry);
}
export function timerify(fn, options = {}) {
  validate(fn, "function");
  validate(options, "object");
  const {histogram} = options;
  if (histogram !== undefined && typeof histogram?.record !== "function")
    throw failure("ERR_INVALID_ARG_TYPE");
  function timerified(...args) {
    const isConstructorCall = new.target !== undefined;
    const start = now();
    const result = isConstructorCall ?
      Reflect.construct(fn, args, fn) :
      Reflect.apply(fn, this, args);
    if (!isConstructorCall && typeof result?.finally === 'function') {
      return result.finally(
        Function.prototype.bind.call(
          processComplete,
          result,
          fn.name,
          start,
          args,
          histogram));
    }
    processComplete(fn.name, start, args, histogram);
    return result;
  }

  Object.defineProperties(timerified, {
    length: {
      __proto__: null,
      configurable: false,
      enumerable: true,
      value: fn.length,
    },
    name: {
      __proto__: null,
      configurable: false,
      enumerable: true,
      value: `timerified ${fn.name}`,
    },
  });

  return timerified;
}


export class Performance extends EventTarget {
  constructor() { throw failure("ERR_ILLEGAL_CONSTRUCTOR"); }
  mark(name, options) {
    if (!arguments.length) throw failure("ERR_MISSING_ARGS");
    return enqueue(new PerformanceMark(name, options));
  }
  measure(name, options, endMark) {
    validate(name, "string");
    const {start, duration} = calculateStartDuration(options, endMark);
    return enqueue(new PerformanceMeasure(token, name, "measure", start, duration, detailOf(options)));
  }
  getEntries() { return select(buffer); }
  getEntriesByName(name,type) { return select(buffer, String(name), type); }
  getEntriesByType(type) { return select(buffer, undefined, String(type)); }
  clearMarks(name) { clear("mark", name); }
  clearMeasures(name) { clear("measure", name); }
  toJSON() { return {timeOrigin: performance.timeOrigin}; }
}
Object.defineProperty(Performance.prototype, "timerify", {value:timerify});
Object.setPrototypeOf(performance, Performance.prototype);
for (const key of Object.getOwnPropertyNames(Performance.prototype))
  if (key !== "constructor") delete performance[key];
const classes = {Performance, PerformanceEntry, PerformanceMark, PerformanceMeasure,
                 PerformanceObserver, PerformanceObserverEntryList};
for (const [name,value] of Object.entries(classes)) {
  Object.defineProperty(value.prototype, Symbol.toStringTag, {value:name, configurable:true});
  Object.defineProperty(globalThis, name, {value, configurable:true, writable:true});
}
export default {...classes, performance, timerify};
