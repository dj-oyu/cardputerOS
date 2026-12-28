const native = globalThis.__crypto;
delete globalThis.__crypto;
export const webcrypto = globalThis.crypto;
export const {randomUUID,getRandomValues,subtle} = webcrypto;
function view(x) {
    if (x instanceof ArrayBuffer) return new Uint8Array(x);
    if (ArrayBuffer.isView(x)) return new Uint8Array(x.buffer,x.byteOffset,x.byteLength);
    throw new TypeError("Expected bytes");
}
function bytes(x, enc) { return typeof x==="string" ? Buffer.from(x,enc) : view(x); }
function bits(name) {
    const m = /^sha[-_]?(256|384|512)$/i.exec(name);
    if (!m) throw new TypeError("Unsupported hash: " + name);
    return Number(m[1]);
}
class Digest {
    #handle;
    constructor(handle) { this.#handle = handle; }
    update(input, enc) {
        native(1,this.#handle,bytes(input,enc));
        return this;
    }
    digest(enc) {
        const value = Object.setPrototypeOf(native(2,this.#handle), Buffer.prototype);
        return enc && enc !== "buffer" ? value.toString(enc) : value;
    }
}
export const createHash = name => new Digest(native(0,bits(name)));
export const createHmac = (name,key) => new Digest(native(0,bits(name),bytes(key)));
export const getHashes = () => ["sha256","sha384","sha512"];
export function timingSafeEqual(a,b) { return native(4,view(a),view(b)); }
export function randomBytes(n,callback) {
    const value = Buffer.alloc(n);
    function fill() {
        for (let i=0; i<n; i+=65536) getRandomValues(value.subarray(i,i+65536));
        return value;
    }
    if (callback === undefined) return fill();
    if (typeof callback !== "function") throw new TypeError("Expected callback");
    queueMicrotask(() => {
        try { fill(); } catch (e) { callback(e); return; }
        callback(null,value);
    });
}
export default {webcrypto,subtle,createHash,createHmac,getHashes,timingSafeEqual,
                randomBytes,randomUUID,getRandomValues};
