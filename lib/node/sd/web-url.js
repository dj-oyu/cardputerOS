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

// Adapted from Node.js v26.15.1 internal/querystring, querystring and internal/url.
// Bootstrap before ESM loading. Keep the form and legacy query codecs together.
const __nodeQuery = (() => {
const uncurry = fn => Function.call.bind(fn);
const StringPrototypeSlice = uncurry(String.prototype.slice);
const StringPrototypeCharCodeAt = uncurry(String.prototype.charCodeAt);
const StringPrototypeIndexOf = uncurry(String.prototype.indexOf);
const StringPrototypeToUpperCase = uncurry(String.prototype.toUpperCase);
const StringPrototypeToWellFormed = uncurry(String.prototype.toWellFormed);
const NumberPrototypeToString = uncurry(Number.prototype.toString);
const ArrayPrototypePush = uncurry(Array.prototype.push);
const ArrayPrototypeJoin = uncurry(Array.prototype.join);
const { Buffer, decodeURIComponent } = globalThis;
class ERR_INVALID_URI extends URIError {
  constructor() { super("URI malformed"); this.code = "ERR_INVALID_URI"; }
}
const hexTable = new Array(256);
for (let i = 0; i < 256; ++i)
  hexTable[i] = '%' +
                StringPrototypeToUpperCase((i < 16 ? '0' : '') +
                                           NumberPrototypeToString(i, 16));

const latin1HexTable = new Array(128);
for (let codePoint = 0x80; codePoint < 0x100; codePoint++) {
  latin1HexTable[codePoint - 0x80] = hexTable[0xC0 | (codePoint >> 6)] +
                                  hexTable[0x80 | (codePoint & 0x3F)];
}

const isHexTable = new Int8Array([
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 0 - 15
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 16 - 31
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 32 - 47
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, // 48 - 63
  0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 64 - 79
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 80 - 95
  0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 96 - 111
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 112 - 127
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 128 ...
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // ... 256
]);

/**
 * @param {string} str
 * @param {Int8Array} noEscapeTable
 * @param {string[]} hexTable
 * @returns {string}
 */
function encodeStr(str, noEscapeTable, hexTable) {
  const len = str.length;
  if (len === 0)
    return '';

  let out = '';
  let lastPos = 0;
  let i = 0;

  outer:
  for (; i < len; i++) {
    let c = StringPrototypeCharCodeAt(str, i);

    // ASCII
    while (c < 0x80) {
      if (noEscapeTable[c] !== 1) {
        if (lastPos < i)
          out += StringPrototypeSlice(str, lastPos, i);
        lastPos = i + 1;
        out += hexTable[c];
      }

      if (++i === len)
        break outer;

      c = StringPrototypeCharCodeAt(str, i);
    }

    if (lastPos < i)
      out += StringPrototypeSlice(str, lastPos, i);

    // Multi-byte characters ...
    if (c < 0x800) {
      lastPos = i + 1;
      out += c < 0x100 ? latin1HexTable[c - 0x80] :
        hexTable[0xC0 | (c >> 6)] + hexTable[0x80 | (c & 0x3F)];
      continue;
    }
    if (c < 0xD800 || c >= 0xE000) {
      lastPos = i + 1;
      out += hexTable[0xE0 | (c >> 12)] +
             hexTable[0x80 | ((c >> 6) & 0x3F)] +
             hexTable[0x80 | (c & 0x3F)];
      continue;
    }
    // Surrogate pair
    ++i;

    // This branch should never happen because all URLSearchParams entries
    // should already be converted to USVString. But, included for
    // completion's sake anyway.
    if (i >= len)
      throw new ERR_INVALID_URI();

    const c2 = StringPrototypeCharCodeAt(str, i) & 0x3FF;

    lastPos = i + 1;
    c = 0x10000 + (((c & 0x3FF) << 10) | c2);
    out += hexTable[0xF0 | (c >> 18)] +
           hexTable[0x80 | ((c >> 12) & 0x3F)] +
           hexTable[0x80 | ((c >> 6) & 0x3F)] +
           hexTable[0x80 | (c & 0x3F)];
  }
  if (lastPos === 0)
    return str;
  if (lastPos < len)
    return out + StringPrototypeSlice(str, lastPos);
  return out;
}

const unhexTable = new Int8Array([
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, // 0 - 15
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, // 16 - 31
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, // 32 - 47
  +0, +1, +2, +3, +4, +5, +6, +7, +8, +9, -1, -1, -1, -1, -1, -1, // 48 - 63
  -1, 10, 11, 12, 13, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1, // 64 - 79
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, // 80 - 95
  -1, 10, 11, 12, 13, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1, // 96 - 111
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, // 112 - 127
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, // 128 ...
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
  -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,  // ... 255
]);
/**
 * A safe fast alternative to decodeURIComponent
 * @param {string} s
 * @param {boolean} decodeSpaces
 * @returns {string}
 */
function unescapeBuffer(s, decodeSpaces) {
  // No encoded bytes: latin1-copy the string without walking %XX.
  if (StringPrototypeIndexOf(s, '%') === -1) {
    if (!decodeSpaces || StringPrototypeIndexOf(s, '+') === -1)
      return Buffer.from(s, 'latin1');
  }
  const out = Buffer.allocUnsafe(s.length);
  let index = 0;
  let outIndex = 0;
  let currentChar;
  let nextChar;
  let hexHigh;
  let hexLow;
  const maxLength = s.length - 2;
  // Flag to know if some hex chars have been decoded
  let hasHex = false;
  while (index < s.length) {
    currentChar = StringPrototypeCharCodeAt(s, index);
    if (currentChar === 43 /* '+' */ && decodeSpaces) {
      out[outIndex++] = 32; // ' '
      index++;
      continue;
    }
    if (currentChar === 37 /* '%' */ && index < maxLength) {
      currentChar = StringPrototypeCharCodeAt(s, ++index);
      hexHigh = unhexTable[currentChar];
      if (!(hexHigh >= 0)) {
        out[outIndex++] = 37; // '%'
        continue;
      } else {
        nextChar = StringPrototypeCharCodeAt(s, ++index);
        hexLow = unhexTable[nextChar];
        if (!(hexLow >= 0)) {
          out[outIndex++] = 37; // '%'
          index--;
        } else {
          hasHex = true;
          currentChar = hexHigh * 16 + hexLow;
        }
      }
    }
    out[outIndex++] = currentChar;
    index++;
  }
  return hasHex ? out.slice(0, outIndex) : out;
}

function toUSVString(value) {
  return typeof value === 'string' ?
    StringPrototypeToWellFormed(value) :
    StringPrototypeToWellFormed(`${value}`);
}

function unescapeFormComponent(s) {
  try {
    return decodeURIComponent(s);
  } catch {
    return unescapeBuffer(s).toString();
  }
}

function hasPercentHex(s, start) {
  const end = s.length - 2;
  for (let i = start; i !== -1 && i < end;
    i = StringPrototypeIndexOf(s, '%', i + 1)) {
    if (isHexTable[StringPrototypeCharCodeAt(s, i + 1)] === 1 &&
        isHexTable[StringPrototypeCharCodeAt(s, i + 2)] === 1) {
      return true;
    }
  }
  return false;
}

function decodeFormComponent(qs, start, end) {
  if (start >= end) {
    return '';
  }
  const s = qs.slice(start, end);
  const plus = s.indexOf('+');
  const pct = s.indexOf('%');
  if (plus === -1 && pct === -1) {
    return s;
  }
  const replaced = plus === -1 ? s : s.replaceAll('+', ' ');
  // Only percent-decode when a complete %HH sequence exists. A lone '%' or
  // a '%' followed by a non-hex character must be left intact so later
  // serialization can encode the raw bytes.
  if (pct === -1 || !hasPercentHex(replaced, pct)) {
    return replaced;
  }
  return unescapeFormComponent(replaced);
}

// application/x-www-form-urlencoded parser
// Ref: https://url.spec.whatwg.org/#concept-urlencoded-parser
function parseParams(qs) {
  const len = qs.length;
  let i = qs[0] === '?' ? 1 : 0;
  if (i >= len) {
    return [];
  }

  const out = [];
  // Native indexOf/slice/push outperform primordials on this tight loop.
  const encoded = qs.indexOf('+', i) !== -1 || qs.indexOf('%', i) !== -1;
  // The next '=' at or after `i`, kept across pairs so that a run of pairs
  // with no '=' does not rescan the rest of the string for each pair.
  if (!encoded && qs.indexOf('&', i) === -1) {
    const at = qs.indexOf('=', i);
    return at < 0 ? [qs.slice(i), ''] : [qs.slice(i, at), qs.slice(at + 1)];
  }
  let eq = -2;
  while (i < len) {
    let amp = qs.indexOf('&', i);
    if (amp === -1) {
      amp = len;
    }
    if (amp !== i) {
      if (eq !== -1 && eq < i) {
        eq = qs.indexOf('=', i);
      }
      if (eq === -1 || eq > amp) {
        out.push(encoded ? decodeFormComponent(qs, i, amp) : qs.slice(i, amp), '');
      } else {
        out.push(
          encoded ? decodeFormComponent(qs, i, eq) : qs.slice(i, eq),
          encoded ? decodeFormComponent(qs, eq + 1, amp) : qs.slice(eq + 1, amp),
        );
      }
    }
    i = amp + 1;
  }
  return out;
}

// Adapted from querystring's implementation.
// Ref: https://url.spec.whatwg.org/#concept-urlencoded-byte-serializer
const noEscape = new Int8Array([
/*
  0, 1, 2, 3, 4, 5, 6, 7, 8, 9, A, B, C, D, E, F
*/
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 0x00 - 0x0F
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 0x10 - 0x1F
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 0, // 0x20 - 0x2F
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, // 0x30 - 0x3F
  0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, // 0x40 - 0x4F
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, // 0x50 - 0x5F
  0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, // 0x60 - 0x6F
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,  // 0x70 - 0x7F
]);

// Special version of hexTable that uses `+` for U+0020 SPACE.
const paramHexTable = hexTable.slice();
paramHexTable[0x20] = '+';

// application/x-www-form-urlencoded serializer
// Ref: https://url.spec.whatwg.org/#concept-urlencoded-serializer
function serializeParams(array) {
  const len = array.length;
  if (len === 0)
    return '';

  if (len === 2) {
    return encodeStr(array[0], noEscape, paramHexTable) + '=' +
           encodeStr(array[1], noEscape, paramHexTable);
  }

  const pairs = new Array(len / 2);
  for (let i = 0, j = 0; i < len; i += 2, ++j) {
    pairs[j] = encodeStr(array[i], noEscape, paramHexTable) + '=' +
               encodeStr(array[i + 1], noEscape, paramHexTable);
  }
  return ArrayPrototypeJoin(pairs, '&');
}

// for merge sort
function merge(out, start, mid, end, lBuffer) {
  const sizeLeft = mid - start;
  for (let index = 0; index < sizeLeft; index++)
    lBuffer[index] = out[start + index];

  let left = 0;
  let right = mid;
  let output = start;
  while (left < sizeLeft && right < end) {
    if (lBuffer[left] <= out[right]) {
      out[output++] = lBuffer[left++];
      out[output++] = lBuffer[left++];
    } else {
      out[output++] = out[right++];
      out[output++] = out[right++];
    }
  }
  while (left < sizeLeft)
    out[output++] = lBuffer[left++];
}


class URLSearchParams {
  #searchParams = [];
  #serialized;
  #update;
  constructor(init = "", update) {
    this.#update = update;
    if (init == null) return;
    if (typeof init !== "object" && typeof init !== "function") {
      this._parse(init);
    } else {
      for (const entry of init[Symbol.iterator] ? init : Object.entries(init)) {
        if (entry === null || typeof entry !== "object" || !entry[Symbol.iterator])
          throw new TypeError("Expected key/value pair");
        const pair = [...entry];
        if (pair.length !== 2) throw new TypeError("Expected key/value pair");
        this.#searchParams.push(toUSVString(pair[0]), toUSVString(pair[1]));
      }
    }
  }
  _parse(s) {
    this.#searchParams = parseParams(toUSVString(s));
    this.#serialized = undefined;
  }
  #markUpdated() {
    this.#serialized = undefined;
    this.#update?.();
  }
  get size() {
    if (typeof this !== 'object' || this === null || !(#searchParams in this))
      throw new TypeError('Invalid URLSearchParams receiver');
    return this.#searchParams.length / 2;
  }

  append(name, value) {
    if (typeof this !== 'object' || this === null || !(#searchParams in this))
      throw new TypeError('Invalid URLSearchParams receiver');

    if (arguments.length < 2) {
      throw new TypeError("Missing URLSearchParams argument");
    }

    name = toUSVString(name);
    value = toUSVString(value);
    ArrayPrototypePush(this.#searchParams, name, value);
    this.#markUpdated();
  }

  delete(name, value = undefined) {
    if (typeof this !== 'object' || this === null || !(#searchParams in this))
      throw new TypeError('Invalid URLSearchParams receiver');

    if (arguments.length < 1) {
      throw new TypeError("Missing URLSearchParams argument");
    }

    const list = this.#searchParams;
    name = toUSVString(name);
    const { length } = list;
    let write = 0;

    if (value !== undefined) {
      value = toUSVString(value);
      for (let i = 0; i < length; i += 2) {
        if (list[i] === name && list[i + 1] === value) {
          continue;
        }
        if (write !== i) {
          list[write] = list[i];
          list[write + 1] = list[i + 1];
        }
        write += 2;
      }
    } else {
      for (let i = 0; i < length; i += 2) {
        if (list[i] === name) {
          continue;
        }
        if (write !== i) {
          list[write] = list[i];
          list[write + 1] = list[i + 1];
        }
        write += 2;
      }
    }

    if (write !== length) {
      list.length = write;
      this.#serialized = undefined;
    }

    this.#update?.();
  }

  get(name) {
    if (typeof this !== 'object' || this === null || !(#searchParams in this))
      throw new TypeError('Invalid URLSearchParams receiver');

    if (arguments.length < 1) {
      throw new TypeError("Missing URLSearchParams argument");
    }

    const list = this.#searchParams;
    name = toUSVString(name);
    const { length } = list;
    for (let i = 0; i < length; i += 2) {
      if (list[i] === name) {
        return list[i + 1];
      }
    }
    return null;
  }

  getAll(name) {
    if (typeof this !== 'object' || this === null || !(#searchParams in this))
      throw new TypeError('Invalid URLSearchParams receiver');

    if (arguments.length < 1) {
      throw new TypeError("Missing URLSearchParams argument");
    }

    const list = this.#searchParams;
    const values = [];
    name = toUSVString(name);
    const { length } = list;
    for (let i = 0; i < length; i += 2) {
      if (list[i] === name) {
        values[values.length] = list[i + 1];
      }
    }
    return values;
  }

  has(name, value = undefined) {
    if (typeof this !== 'object' || this === null || !(#searchParams in this))
      throw new TypeError('Invalid URLSearchParams receiver');

    if (arguments.length < 1) {
      throw new TypeError("Missing URLSearchParams argument");
    }

    const list = this.#searchParams;
    name = toUSVString(name);

    if (value !== undefined) {
      value = toUSVString(value);
    }

    const { length } = list;
    for (let i = 0; i < length; i += 2) {
      if (list[i] === name) {
        if (value === undefined || list[i + 1] === value) {
          return true;
        }
      }
    }

    return false;
  }

  set(name, value) {
    if (typeof this !== 'object' || this === null || !(#searchParams in this))
      throw new TypeError('Invalid URLSearchParams receiver');

    if (arguments.length < 2) {
      throw new TypeError("Missing URLSearchParams argument");
    }

    const list = this.#searchParams;
    name = toUSVString(name);
    value = toUSVString(value);
    const { length } = list;

    // If there are any name-value pairs whose name is `name`, in `list`, set
    // the value of the first such name-value pair to `value` and remove the
    // others.
    let found = false;
    let write = 0;
    for (let i = 0; i < length; i += 2) {
      const cur = list[i];
      let keep = true;
      if (cur === name) {
        if (!found) {
          list[write] = cur;
          list[write + 1] = value;
          found = true;
        } else {
          keep = false;
        }
      } else if (write !== i) {
        list[write] = cur;
        list[write + 1] = list[i + 1];
      }
      if (keep)
        write += 2;
    }

    if (found && write !== length) {
      list.length = write;
    }

    // Otherwise, append a new name-value pair whose name is `name` and value
    // is `value`, to `list`.
    if (!found) {
      ArrayPrototypePush(list, name, value);
    }

    this.#markUpdated();
  }

  sort() {
    if (typeof this !== 'object' || this === null || !(#searchParams in this))
      throw new TypeError('Invalid URLSearchParams receiver');

    const a = this.#searchParams;
    const len = a.length;

    if (len <= 2) {
      // Nothing needs to be done.
    } else if (len < 100) {
      // 100 is found through testing.
      // Simple stable in-place insertion sort
      // Derived from v8/src/js/array.js
      for (let i = 2; i < len; i += 2) {
        const curKey = a[i];
        const curVal = a[i + 1];
        let j;
        for (j = i - 2; j >= 0; j -= 2) {
          if (a[j] > curKey) {
            a[j + 2] = a[j];
            a[j + 3] = a[j + 1];
          } else {
            break;
          }
        }
        a[j + 2] = curKey;
        a[j + 3] = curVal;
      }
    } else {
      // Bottom-up iterative stable merge sort
      const lBuffer = new Array(len);
      for (let step = 2; step < len; step *= 2) {
        for (let start = 0; start < len - 2; start += 2 * step) {
          const mid = start + step;
          let end = mid + step;
          end = end < len ? end : len;
          if (mid > end)
            continue;
          merge(a, start, mid, end, lBuffer);
        }
      }
    }

    this.#markUpdated();
  }


  *keys() { for (let i=0; i<this.#searchParams.length; i+=2) yield this.#searchParams[i]; }
  *values() { for (let i=1; i<this.#searchParams.length; i+=2) yield this.#searchParams[i]; }
  *entries() {
    for (let i=0; i<this.#searchParams.length; i+=2)
      yield [this.#searchParams[i],this.#searchParams[i+1]];
  }
  [Symbol.iterator]() { return this.entries(); }
  forEach(callback, thisArg) {
    if (typeof callback !== "function") throw new TypeError("Expected callback");
    for (let i=0; i<this.#searchParams.length; i+=2)
      callback.call(thisArg,this.#searchParams[i+1],this.#searchParams[i],this);
  }
  toString() {
    if (typeof this !== 'object' || this === null || !(#searchParams in this))
      throw new TypeError('Invalid URLSearchParams receiver');

    if (this.#serialized !== undefined) {
      return this.#serialized;
    }
    const serialized = serializeParams(this.#searchParams);
    this.#serialized = serialized;
    return serialized;
  }
}

// Hierarchical URLs for the IPv4 and local-file backends.
    function escape(s) {
        return s.toWellFormed().replace(/[^\x21-\x7e]|["<>]/gu, c=>encodeURIComponent(c));
    }
    function normalize(s) {
        if (!s.includes("/.") && !/%2e/i.test(s)) return s;
        const parts=[];
        const input = s.split("/");
        for (let i=1;i<input.length;i++) {
            const part=input[i], dot=part.replace(/%2e/gi,".");
            if (dot==="..") parts.pop();
            if (dot!=="." && dot!=="..") parts.push(part);
            else if (i===input.length-1) parts.push("");
        }
        return "/"+parts.join("/");
    }
    const ports = {"http:":"80","https:":"443","ws:":"80","wss:":"443"};
    class URL {
        #search = "";
        #hash = "";
        #path = "/";
        #params;
        constructor(input, base) {
            let s = String(input).trim();
            if (!/^[a-z][a-z0-9+.-]*:/i.test(s) && base!==undefined) {
                const b = new URL(base), host=b.protocol+"//"+b.host;
                if (s.startsWith("//")) s=b.protocol+s;
                else if (s.startsWith("/")) s=host+s;
                else if (!s || s.startsWith("#")) s=host+b.pathname+b.search+s;
                else if (s.startsWith("?")) s=host+b.pathname+s;
                else s=host+b.pathname.slice(0,b.pathname.lastIndexOf("/")+1)+s;
            }
            const m = /^(https?|wss?|file):\/\/([a-z0-9._-]*)(?::([0-9]+))?(\/[^?#]*)?(\?[^#]*)?(#.*)?$/i.exec(s);
            if (!m || s.includes("\\") || Number(m[3])>65535) throw new TypeError("Invalid URL");
            this.protocol=m[1].toLowerCase()+":";
            this.hostname=m[2].toLowerCase();
            if (this.protocol!=="file:" && !this.hostname) throw new TypeError("Missing host");
            const p = m[3]===undefined ? "" : String(Number(m[3]));
            this.port=p===ports[this.protocol] ? "" : p;
            this.pathname=m[4] || "/";
            this.search=m[5] || "";
            this.hash=m[6] || "";
        }
        get host() { return this.hostname+(this.port ? ":"+this.port : ""); }
        get origin() { return this.protocol==="file:" ? "null" : this.protocol+"//"+this.host; }
        get pathname() { return this.#path; }
        set pathname(v) {
            const s = String(v);
            this.#path=normalize(escape(s.startsWith("/") ? s : "/"+s).replace(/\?/g,"%3F").replace(/#/g,"%23"));
        }
        get searchParams() {
            return this.#params ??= new URLSearchParams(this.#search,()=>{ this.#search = undefined; });
        }
        get search() {
            if (this.#search === undefined) {
                const q = String(this.#params);
                this.#search = q ? "?"+q : "";
            }
            return this.#search;
        }
        set search(v) {
            const q=String(v).replace(/^\?/,"");
            this.#search=q ? "?"+escape(q).replace(/#/g,"%23") : "";
            this.#params?._parse(this.#search);
        }
        get hash() { return this.#hash; }
        set hash(v) {
            const h=String(v).replace(/^#/,"");
            this.#hash=h ? "#"+escape(h) : "";
        }
        get href() { return this.protocol+"//"+this.host+this.pathname+this.search+this.hash; }
        toString() { return this.href; }
        toJSON() { return this.href; }
        static canParse(input,base) { try { new URL(input,base); return true; } catch { return false; } }
    }
    Object.assign(globalThis,{URL,URLSearchParams});
    return Object.freeze({encodeStr,hexTable:Object.freeze(hexTable),
        isHexTable:Object.freeze(Array.from(isHexTable)),unescapeBuffer,
        StringPrototypeSlice,StringPrototypeIndexOf,StringPrototypeCharCodeAt});
})();
