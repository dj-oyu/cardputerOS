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

// Adapted from Node.js v26.15.1 internal/console/constructor and
// internal/util/debuglog. Keep util and table rendering off the startup path.
import {active} from "./diagnostics-state.js";
import {validateInteger,validateObject} from "./validators.js";
const {construct:ReflectConstruct,apply:ReflectApply,ownKeys:ReflectOwnKeys}=Reflect;
const uncurry=fn=>Function.prototype.call.bind(fn);
const ArrayPrototypeUnshift=uncurry(Array.prototype.unshift);
const StringPrototypeSlice=uncurry(String.prototype.slice),StringPrototypeRepeat=uncurry(String.prototype.repeat);
const NumberPrototypeToFixed=uncurry(Number.prototype.toFixed),StringPrototypeSplit=uncurry(String.prototype.split);
const MathFloor=Math.floor,kSecond=1000,kMinute=60000,kHour=3600000;
const pad=v=>String(v).padStart(2,"0");
const now=()=>performance.now();
const kGroupIndentationWidth=Symbol(),kGroupIndentationString=Symbol(),kCounts=Symbol();
const kUseStdout=Symbol(),kUseStderr=Symbol(),kWriteToConsole=Symbol();
const kGetInspectOptions=Symbol(),kFormatForStdout=Symbol(),kFormatForStderr=Symbol();
let formatter,table;
const util=()=>formatter ??= import.meta.util();
const out=process.stdout,err=process.stderr,write=out.write;
function invalidStream(name) {
  return Object.assign(new TypeError("Expected writable "+name),{code:"ERR_CONSOLE_WRITABLE_STREAM"});
}
function format(stream,args) {
  if (args.length===1 && typeof args[0]==="string") return args[0];
  if (!this._options && !(typeof args[0]==="string" && args[0].includes("%")) &&
      args.every(x=>typeof x==="string" || typeof x==="boolean" || (typeof x==="number" && !Object.is(x,-0))))
    return args.join(" ");
  return util().formatWithOptions(this[kGetInspectOptions](stream),...args);
}
function noop() {}
function record(target,label,end,data) {
  const start=target._times.get(label);
  if (start===undefined) return target.warn("No such label: "+label);
  const duration=formatTime(now()-start);
  if (end) target._times.delete(label);
  target.log("%s: %s",label,duration,...data);
}
function formatTime(ms) {
  let hours = 0;
  let minutes = 0;
  let seconds = 0;

  if (ms >= kSecond) {
    if (ms >= kMinute) {
      if (ms >= kHour) {
        hours = MathFloor(ms / kHour);
        ms = ms % kHour;
      }
      minutes = MathFloor(ms / kMinute);
      ms = ms % kMinute;
    }
    seconds = ms / kSecond;
  }

  if (hours !== 0 || minutes !== 0) {
    ({ 0: seconds, 1: ms } = StringPrototypeSplit(
      NumberPrototypeToFixed(seconds, 3),
      '.',
      2,
    ));
    const res = hours !== 0 ? `${hours}:${pad(minutes)}` : minutes;
    return `${res}:${pad(seconds)}.${ms} (${hours !== 0 ? 'h:m' : ''}m:ss.mmm)`;
  }

  if (seconds !== 0) {
    return `${NumberPrototypeToFixed(seconds, 3)}s`;
  }

  return `${Number(NumberPrototypeToFixed(ms, 3))}ms`;
}

