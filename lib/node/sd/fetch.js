// Fetch resolves at headers. Body readers share the final framing check.
(() => {
    const now = globalThis.__nodeNow;
    delete globalThis.__nodeNow;
    class Headers {
        #map = new Map();
        constructor(init = {}) {
            for (const [k,v] of (init[Symbol.iterator] ? init : Object.entries(init))) this.append(k,v);
        }
        set(key, value) {
            if (!/^[!#$%&'*+.^_\x60|~0-9a-z-]+$/i.test(key) || /[\r\n\0]/.test(value))
                throw new TypeError("Invalid header");
            this.#map.set(String(key).toLowerCase(), String(value).trim());
        }
        append(key, value) { this.set(key, this.has(key) ? this.get(key) + ", " + value : value); }
        get(key) { return this.#map.get(String(key).toLowerCase()) ?? null; }
        has(key) { return this.get(key) !== null; }
        delete(key) { this.#map.delete(String(key).toLowerCase()); }
        entries() { return this.#map.entries(); }
        keys() { return this.#map.keys(); }
        values() { return this.#map.values(); }
        forEach(fn) { this.#map.forEach((v,k) => fn(v,k,this)); }
        [Symbol.iterator]() { return this.entries(); }
    }
    const namedError = name => Object.assign(new Error(name), {name});
    class AbortSignal {
        #listeners = new Set();
        #aborted = false;
        #deadline = Infinity;
        #timer;
        get aborted() {
            if (!this.#aborted && now() >= this.#deadline) this._abort(namedError("TimeoutError"));
            return this.#aborted;
        }
        addEventListener(type, fn) {
            if (type !== "abort" || this.#aborted) return;
            this.#listeners.add(fn);
            if (this.#deadline !== Infinity && !this.#timer)
                this.#timer = setTimeout(() => this._abort(namedError("TimeoutError")),
                                        Math.ceil(this.#deadline - now()));
        }
        removeEventListener(type, fn) {
            if (type === "abort") this.#listeners.delete(fn);
            if (!this.#listeners.size) { clearTimeout(this.#timer); this.#timer = undefined; }
        }
        throwIfAborted() { if (this.aborted) throw this.reason; }
        _abort(reason = namedError("AbortError")) {
            if (this.#aborted) return;
            this.reason = reason;
            this.#aborted = true;
            clearTimeout(this.#timer);
            for (const fn of this.#listeners) fn.call(this, {type:"abort", target:this});
            this.#listeners.clear();
        }
        static timeout(ms) {
            const signal = new AbortSignal();
            if (!Number.isInteger(ms) || ms < 0 || ms > 2147483647) throw new RangeError("Invalid timeout");
            signal.#deadline = now() + ms;
            return signal;
        }
    }
    class AbortController {
        signal = new AbortSignal();
        abort(reason) { this.signal._abort(reason); }
    }
    function parse(url) {
        const m = /^(https?):\/\/([^:/?#@\\\s]+(?::\d+)?)([/?][^#]*)?(?:#.*)?$/.exec(url);
        if (!m || /[\x00-\x20\\]/.test(url)) throw new TypeError("Invalid HTTP URL");
        return {origin:m[1] + "://" + m[2], path:m[3] || "/", secure:m[1] === "https"};
    }
    function resolve(url, loc) {
        const {origin, path} = parse(url);
        if (/^[a-z][a-z0-9+.-]*:/i.test(loc)) return loc;
        if (loc.startsWith("//")) return url.split(":")[0] + ":" + loc;
        const base = path.split("?")[0] || "/";
        if (loc.startsWith("?")) return origin + base + loc;
        if (loc.startsWith("#")) return origin + path + loc;
        const [target, suffix] = (loc.startsWith("/") ? loc : base.slice(0,base.lastIndexOf("/")+1) + loc)
            .split(/(?=[?#])(.+)/);
        const parts = [];
        for (const item of target.slice(1).split("/")) {
            if (item === "..") parts.pop();
            else if (item !== ".") parts.push(item);
        }
        return origin + "/" + parts.join("/") + (suffix || "");
    }
    class Request {
        constructor(input, init = {}) {
            const src = input instanceof Request ? input : {};
            this.url = (src.url ?? String(input)).split("#")[0];
            parse(this.url);
            this.method = String(init.method ?? src.method ?? "GET").toUpperCase();
            this.headers = new Headers(init.headers ?? src.headers);
            this.signal = init.signal ?? src.signal ?? new AbortSignal();
            this.redirect = init.redirect ?? src.redirect ?? "follow";
            if (!["follow","error","manual"].includes(this.redirect)) throw new TypeError("Invalid redirect");
            let body = init.body ?? src.body;
            if (body != null) {
                if (["GET","HEAD"].includes(this.method)) throw new TypeError("Unexpected body");
                if (typeof body === "string") {
                    if (!this.headers.has("content-type")) this.headers.set("content-type","text/plain;charset=UTF-8");
                } else if (body instanceof ArrayBuffer) body = new Uint8Array(body.slice(0));
                else if (body instanceof Uint8Array) body = body.slice();
                else throw new TypeError("Invalid body");
                this.body = body;
            }
            for (const k of ["host","content-length","transfer-encoding","connection"]) this.headers.delete(k);
        }
    }
    // One socket read can produce many tiny HTTP chunks. Keep a byte
    // watermark and a chunk limit, and resume only after draining the queue.
    class Body {
        #queue = [];
        #waiting = [];
        #bytes = 0;
        #end = false;
        #failed = false;
        #error;
        #msg;
        #cancel;
        #reader;
        used = false;
        constructor(msg, cancel) { this.#msg = msg; this.#cancel = cancel; }
        push(value) {
            if (this.#end || !value.length) return;
            if (this.#waiting.length) this.#waiting.shift().resolve({value, done:false});
            else {
                this.#queue.push(value);
                this.#bytes += value.length;
                if (this.#bytes >= 32768 || this.#queue.length >= 64) this.#msg?.pause();
            }
        }
        finish() {
            this.#end = true;
            this.#msg = this.#cancel = null;
            for (const w of this.#waiting.splice(0)) w.resolve({done:true});
        }
        fail(error) {
            this.#failed = true;
            this.#error = error;
            this.#queue.length = this.#bytes = 0;
            for (const w of this.#waiting.splice(0)) w.reject(error);
            this.finish();
        }
        get locked() { return !!this.#reader; }
        async #read() {
            this.used = true;
            if (this.#failed) throw this.#error;
            if (this.#queue.length) {
                const value = this.#queue.shift();
                this.#bytes -= value.length;
                if (!this.#queue.length) this.#msg?.resume();
                return {value, done:false};
            }
            if (this.#end) return {done:true};
            return new Promise((resolve,reject) => this.#waiting.push({resolve,reject}));
        }
        async cancel(reason = namedError("AbortError")) {
            if (this.locked) throw new TypeError("Body locked");
            this.used = true;
            this.#cancel?.(reason);
            this.fail(reason);
        }
        getReader() {
            if (this.locked) throw new TypeError("Body locked");
            const check = () => {
                if (this.#reader !== reader) throw new TypeError("Reader released");
            };
            const reader = {
                read: async () => { check(); return this.#read(); },
                releaseLock: () => {
                    check();
                    if (this.#waiting.length) throw new TypeError("Pending read");
                    this.#reader = null;
                },
                cancel: async reason => {
                    check();
                    this.#reader = null;
                    await this.cancel(reason);
                }
            };
            return this.#reader = reader;
        }
        async *[Symbol.asyncIterator]() {
            const reader = this.getReader();
            try {
                for (;;) {
                    const {done,value} = await reader.read();
                    if (done) return;
                    yield value;
                }
            } finally {
                reader.releaseLock();
                if (!this.#end || this.#queue.length) await this.cancel();
            }
        }
    }
    class Response {
        get bodyUsed() { return this.body.used; }
        constructor(body, init = {}) {
            this.body = body instanceof Body ? body : new Body();
            if (!(body instanceof Body)) {
                if (typeof body === "string") {
                    import("node:net").then(({encode}) => {
                        this.body.push(encode(body));
                        this.body.finish();
                    }).catch(e => this.body.fail(e));
                } else {
                    if (body != null) this.body.push(new Uint8Array(body).slice());
                    this.body.finish();
                }
            }
            this.status = init.status ?? 200;
            this.statusText = init.statusText ?? "";
            this.ok = this.status >= 200 && this.status < 300;
            this.headers = new Headers(init.headers);
            this.url = init.url ?? "";
            this.redirected = !!init.redirected;
        }
        async arrayBuffer() {
            if (this.bodyUsed || this.body.locked) throw new TypeError("Body already consumed");
            const chunks = [];
            let length = 0;
            for await (const chunk of this.body) { chunks.push(chunk); length += chunk.length; }
            const bytes = new Uint8Array(length);
            let at = 0;
            for (const chunk of chunks) {
                bytes.set(chunk, at);
                at += chunk.length;
            }
            return bytes.buffer;
        }
        async text() {
            const data = await this.arrayBuffer();
            return data.byteLength ? (await import("node:net")).decode(new Uint8Array(data)) : "";
        }
        async json() { return JSON.parse(await this.text()); }
    }
    async function exchange(request, redirected) {
        const {url, signal, method, headers, body} = request;
        signal.throwIfAborted();
        const web = parse(url).secure ? await import("node:https") : await import("node:http");
        signal.throwIfAborted();
        return new Promise((accept, reject) => {
            let req, stream, done = false;
            function complete() {
                if (done) return;
                done = true;
                signal.removeEventListener("abort", abort);
                stream.finish();
            }
            function fail(error) {
                if (done) return;
                done = true;
                signal.removeEventListener("abort", abort);
                if (stream) stream.fail(error);
                else reject(error);
                req?.destroy();
            }
            function abort() { fail(signal.reason); }
            try {
                req = web.request(url, {method, headers:Object.fromEntries(headers)}, msg => {
                    const result = new Body(msg, fail);
                    const response = new Response(result, {url, redirected, status:msg.statusCode,
                        statusText:msg.statusMessage, headers:msg.headers});
                    msg.on("data", bytes => result.push(bytes));
                    msg.on("end", complete);
                    stream = result;
                    accept(response);
                });
                req.on("error", fail);
                req.on("close", () => fail(new Error("Incomplete response")));
                signal.addEventListener("abort", abort);
                req.end(body);
            } catch (e) { fail(e); }
        });
    }
    async function fetch(input, init) {
        const request = new Request(input, init);
        for (let i = 0; ; ++i) {
            const response = await exchange(request, i !== 0);
            const loc = response.headers.get("location");
            if (!loc || ![301,302,303,307,308].includes(response.status) ||
                request.redirect === "manual") return response;
            // Finish the previous exchange before starting a new one.
            for await (const chunk of response.body) { /* discard */ }
            if (request.redirect === "error" || i >= 20) throw new TypeError("Redirect refused");
            const url = resolve(request.url, loc).split("#")[0];
            const prev = parse(request.url), next = parse(url);
            if (prev.secure && !next.secure) throw new TypeError("HTTPS downgrade");
            if (prev.origin !== next.origin) {
                for (const key of ["authorization","cookie","proxy-authorization"]) request.headers.delete(key);
            }
            if ((response.status === 303 && request.method !== "HEAD") ||
                ([301,302].includes(response.status) && request.method === "POST")) {
                request.method = "GET";
                request.body = undefined;
                request.headers.delete("content-type");
            }
            request.url = url;
        }
    }
    Object.assign(globalThis, {fetch, Headers, Request, Response, AbortController, AbortSignal});
})();
