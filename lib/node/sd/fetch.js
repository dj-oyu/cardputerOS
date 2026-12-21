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
    class Response {
        bodyUsed = false;
        #body;
        constructor(body, init = {}) {
            this.#body = body;
            this.status = init.status ?? 200;
            this.statusText = init.statusText ?? "";
            this.ok = this.status >= 200 && this.status < 300;
            this.headers = new Headers(init.headers);
            this.url = init.url ?? "";
            this.redirected = !!init.redirected;
        }
        async arrayBuffer() {
            if (this.bodyUsed) throw new TypeError("Body already consumed");
            this.bodyUsed = true;
            const result = await this.#body;
            this.#body = null;
            if (result?.failed) throw result.error;
            if (result instanceof ArrayBuffer) return result.slice(0);
            if (result instanceof Uint8Array) return result.slice().buffer;
            if (typeof result === "string") return (await import("node:net")).encode(result).buffer;
            const bytes = new Uint8Array(result?.length ?? 0);
            let at = 0;
            for (const chunk of result?.chunks ?? []) {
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
            let req, finish, done = false;
            const chunks = [];
            let length = 0;
            function complete(result) {
                if (done) return;
                done = true;
                signal.removeEventListener("abort", abort);
                if (finish) finish(result);
                else reject(result.error);
            }
            function fail(error) {
                if (done) return;
                chunks.length = 0;
                complete({failed:true, error});
                req?.destroy();
            }
            function abort() { fail(signal.reason); }
            try {
                req = web.request(url, {method, headers:Object.fromEntries(headers)}, msg => {
                    let settle;
                    const result = new Promise(ok => { settle = ok; });
                    const response = new Response(result, {url, redirected, status:msg.statusCode,
                        statusText:msg.statusMessage, headers:msg.headers});
                    msg.on("data", bytes => {
                        if (!done) { chunks.push(bytes); length += bytes.length; }
                    });
                    msg.on("end", () => complete({chunks, length}));
                    finish = settle;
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
            await response.arrayBuffer();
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