export function Console(options /* or: stdout, stderr, ignoreErrors = true */) {
  // We have to test new.target here to see if this function is called
  // with new, because we need to define a custom instanceof to accommodate
  // the global console.
  if (new.target === undefined) {
    return ReflectConstruct(Console, arguments);
  }

  if (!options || typeof options.write === 'function') {
    options = {
      stdout: options,
      stderr: arguments[1],
      ignoreErrors: arguments[2],
    };
  }

  const {
    stdout,
    stderr = stdout,
    ignoreErrors = true,
    colorMode = 'auto',
    inspectOptions,
    groupIndentation,
  } = options;

  if (!stdout || typeof stdout.write !== 'function') {
    throw invalidStream('stdout');
  }
  if (!stderr || typeof stderr.write !== 'function') {
    throw invalidStream('stderr');
  }

  if (!['auto',true,false].includes(colorMode))
    throw Object.assign(new TypeError("Invalid colorMode"),{code:"ERR_INVALID_ARG_VALUE"});

  if (groupIndentation !== undefined) {
    validateInteger(groupIndentation, 'groupIndentation',
                    0);
    if (groupIndentation>1000) throw Object.assign(new RangeError("groupIndentation"),{code:"ERR_OUT_OF_RANGE"});
  }

  if (inspectOptions !== undefined) {
    validateObject(inspectOptions, 'options.inspectOptions');

    const inspectOptionsMap = inspectOptions instanceof Map ?
      inspectOptions : new Map([
        [stdout, inspectOptions],
        [stderr, inspectOptions],
      ]);

    for (const inspectOptions of inspectOptionsMap.values()) {
      if (inspectOptions.colors !== undefined &&
          options.colorMode !== undefined) {
        throw Object.assign(new TypeError("inspectOptions.colors and colorMode"),{code:"ERR_INCOMPATIBLE_OPTION_PAIR"});
      }
    }
    this._options=inspectOptionsMap;
  }

  // Bind the prototype functions to this Console instance
  Object.keys(Console.prototype).forEach((key) => {
    // We have to bind the methods grabbed from the instance instead of from
    // the prototype so that users extending the Console can override them
    // from the prototype chain of the subclass.
    this[key] = this[key].bind(this);
    Object.defineProperty(this[key], 'name', {
      __proto__: null,
      value: key,
    });
  });

  this._stdout=stdout;
  this._stderr=stderr;
  this._ignoreErrors=Boolean(ignoreErrors);
  this._times=new Map();
  this[kCounts]=new Map();
  this[kGroupIndentationWidth]=groupIndentation ?? 2;
  this[kGroupIndentationString]="";
  this._stdoutErrorHandler=createWriteErrorHandler(this,kUseStdout);
  this._stderrErrorHandler=createWriteErrorHandler(this,kUseStderr);
}
function createWriteErrorHandler(instance, streamSymbol) {
  return (err) => {
    // This conditional evaluates to true if and only if there was an error
    // that was not already emitted (which happens when the _write callback
    // is invoked asynchronously).
    const stream = streamSymbol === kUseStdout ?
      instance._stdout : instance._stderr;
    if (err && !stream._writableState?.errorEmitted) {
      // If there was an error, it will be emitted on `stream` as
      // an `error` event. Adding a `once` listener will keep that error
      // from becoming an uncaught exception, but since the handler is
      // removed after the event, non-console.* writes won't be affected.
      // we are only adding noop if there is no one else listening for 'error'
      if (stream.listenerCount?.('error') === 0) {
        stream.once('error', noop);
      }
    }
  };
}


