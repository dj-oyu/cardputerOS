// crypto, for node (runtime.js) and the pages of the Web app (lib/web/page.js). fill: random bytes into a view.
globalThis.__webCrypto = (fill, digest) => {
    function getRandomValues(view) {
        if (!ArrayBuffer.isView(view) || view instanceof DataView ||
            view instanceof Float32Array || view instanceof Float64Array)
            throw new TypeError("Expected integer typed array");
        if (view.byteLength > 65536) throw new RangeError("Random request too large");
        fill(new Uint8Array(view.buffer,view.byteOffset,view.byteLength));
        return view;
    }
    function randomUUID() {
        const b = getRandomValues(new Uint8Array(16));
        b[6] = (b[6] & 15) | 64;
        b[8] = (b[8] & 63) | 128;
        const s = b.toHex();
        return [s.slice(0,8),s.slice(8,12),s.slice(12,16),s.slice(16,20),s.slice(20)].join("-");
    }
    return {getRandomValues, randomUUID, subtle:{digest}};
};
