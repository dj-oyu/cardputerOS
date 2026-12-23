(() => {
    const {encode,decode,base64,compare,search,loadNumbers,writeText,swap,fillPattern} = globalThis.__bytes;
    delete globalThis.__bytes;
    const validText = globalThis.__validText;
    function bytes(value) {
        if (value instanceof ArrayBuffer) return new Uint8Array(value);
        if (ArrayBuffer.isView(value)) return new Uint8Array(value.buffer,value.byteOffset,value.byteLength);
        throw new TypeError("Expected byte source");
    }
    class TextEncoder {
        get encoding() { return "utf-8"; }
        encode(text = "") { return encode(String(text)); }
        encodeInto(text, dest) {
            if (!(dest instanceof Uint8Array)) throw new TypeError("Expected Uint8Array");
            return writeText(dest,String(text),0,dest.length,0,true);
        }
    }
    class TextDecoder {
        #tail = new Uint8Array();
        #start = true;
        constructor(label = "utf-8", options = {}) {
            if (!/^utf-?8$/i.test(String(label).trim())) throw new RangeError("Expected UTF-8");
            this.encoding = "utf-8";
            this.fatal = !!options.fatal;
            this.ignoreBOM = !!options.ignoreBOM;
        }
        decode(input = new Uint8Array(), {stream = false} = {}) {
            let b = bytes(input);
            if (this.#tail.length) {
                const joined = new Uint8Array(this.#tail.length + b.length);
                joined.set(this.#tail);
                joined.set(b,this.#tail.length);
                b = joined;
                this.#tail = new Uint8Array();
            }
            if (stream && b.length) {
                let i = b.length - 1;
                while (i && b.length-i < 4 && (b[i]&192) === 128) --i;
                const h = b[i], next = b[i+1];
                const n = h < 194 || h > 244 ? 1 : h < 224 ? 2 : h < 240 ? 3 : 4;
                if (b.length-i < n && !(h===224 && next<160 || h===237 && next>=160 ||
                    h===240 && next<144 || h===244 && next>=144)) {
                    this.#tail = b.slice(i);
                    b = b.subarray(0,i);
                }
            }
            if (this.fatal && b.length && !validText(b,false)) {
                this.#tail = new Uint8Array();
                this.#start = true;
                throw new TypeError("Invalid UTF-8");
            }
            let s = b.length ? decode(b) : "";
            if (s.length) {
                if (this.#start && !this.ignoreBOM && s.charCodeAt(0) === 65279) s = s.slice(1);
                this.#start = false;
            }
            if (!stream) this.#start = true;
            return s;
        }
    }
    const encoder = new TextEncoder();
    function encoding(name) {
        const key = String(name || "utf8").toLowerCase();
        switch (key) {
            case "utf-8": return "utf8";
            case "binary": return "latin1";
            case "ucs-2": case "ucs2": case "utf-16le": return "utf16le";
            case "utf16le": case "utf8": case "hex": case "base64": case "base64url":
            case "ascii": case "latin1": return key;
            default: throw Object.assign(new TypeError("Unknown encoding: " + key),{code:"ERR_UNKNOWN_ENCODING"});
        }
    }
    function fromText(s, name) {
        const enc = encoding(name);
        if (enc === "utf8") return encoder.encode(s);
        if (enc === "hex") {
            let n = s.search(/[^a-fA-F0-9]/);
            if (n < 0) n = s.length;
            return Uint8Array.fromHex(s.slice(0,n - n%2));
        }
        if (enc === "base64" || enc === "base64url") {
            // Fast, compact inputs fit one non-yielding QuickJS operation.
            // Larger and permissive Node inputs use the cooperative decoder.
            if (s.length && s.length <= 65536) {
                const padding = s.endsWith("==") ? 2 : s.endsWith("=") ? 1 : 0;
                const out = new Uint8Array(Math.floor((s.length-padding)*3/4));
                try {
                    const {read,written} = out.setFromBase64(s,{alphabet:enc});
                    if (read === s.length && written === out.length) return out;
                } catch (e) {
                    if (!(e instanceof SyntaxError)) throw e;
                }
            }
            return base64(s);
        }
        const wide = enc === "utf16le", out = new Uint8Array(s.length*(wide ? 2 : 1));
        writeText(out,s,0,out.length,wide ? 2 : 1);
        return out;
    }
    // Adapted from Node.js v26.15.1 lib/buffer.js, bidirectionalIndexOf.
    // The native call borrows a search window. Only strings need encoding.
    function bidirectionalIndexOf(buffer, val, byteOffset, end, enc, dir) {
        if (typeof end === "string") {
            enc = end;
            end = undefined;
        }
        if (typeof byteOffset === "string") {
            enc = byteOffset;
            byteOffset = undefined;
        }
        byteOffset = +byteOffset;
        const length = buffer.length;
        if (Number.isNaN(byteOffset)) byteOffset = dir ? 0 : length;
        byteOffset = Math.trunc(byteOffset);
        if (byteOffset < 0) byteOffset += length;
        end = end === undefined ? length : Math.max(0, Math.min(length, Math.trunc(end) || 0));
        let wide = false, size = 1;
        const text = typeof val === "string";
        if (typeof val === "number") val = val >>> 0;
        else {
            if (text) {
                enc = encoding(enc);
                val = fromText(val,enc);
            } else if (!(val instanceof Uint8Array)) {
                throw Object.assign(new TypeError("Expected a number, string or Uint8Array"),
                    {code:"ERR_INVALID_ARG_TYPE"});
            }
            size = val.byteLength;
            if (!size) return Math.min(end,Math.max(0,byteOffset));
            wide = typeof enc === "string" && /^(?:ucs-?2|utf-?16le)$/i.test(enc);
        }
        if (byteOffset < 0 && !dir) return -1;
        byteOffset = Math.max(0,byteOffset);
        if (dir && byteOffset + size > end) return -1;
        if (wide) {
            end -= end % 2;
            size -= size % 2;
            if (!size) return -1;
            if (byteOffset % 2) byteOffset += dir && text ? 1 : -1;
        }
        if (dir) return search(buffer,val,byteOffset,end,true,wide);
        return search(buffer,val,0,Math.min(end,byteOffset+size),false,wide);
    }
    function asBuffer(b) { return Object.setPrototypeOf(b,Buffer.prototype); }
    function size(n) {
        if (!Number.isSafeInteger(n) || n < 0) throw new RangeError("Invalid size");
        return n;
    }
    const modes = {utf8:0,ascii:1,latin1:1,utf16le:2,hex:3,base64:4,base64url:4};
    function validateOffset(value,name,max=Number.MAX_SAFE_INTEGER) {
        if (typeof value !== "number")
            throw Object.assign(new TypeError(name),{code:"ERR_INVALID_ARG_TYPE"});
        if (!Number.isInteger(value) || value < 0 || value > max)
            throw Object.assign(new RangeError(name),{code:"ERR_OUT_OF_RANGE"});
    }
    // Node.js lib/buffer.js copyImpl coerces offsets, unlike fill/compare.
    function copyIndex(value,name,max=Infinity) {
        if (!Number.isInteger(value)) {
            value = +value;
            value = Math.abs(value)<=Number.MAX_SAFE_INTEGER ? Math.floor(value) : 0;
        }
        validateOffset(value,name,max);
        return value;
    }
    function invalidType(name) {
        throw Object.assign(new TypeError(name),{code:"ERR_INVALID_ARG_TYPE"});
    }
    function swapWords(buf,width) {
        if (buf.length % width)
            throw Object.assign(new RangeError("Buffer size must be a multiple of "+width*8+"-bits"),
                                {code:"ERR_INVALID_BUFFER_SIZE"});
        if (buf.length) swap(buf,width);
        return buf;
    }
    class Buffer extends Uint8Array {
        // Adapted from Node.js v26.15.1 lib/buffer.js Buffer.prototype.write.
        write(string,offset,length,enc) {
            const total = this.length;
            if (typeof string !== "string")
                throw Object.assign(new TypeError("Expected string"),{code:"ERR_INVALID_ARG_TYPE"});
            if (offset === undefined) return writeText(this,string,0,total,0);
            if (length === undefined && typeof offset === "string") {
                enc = offset;
                length = total;
                offset = 0;
            } else {
                validateOffset(offset,"offset",total);
                const remaining = total - offset;
                if (length === undefined) length = remaining;
                else if (typeof length === "string") {
                    enc = length;
                    length = remaining;
                } else {
                    validateOffset(length,"length",total);
                    if (length > remaining) length = remaining;
                }
            }
            return writeText(this,string,offset,length,modes[encoding(enc)]);
        }
        swap16() { return swapWords(this,2); }
        swap32() { return swapWords(this,4); }
        swap64() { return swapWords(this,8); }
        static from(value, enc, len) {
            if (typeof value === "string") return asBuffer(fromText(value, enc));
            if (value instanceof ArrayBuffer) return new Buffer(value,enc,len);
            if (value?.type === "Buffer") value = value.data;
            if (Array.isArray(value) || ArrayBuffer.isView(value)) return new Buffer(value);
            throw new TypeError("Invalid Buffer input");
        }
        static alloc(n, fill = 0, enc) {
            const b = new Buffer(size(n));
            return fill === 0 ? b : b.fill(fill,0,n,enc);
        }
        static allocUnsafe(n) { return new Buffer(size(n)); }
        static allocUnsafeSlow(n) { return Buffer.allocUnsafe(n); }
        static isBuffer(b) { return b instanceof Buffer; }
        static isEncoding(name) {
            if (typeof name !== "string" || !name) return false;
            try { encoding(name); return true; } catch { return false; }
        }
        static byteLength(value, enc) {
            if (typeof value !== "string") return bytes(value).length;
            // Node.js byteLength and base64ByteLength count the input as
            // valid, even when decoding would stop early or skip whitespace.
            let n = value.length;
            if (!n) return 0;
            let key;
            try { key = encoding(enc); } catch { key = "utf8"; }
            if (key === "utf8") return encode(value,true);
            if (key === "utf16le") return n*2;
            if (key === "hex") return n>>>1;
            if (key === "base64" || key === "base64url") {
                if (value.charCodeAt(n-1)===61) n--;
                if (n>1 && value.charCodeAt(n-1)===61) n--;
                return (n*3)>>>2;
            }
            return n;
        }
        static concat(list, total = list.reduce((n,b) => n+b.length,0)) {
            const out = Buffer.alloc(total);
            let pos = 0;
            for (const b of list) {
                if (!(b instanceof Uint8Array)) throw new TypeError("Expected bytes");
                const n = Math.min(b.length,total-pos);
                out.set(b.subarray(0,n),pos);
                pos += n;
            }
            return out;
        }
        static compare(a,b) {
            if (!(a instanceof Uint8Array && b instanceof Uint8Array)) invalidType("Expected bytes");
            return compare(a,b);
        }
        // Adapted from Node.js v26.15.1 lib/buffer.js compare and _fill.
        compare(target,targetStart,targetEnd,sourceStart,sourceEnd) {
            if (arguments.length===1) return Buffer.compare(this,target);
            if (!(target instanceof Uint8Array)) invalidType("target");
            if (targetStart===undefined) targetStart=0;
            else validateOffset(targetStart,"targetStart");
            if (targetEnd===undefined) targetEnd=target.length;
            else validateOffset(targetEnd,"targetEnd",target.length);
            if (sourceStart===undefined) sourceStart=0;
            else validateOffset(sourceStart,"sourceStart");
            if (sourceEnd===undefined) sourceEnd=this.length;
            else validateOffset(sourceEnd,"sourceEnd",this.length);
            if (sourceStart>=sourceEnd) return targetStart>=targetEnd ? 0 : -1;
            if (targetStart>=targetEnd) return 1;
            return compare(this.subarray(sourceStart,sourceEnd),target.subarray(targetStart,targetEnd));
        }
        indexOf(val, offset, end, enc) { return bidirectionalIndexOf(this,val,offset,end,enc,true); }
        lastIndexOf(val, offset, end, enc) { return bidirectionalIndexOf(this,val,offset,end,enc,false); }
        includes(val, offset, end, enc) { return bidirectionalIndexOf(this,val,offset,end,enc,true)!==-1; }
        equals(other) { return this.compare(other) === 0; }
        slice(start,end) { return this.subarray(start,end); }
        copy(dest, pos=0, start=0, end=this.byteLength) {
            if (!ArrayBuffer.isView(dest)) invalidType("target");
            pos = copyIndex(pos,"targetStart");
            start = copyIndex(start,"sourceStart",this.byteLength);
            end = copyIndex(end,"sourceEnd");
            const n = Math.min(dest.byteLength-pos,Math.min(end,this.byteLength)-start);
            if (n<=0) return 0;
            // Same typed array kind makes QuickJS use memmove for aliases.
            const target = dest instanceof Uint8Array ? dest : bytes(dest);
            Uint8Array.prototype.set.call(target,this.subarray(start,start+n),pos);
            return n;
        }
        fill(value, start, end, enc) {
            let mode=0;
            if (typeof value==="string") {
                if (start===undefined || typeof start==="string") {
                    enc=start; start=0; end=this.length;
                } else if (typeof end==="string") {
                    enc=end; end=this.length;
                }
                if (enc!=null && typeof enc!=="string") invalidType("encoding");
                mode=modes[encoding(enc)];
                if (!value.length) value=0;
                else if (value.length===1 && (mode===1 || (mode===0 && value.charCodeAt(0)<128)))
                    value=value.charCodeAt(0);
            }
            if (start===undefined) { start=0; end=this.length; }
            else {
                validateOffset(start,"offset");
                if (end===undefined) end=this.length;
                else validateOffset(end,"end",this.length);
            }
            if (start>=end) return this;
            if (typeof value!=="string") {
                if (!ArrayBuffer.isView(value)) return super.fill(value,start,end);
                if (!(value instanceof Uint8Array)) value=bytes(value);
            }
            if (!fillPattern(this,value,start,end-start,mode))
                throw Object.assign(new TypeError("Empty fill pattern"),{code:"ERR_INVALID_ARG_VALUE"});
            return this;
        }
        toJSON() { return {type:"Buffer", data:Array.from(this)}; }
        toString(name, start=0, end=this.length) {
            const b = start===0 && end===this.length ? this :
                this.subarray(Math.max(0,start),Math.max(0,end));
            if (!b.length) return "";
            const enc = encoding(name);
            if (enc==="utf8") return decode(b);
            if (enc==="hex") return b.toHex();
            if (enc==="base64") return b.toBase64();
            if (enc==="base64url") return b.toBase64({alphabet:"base64url", omitPadding:true});
            return decode(b,enc==="ascii" ? 1 : enc==="utf16le" ? 2 : 3);
        }
    }
    // Engines that always return Uint8Array from subarray lose Buffer's
    // methods. Restore only the prototype, keeping the shared byte range.
    if (!(new Buffer(0).subarray(0) instanceof Buffer)) {
        const subarray = Uint8Array.prototype.subarray;
        Object.defineProperty(Buffer.prototype,"subarray",{
            configurable:true, writable:true,
            value(start,end) { return asBuffer(subarray.call(this,start,end)); }
        });
    }
    // Keep numeric code off the heap until the first method lookup. Cache
    // each accessed method as a plain property for subsequent calls.
    let numbers;
    const define = Object.defineProperty;
    function install(target,name,value) {
        define(target,name,{value,writable:true,configurable:true,enumerable:true});
    }
    for (const name of `readBigUInt64LE readBigUInt64BE readBigUint64LE readBigUint64BE readBigInt64LE
        readBigInt64BE writeBigUInt64LE writeBigUInt64BE writeBigUint64LE writeBigUint64BE
        writeBigInt64LE writeBigInt64BE readUIntLE readUInt32LE readUInt16LE readUInt8
        readUIntBE readUInt32BE readUInt16BE readUintLE readUint32LE readUint16LE
        readUint8 readUintBE readUint32BE readUint16BE readIntLE readInt32LE readInt16LE
        readInt8 readIntBE readInt32BE readInt16BE writeUIntLE writeUInt32LE writeUInt16LE
        writeUInt8 writeUIntBE writeUInt32BE writeUInt16BE writeUintLE writeUint32LE
        writeUint16LE writeUint8 writeUintBE writeUint32BE writeUint16BE writeIntLE
        writeInt32LE writeInt16LE writeInt8 writeIntBE writeInt32BE writeInt16BE
        readFloatLE readFloatBE readDoubleLE readDoubleBE writeFloatLE writeFloatBE
        writeDoubleLE writeDoubleBE`.split(/\s+/)) {
        define(Buffer.prototype,name,{
            configurable:true, enumerable:true,
            get() {
                numbers ??= loadNumbers();
                const method = numbers[name];
                if (Object.getOwnPropertyDescriptor(Buffer.prototype,name)?.configurable)
                    install(Buffer.prototype,name,method);
                return method;
            },
            set(value) { install(this,name,value); }
        });
    }
    // QuickJS already implements the HTML codecs, including Latin-1 and
    // InvalidCharacterError. Node additionally distinguishes missing input.
    const {atob:decode64,btoa:encode64} = globalThis;
    function missingInput() {
        throw Object.assign(new TypeError('The "input" argument must be specified'),{code:"ERR_MISSING_ARGS"});
    }
    Object.assign(globalThis,{Buffer, TextEncoder, TextDecoder,
        atob(input) { return arguments.length ? decode64(input) : missingInput(); },
        btoa(input) { return arguments.length ? encode64(input) : missingInput(); }
    });
})();
