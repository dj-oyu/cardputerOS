// TextEncoder and TextDecoder, for node (bytes.js) and the pages of the Web app (lib/web/page.js).
globalThis.__textCodecs = ({encode,decode,writeText,validText}) => {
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
    return {bytes,TextEncoder,TextDecoder};
};
