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

// Adapted from Node.js v26.15.1 internal/webstreams/{encoding,compression}.
import {createRequire} from "node:module";
import {TransformStream} from "./web-streams-polyfill.js";
import {ERR_INVALID_ARG_TYPE} from "./validators.js";
const kDecodeStreamingOptions={stream:true};

export class TextEncoderStream {
  #pendingHighSurrogate = null;
  #handle;
  #transform;

  constructor() {
    this.#handle = new TextEncoder();
    this.#transform = new TransformStream({
      transform: (chunk, controller) => {
        // https://encoding.spec.whatwg.org/#encode-and-enqueue-a-chunk
        // The only cross-chunk state is a trailing high surrogate;
        // encode() replaces interior lone surrogates with U+FFFD exactly
        // like the spec's per-code-unit walk.
        chunk = String(chunk);
        if (chunk.length === 0)
          return;
        if (this.#pendingHighSurrogate !== null) {
          chunk = this.#pendingHighSurrogate + chunk;
          this.#pendingHighSurrogate = null;
        }
        const lastCodeUnit =
          chunk.charCodeAt(chunk.length - 1);
        if (0xD800 <= lastCodeUnit && lastCodeUnit <= 0xDBFF) {
          this.#pendingHighSurrogate =
            chunk.slice(-1);
          chunk = chunk.slice(0, -1);
          if (chunk.length === 0)
            return;
        }
        controller.enqueue(this.#handle.encode(chunk));
      },
      flush: (controller) => {
        // https://encoding.spec.whatwg.org/#encode-and-flush
        if (this.#pendingHighSurrogate !== null) {
          controller.enqueue(new Uint8Array([0xEF, 0xBF, 0xBD]));
        }
      },
    });
  }

  get encoding() {
    return this.#handle.encoding;
  }

  get readable() {
    return this.#transform.readable;
  }

  get writable() {
    return this.#transform.writable;
  }
}

export class TextDecoderStream {
  #handle;
  #transform;

  constructor(encoding = 'utf-8', options = {}) {
    this.#handle = new TextDecoder(encoding, options);
    this.#transform = new TransformStream({
      transform: (chunk, controller) => {
        if (chunk === undefined) {
          throw new ERR_INVALID_ARG_TYPE('chunk', 'string', chunk);
        }
        const value = this.#handle.decode(chunk, kDecodeStreamingOptions);
        if (value)
          controller.enqueue(value);
      },
      flush: (controller) => {
        const value = this.#handle.decode();
        if (value)
          controller.enqueue(value);
      },
    });
  }

  get encoding() {
    return this.#handle.encoding;
  }

  get fatal() {
    return this.#handle.fatal;
  }

  get ignoreBOM() {
    return this.#handle.ignoreBOM;
  }

  get readable() {
    return this.#transform.readable;
  }

  get writable() {
    return this.#transform.writable;
  }
}

let requireBuiltin;
function lazyZlib() {
  requireBuiltin ??= createRequire(import.meta.filename);
  return requireBuiltin("node:zlib");
}

function formatConverter(value) {
  const format=String(value);
  if (format==="gzip" || format==="deflate" || format==="deflate-raw") return format;
  throw Object.assign(new TypeError("Unsupported compression format: "+format),{code:"ERR_INVALID_ARG_VALUE"});
}

function webPair(codec) {
  // This codec belongs exclusively to the Web pair. Its output is never
  // shared with Node data listeners or other pipes.
  codec._webOutput=true;
  return requireBuiltin("node:stream").Duplex.toWeb(codec);
}

export class CompressionStream {
  #handle;
  #transform;

  constructor(format) {
    format = formatConverter(format);
    switch (format) {
      case 'deflate':
        this.#handle = lazyZlib().createDeflate();
        break;
      case 'deflate-raw':
        this.#handle = lazyZlib().createDeflateRaw();
        break;
      case 'gzip':
        this.#handle = lazyZlib().createGzip();
        break;
    }
    this.#transform = webPair(this.#handle);
  }

  get readable() {
    return this.#transform.readable;
  }

  get writable() {
    return this.#transform.writable;
  }
}

export class DecompressionStream {
  #handle;
  #transform;

  constructor(format) {
    format = formatConverter(format);
    switch (format) {
      case 'deflate':
        this.#handle = lazyZlib().createInflate();
        break;
      case 'deflate-raw':
        this.#handle = lazyZlib().createInflateRaw();
        break;
      case 'gzip':
        this.#handle = lazyZlib().createGunzip();
        break;
    }
    this.#transform = webPair(this.#handle);
  }

  get readable() {
    return this.#transform.readable;
  }

  get writable() {
    return this.#transform.writable;
  }
}

for (const cls of [TextEncoderStream,TextDecoderStream,CompressionStream,DecompressionStream]) {
  Object.defineProperty(cls.prototype,Symbol.toStringTag,{value:cls.name,configurable:true});
  for (const key of Object.getOwnPropertyNames(cls.prototype))
    if (key!=="constructor") Object.defineProperty(cls.prototype,key,{enumerable:true});
}