Object.defineProperty(Console.prototype,Symbol.toStringTag,{value:"console"});
Console.prototype[kGetInspectOptions]=function(stream) { return this._options?.get(stream) ?? {}; };
Console.prototype[kFormatForStdout]=function(args) { return format.call(this,this._stdout,args); };
Console.prototype[kFormatForStderr]=function(args) { return format.call(this,this._stderr,args); };
Console.prototype[kWriteToConsole]=function(kind,text) {
  const stdout=kind===kUseStdout;
  const stream=stdout ? this._stdout : this._stderr;
  const indent=this[kGroupIndentationString];
  if (indent) text=indent+text.replace(/\n/g,"\n"+indent);
  // The two default streams share one TTY. Avoid an intermediate Buffer
  // and a scheduled write callback for each line on that device.
  if ((stream===out || stream===err) && stream.write===write) return import.meta.print(text);
  text+="\n";
  if (!this._ignoreErrors) return stream.write(text);
  try {
    if (stream.listenerCount?.("error")===0) stream.once("error",noop);
    stream.write(text,stdout ? this._stdoutErrorHandler : this._stderrErrorHandler);
  } catch (e) {
    if (e instanceof RangeError && /stack/i.test(e.message)) throw e;
  } finally {
    stream.removeListener?.("error",noop);
  }
};
const consoleMethods = {
  log(...args) {
    active?.get("console.log")?.publish(args);
    this[kWriteToConsole](kUseStdout, this[kFormatForStdout](args));
  },

  info(...args) {
    active?.get("console.info")?.publish(args);
    this[kWriteToConsole](kUseStdout, this[kFormatForStdout](args));
  },

  debug(...args) {
    active?.get("console.debug")?.publish(args);
    this[kWriteToConsole](kUseStdout, this[kFormatForStdout](args));
  },

  warn(...args) {
    active?.get("console.warn")?.publish(args);
    this[kWriteToConsole](kUseStderr, this[kFormatForStderr](args));
  },

  error(...args) {
    active?.get("console.error")?.publish(args);
    this[kWriteToConsole](kUseStderr, this[kFormatForStderr](args));
  },

  dir(object, options) {
    this[kWriteToConsole](kUseStdout, util().inspect(object, {
      customInspect: false,
      ...this[kGetInspectOptions](this._stdout),
      ...options,
    }));
  },

  time(label = 'default') {
    label=String(label);
    if (this._times.has(label)) return this.warn("Timer already exists: "+label);
    this._times.set(label,now());
  },

  timeEnd(label = 'default') {
    record(this,String(label),true,[]);
  },

  timeLog(label = 'default', ...data) {
    record(this,String(label),false,data);
  },

  trace: function trace(...args) {
    const message=this[kFormatForStderr](args);
    const stack=new Error().stack ?? "";
    this.error("Trace"+(message ? ": "+message : "")+"\n"+stack.split("\n").slice(1).join("\n"));
  },

  // Defined by: https://console.spec.whatwg.org/#assert
  assert(expression, ...args) {
    if (!expression) {
      if (args.length && typeof args[0] === 'string') {
        args[0] = `Assertion failed: ${args[0]}`;
      } else {
        ArrayPrototypeUnshift(args, 'Assertion failed');
      }
      // The arguments will be formatted in warn() again
      ReflectApply(this.warn, this, args);
    }
  },

  // Defined by: https://console.spec.whatwg.org/#clear
  clear() {
    // It only makes sense to clear if _stdout is a TTY.
    // Otherwise, do nothing.
    if (this._stdout.isTTY && process.env.TERM !== 'dumb') {
      this._stdout.write("\x1b[1;1H\x1b[0J");
    }
  },

  // Defined by: https://console.spec.whatwg.org/#count
  count(label = 'default') {
    // Ensures that label is a string, and only things that can be
    // coerced to strings. e.g. Symbol is not allowed
    label = `${label}`;
    const counts = this[kCounts];
    let count = counts.get(label);
    if (count === undefined)
      count = 1;
    else
      count++;
    counts.set(label, count);
    this.log(`${label}: ${count}`);
  },

  // Defined by: https://console.spec.whatwg.org/#countreset
  countReset(label = 'default') {
    const counts = this[kCounts];
    if (!counts.has(label)) {
      this.warn(`Count for '${label}' does not exist`);
      return;
    }
    counts.delete(`${label}`);
  },

  group(...data) {
    if (data.length > 0) {
      ReflectApply(this.log, this, data);
    }

    let currentIndentation = this[kGroupIndentationString];
    currentIndentation += StringPrototypeRepeat(' ', this[kGroupIndentationWidth]);
    this[kGroupIndentationString] = currentIndentation;
  },

  groupEnd() {
    const currentIndentation = this[kGroupIndentationString];
    const newIndentation = StringPrototypeSlice(
      currentIndentation,
      0,
      currentIndentation.length - this[kGroupIndentationWidth],
    );

    this[kGroupIndentationString] = newIndentation;
  },

  // https://console.spec.whatwg.org/#table
  table(data,properties) {
    table ??= import.meta.table();
    return table.call(this,data,properties,this[kGetInspectOptions](this._stdout));
  },
};
for (const method of ReflectOwnKeys(consoleMethods))
  Console.prototype[method]=consoleMethods[method];
Console.prototype.dirxml=Console.prototype.log;
Console.prototype.groupCollapsed=Console.prototype.group;
export default Console;
