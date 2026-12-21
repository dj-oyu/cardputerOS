export const {Buffer,Blob,File,atob,btoa} = globalThis;
const validate = globalThis.__validText;
delete globalThis.__validText;
// Match Node's buffer.isAscii/isUtf8 input types. Reinterpret other
// typed arrays as bytes without copying the backing store.
function view(input) {
    if (input instanceof Uint8Array) return input;
    if (input instanceof ArrayBuffer) return new Uint8Array(input);
    if (ArrayBuffer.isView(input) && !(input instanceof DataView))
        return new Uint8Array(input.buffer,input.byteOffset,input.byteLength);
    throw Object.assign(new TypeError("Expected ArrayBuffer or TypedArray"),{code:"ERR_INVALID_ARG_TYPE"});
}
export function isAscii(input) { return validate(view(input),true); }
export function isUtf8(input) { return validate(view(input),false); }
export default {Buffer,Blob,File,atob,btoa,isAscii,isUtf8};
