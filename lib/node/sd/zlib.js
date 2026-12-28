import {Transform} from "node:stream";
import {setImmediate as turn} from "node:timers/promises";
const native = globalThis.__zlib;
delete globalThis.__zlib;

function view(data) {
    if (typeof data === "string") return Buffer.from(data);
    if (data instanceof ArrayBuffer) return new Uint8Array(data);
    if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer,data.byteOffset,data.byteLength);
    throw new TypeError("Expected a string or byte source");
}
const empty = new Uint8Array(1).subarray(0,0);
class Codec extends Transform {
    constructor(bits, encode, options = {}) {
        super();
        this.bits = bits;
        this.encode = encode;
        this.level = options.level ?? -1;
        this.limit = options.maxOutputLength ?? Number.MAX_SAFE_INTEGER;
        if (!Number.isInteger(this.level) || this.level < -1 || this.level > 9 ||
            !Number.isSafeInteger(this.limit) || this.limit < 1) throw new RangeError("Invalid zlib options");
        this.total = 0;
    }
    close() {
        if (this.handle) native(this.handle);
        this.handle = this.output = null;
    }
    *step(input, finish) {
        let at = 0;
        if (!finish && !input.length) return;
        do {
            if (this.ended) {
                if (finish) return;
                if (this.encode || (this.bits !== 31 && this.bits !== 47))
                    throw Error("Trailing compressed data");
                this.close();
                this.ended = false;
            }
            // HTTP deflate can arrive with or without a zlib wrapper.
            if (this.bits === 0) this.bits = (input[at] & 15) === 8 ? 15 : -15;
            this.handle ??= native(this.bits, this.level, this.encode);
            this.output ??= this._webOutput ? new Uint8Array(16384) : Buffer.alloc(16384);
            const src = input.subarray(at, at+16384);
            const {read,written,done} = native(this.handle, src, this.output, finish);
            if (!done && !read && !written) throw Object.assign(Error("Unexpected end of compressed data"),
                                                               {code:"Z_BUF_ERROR"});
            at += read;
            this.total += written;
            if (this.total > this.limit) throw new RangeError("maxOutputLength exceeded");
            this.ended = done;
            // Recycle the scratch area for short output. Transfer a full block
            // downstream without copying or retaining it in the codec.
            let block;
            if (written && this._webOutput) {
                // Emit owned Uint8Arrays directly through Duplex.toWeb.
                // A partial block must not expose the recycled scratch tail.
                if (written===this.output.length) {
                    block=this.output;
                    this.output=null;
                } else block=this.output.slice(0,written);
            } else if (written) {
                block = this.output.subarray(0,written);
                if (written < 8192) block = Buffer.from(block);
                else this.output = null;
            }
            yield block;
        } while (at < input.length || (finish && !this.ended));
    }
    async *_apply(source) {
        let deadline = performance.now() + 2;
        try {
            for await (const chunk of source) {
                for (const block of this.step(view(chunk), false)) {
                    if (block) {
                        const value=this._decodeChunk(block);
                        if (value.length) yield value;
                    }
                    if (performance.now() >= deadline) { await turn(); deadline = performance.now()+2; }
                }
            }
            for (const block of this.step(empty, true)) {
                if (block) {
                    const value=this._decodeChunk(block);
                    if (value.length) yield value;
                }
                if (!this.ended) await turn();
            }
            const tail=this._endEncoding();
            if (tail) yield tail;
        } finally { this.close(); }
    }
}

function codec(bits, encode) {
    const create = options => new Codec(bits, encode, options);
    function sync(input, options) {
        const stream = create(options), output = [];
        try {
            for (const b of stream.step(view(input),false)) if (b) output.push(b);
            for (const b of stream.step(empty,true)) if (b) output.push(b);
            return output.length === 1 ? output[0] : Buffer.concat(output);
        } finally { stream.close(); }
    }
    function asyncRun(input, options, callback) {
        if (typeof options === "function") { callback = options; options = undefined; }
        if (typeof callback !== "function") throw new TypeError("Expected callback");
        const stream = create(options);
        const data = view(input);
        async function collect() {
            await turn();
            const output = [];
            for await (const b of stream._apply([data])) output.push(b);
            return output.length === 1 ? output[0] : Buffer.concat(output);
        }
        collect().then(b=>callback(null,b), e=>callback(e));
    }
    return [create, sync, asyncRun];
}
export const [createGzip, gzipSync, gzip] = codec(31,true);
export const [createGunzip, gunzipSync, gunzip] = codec(31,false);
export const [createDeflate, deflateSync, deflate] = codec(15,true);
export const [createInflate, inflateSync, inflate] = codec(15,false);
export const [createDeflateRaw, deflateRawSync, deflateRaw] = codec(-15,true);
export const [createInflateRaw, inflateRawSync, inflateRaw] = codec(-15,false);
export const [createUnzip, unzipSync, unzip] = codec(47,false);
export function decodeContent(source, codings) {
    for (const coding of codings) {
        const codec = coding === "deflate" ? new Codec(0,false) : createGunzip();
        source = codec._apply(source);
    }
    return source;
}
export default {createGzip,gzipSync,gzip,createGunzip,gunzipSync,gunzip,createDeflate,deflateSync,deflate,
    createInflate,inflateSync,inflate,createDeflateRaw,deflateRawSync,deflateRaw,
    createInflateRaw,inflateRawSync,inflateRaw,createUnzip,unzipSync,unzip};
