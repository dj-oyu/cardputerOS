// Fetch resolves at headers. Body readers share the final framing check.
(() => {
    const now = globalThis.__nodeNow;
    delete globalThis.__nodeNow;
    const parseBytes = globalThis.__czJsonParseBytes;
    delete globalThis.__czJsonParseBytes;
    const immutable=new WeakSet();
    class Headers {
        #map = new Map();
        constructor(init = {}) {
            for (const [k,v] of (init[Symbol.iterator] ? init : Object.entries(init))) {
                if (String(k).toLowerCase()==="set-cookie" && Array.isArray(v)) {
                    for (const cookie of v) this.append(k,cookie);
                } else this.append(k,v);
            }
        }
        set(key, value) {
            if (immutable.has(this)) throw new TypeError("Immutable headers");
            if (!/^[!#$%&'*+.^_\x60|~0-9a-z-]+$/i.test(key) || /[\r\n\0]/.test(value))
                throw new TypeError("Invalid header");
            key = String(key).toLowerCase();
            value = String(value).trim();
            this.#map.set(key, key==="set-cookie" ? [value] : value);
        }
        append(key, value) {
            if (immutable.has(this)) throw new TypeError("Immutable headers");
            key = String(key).toLowerCase();
            if (key==="set-cookie" && this.#map.has(key)) {
                value = String(value);
                if (/[\r\n\0]/.test(value)) throw new TypeError("Invalid header");
                this.#map.get(key).push(value.trim());
            } else this.set(key, this.has(key) ? this.get(key) + ", " + value : value);
        }
        getSetCookie() { return this.#map.get("set-cookie")?.slice() ?? []; }
        get(key) {
            const value = this.#map.get(String(key).toLowerCase());
            return Array.isArray(value) ? value.join(", ") : value ?? null;
        }
        has(key) { return this.get(key) !== null; }
        delete(key) {
            if (immutable.has(this)) throw new TypeError("Immutable headers");
            this.#map.delete(String(key).toLowerCase());
        }
        *entries() {
            for (const [k,v] of this.#map) {
                if (k==="set-cookie") { for (const cookie of v) yield [k,cookie]; }
                else yield [k,v];
            }
        }
        *keys() { for (const [key] of this) yield key; }
        *values() { for (const [,value] of this) yield value; }
        forEach(fn,thisArg) { for (const [k,v] of this) fn.call(thisArg,v,k,this); }
        [Symbol.iterator]() { return this.entries(); }
    }
    const namedError = name => new DOMException(name === "TimeoutError" ?
        "The operation was aborted due to timeout" : "This operation was aborted", name);
    // Adapted from Node.js internal/abort_controller (any and abortSignal).
    // Only observed composites need reverse links or active deadline timers.
    // Keep the original abort order for composites first read after cancellation.
    let abortOrder = 0;
    class AbortSignal extends EventTarget {
        #onabort = null;
        get onabort() { return this.#onabort; }
        set onabort(fn) {
            this.removeEventListener("abort", this.#onabort);
            this.#onabort = typeof fn === "function" ? fn : null;
            this.addEventListener("abort", this.#onabort);
        }
        #order = 0;
        #reason;
        #sources;
        #dependents;
        #deadline = Infinity;
        #timer;
        #sync(checkTime = true) {
            if (this.#order) return;
            if (this.#sources) {
                let first;
                for (const source of this.#sources) {
                    if (checkTime) source.#sync();
                    if (this.#order) return;
                    if (source.#order && (!first || source.#order < first.#order)) first = source;
                }
                if (first) this.#mark(first.#reason,first.#order);
            } else if (this.#deadline !== Infinity && now() >= this.#deadline) {
                this._abort(namedError("TimeoutError"));
            }
        }
        get reason() { this.#sync(); return this.#reason; }
        get aborted() { this.#sync(); return !!this.#order; }
        #updateTimer() {
            if (this.#deadline === Infinity) return;
            if (this.#order || !(this._et.abort?.length || this.#dependents?.size)) {
                clearTimeout(this.#timer);
                this.#timer = undefined;
            } else if (!this.#timer) {
                this.#timer = setTimeout(() => this._abort(namedError("TimeoutError")),
                                         Math.ceil(this.#deadline - now()));
            }
        }
        #follow(active) {
            if (!this.#sources) return;
            for (const source of this.#sources) {
                if (active) (source.#dependents ??= new Set()).add(this);
                else source.#dependents?.delete(this);
                source.#updateTimer();
            }
        }
        addEventListener(type, fn, options) {
            const follow = type === "abort" && this.#sources && !this._et.abort?.length;
            // Arm a due timer instead of losing its event between a caller's
            // aborted check and listener registration.
            if (follow) this.#sync(false);
            super.addEventListener(type, fn, options);
            if (follow && this._et.abort?.length) this.#follow(true);
            this.#updateTimer();
        }
        removeEventListener(type, fn) {
            super.removeEventListener(type, fn);
            if (type === "abort" && !this._et.abort?.length) this.#follow(false);
            this.#updateTimer();
        }
        throwIfAborted() { if (this.aborted) throw this.reason; }
        #mark(reason,order) {
            this.#reason = reason;
            this.#order = order;
            this.#follow(false);
            this.#sources = undefined;
            this.#updateTimer();
        }
        _abort(reason = namedError("AbortError")) {
            if (this.#order) return;
            this.#mark(reason,++abortOrder);
            const pending = this.#dependents;
            this.#dependents = undefined;
            if (pending) for (const child of pending) child.#mark(reason,this.#order);
            this.dispatchEvent(new Event("abort"));
            if (pending) for (const child of pending) child.dispatchEvent(new Event("abort"));
        }
        static any(signals) {
            const sources = new Set();
            let first;
            for (const signal of signals) {
                if (!(signal instanceof AbortSignal) || !(#order in signal))
                    throw new TypeError("Expected AbortSignal");
                if (first) continue;
                if (signal.aborted) first = signal;
                else if (signal.#sources) {
                    for (const source of signal.#sources) sources.add(source);
                } else sources.add(signal);
            }
            if (first) return AbortSignal.abort(first.#reason);
            const combined = new AbortSignal();
            combined.#sources = sources;
            combined.#sync();
            return combined;
        }
        static abort(reason) {
            const signal = new AbortSignal();
            signal._abort(reason);
            return signal;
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
        return new URL(loc,url).href;
    }
    const blobBytes = new WeakMap();
    function partBytes(p, native) {
        if (blobBytes.has(p)) return blobBytes.get(p);
        if (p instanceof Uint8Array) return p;
        if (p instanceof ArrayBuffer) return new Uint8Array(p);
        if (ArrayBuffer.isView(p)) return new Uint8Array(p.buffer,p.byteOffset,p.byteLength);
        let text = String(p);
        if (native) text = text.replace(/\r\n?/g,"\n");
        return new TextEncoder().encode(text);
    }
    function concatParts(parts, native=false) {
        const views = [];
        let total = 0,storage;
        for (const p of parts) {
            const v = partBytes(p,native);
            if (!(v instanceof Uint8Array)) storage=v;
            views.push(v);
            total += v.length;
        }
        if (storage) return storage.combine(views,total);
        const out = new Uint8Array(total);
        let off = 0;
        for (const v of views) { out.set(v,off); off += v.length; }
        return out;
    }
    // Slices share immutable storage. Never expose it via a public view.
    function ownBlob(blob, bytes, type="") {
        type = String(type);
        Object.defineProperty(blob,"type",{value:/[^\x20-\x7e]/.test(type) ? "" : type.toLowerCase()});
        blobBytes.set(blob,bytes instanceof Uint8Array ?
            new Uint8Array(bytes.buffer,bytes.byteOffset,bytes.byteLength) : bytes);
        return blob;
    }
    class Blob {
        constructor(parts=[], options={}) {
            if (typeof parts==="string" || typeof parts?.[Symbol.iterator]!=="function")
                throw new TypeError("Expected a sequence of Blob parts");
            const endings = options?.endings ?? "transparent";
            if (endings!=="transparent" && endings!=="native") throw new TypeError("Invalid endings");
            ownBlob(this,concatParts(parts,endings==="native"),options?.type);
        }
        get size() { return blobBytes.get(this).length; }
        get [Symbol.toStringTag]() { return "Blob"; }
        async arrayBuffer() { return (await this.bytes()).buffer; }
        async bytes() {
            const data=blobBytes.get(this);
            return data instanceof Uint8Array ? data.slice() : new Response(this).bytes();
        }
        async text() {
            const data=blobBytes.get(this);
            return data instanceof Uint8Array ? new TextDecoder().decode(data) : new Response(this).text();
        }
        slice(start,end,contentType) {
            return ownBlob(Object.create(Blob.prototype),blobBytes.get(this).subarray(start,end),contentType);
        }
        stream() { return Body.fromBlob(blobBytes.get(this)).stream(); }
    }
    class File extends Blob {
        constructor(bits,name,options={}) {
            if (arguments.length<2) throw new TypeError("File requires a name");
            super(bits,options);
            const modified = options?.lastModified === undefined ? Date.now() : Number(options.lastModified);
            Object.defineProperties(this,{
                name:{value:String(name)},
                lastModified:{value:Number.isFinite(modified) ? modified : 0}
            });
        }
        get [Symbol.toStringTag]() { return "File"; }
    }
    const forms = new WeakMap();
    const usv = v => `${v}`.toWellFormed();
    function entry(name,value,filename,argc) {
        if (argc<2 || (filename!==undefined && !blobBytes.has(value)))
            throw new TypeError("Expected name and value, and a Blob for named files");
        name=usv(name);
        if (!blobBytes.has(value)) return [name,usv(value)];
        if (filename===undefined && value instanceof File) return [name,value];
        // A new filename does not change the immutable file contents.
        const file=new File([],filename===undefined ? "blob" : usv(filename),
            {type:value.type,lastModified:value.lastModified});
        blobBytes.set(file,blobBytes.get(value));
        return [name,file];
    }
    class FormData {
        constructor(init) {
            if (init!==undefined) throw new TypeError("Unexpected FormData argument");
            forms.set(this,[]);
        }
        get [Symbol.toStringTag]() { return "FormData"; }
        append(name,value,filename=undefined) {
            forms.get(this).push(entry(name,value,filename,arguments.length));
        }
        set(name,value,filename=undefined) {
            const pair=entry(name,value,filename,arguments.length);
            let replaced=false;
            const keep=[];
            for (const e of forms.get(this)) {
                if (e[0]!==pair[0]) keep.push(e);
                else if (!replaced) { keep.push(pair); replaced=true; }
            }
            if (!replaced) keep.push(pair);
            forms.set(this,keep);
        }
        get(name) {
            if (!arguments.length) throw new TypeError("Expected name");
            const n=usv(name);
            for (const e of forms.get(this)) if (e[0]===n) return e[1];
            return null;
        }
        getAll(name) {
            if (!arguments.length) throw new TypeError("Expected name");
            const n=usv(name), out=[];
            for (const e of forms.get(this)) if (e[0]===n) out.push(e[1]);
            return out;
        }
        has(name) { return this.get(...arguments)!==null; }
        delete(name) {
            if (!arguments.length) throw new TypeError("Expected name");
            const n=usv(name);
            forms.set(this,forms.get(this).filter(e=>e[0]!==n));
        }
        forEach(cb,thisArg) {
            if (typeof cb!=="function") throw new TypeError("Expected callback");
            for (const [k,v] of this) cb.call(thisArg,v,k,this);
        }
        *entries() {
            for (let i=0; i<forms.get(this).length; i++) yield forms.get(this)[i].slice();
        }
        *keys() { for (const e of this) yield e[0]; }
        *values() { for (const e of this) yield e[1]; }
    }
    Object.defineProperty(FormData.prototype,Symbol.iterator,
        {value:FormData.prototype.entries,writable:true,configurable:true});

    const multipart = new WeakMap();
    const lines = s => s.replace(/\r\n?|\n/g,"\r\n");
    const quoted = s => s.replace(/\r/g,"%0D").replace(/\n/g,"%0A").replace(/"/g,"%22");
    function serialize(form) {
        const boundary="----cardputer-"+crypto.randomUUID();
        const chunks=[];
        let length=0;
        function push(v) {
            const u=partBytes(v,false);
            if (u.length) chunks.push(u);
            length+=u.length;
        }
        for (const [name,v] of forms.get(form)) {
            let head="--"+boundary+"\r\nContent-Disposition: form-data; name=\""+quoted(lines(name))+"\"";
            if (blobBytes.has(v)) {
                head+="; filename=\""+quoted(v.name)+"\"\r\nContent-Type: "+(v.type || "application/octet-stream");
                push(head+"\r\n\r\n");
                push(v);
                push("\r\n");
            } else push(head+"\r\n\r\n"+lines(v)+"\r\n");
        }
        push("--"+boundary+"--\r\n");
        const body={type:"multipart/form-data; boundary="+boundary};
        multipart.set(body,{chunks,length});
        return body;
    }
    function* blocks(chunks) {
        for (const bytes of chunks)
            for (let at=0;at<bytes.length;at+=16384) yield bytes.slice(at,at+16384);
    }
    const lazyPart=value=>!(value instanceof Uint8Array);
    async function* fileBlocks(chunks) {
        for (const part of chunks) {
            if (lazyPart(part)) yield* part.blocks();
            else yield* blocks([part]);
        }
    }
    const payloads=new WeakMap();
    const disturbed=Symbol.for("nodejs.stream.disturbed");
    const streaming=body=>typeof body?.getReader==="function";
    // Undici cloneBody requests a cloned second branch. In the ponyfill
    // only byte streams do this. Isolate user-owned default stream chunks
    // before transferring them to a byte controller.
    function splitBody(stream) {
        if (stream._readableStreamController instanceof ReadableByteStreamController)
            return stream.tee();
        const reader=stream.getReader();
        return new ReadableStream({
            type:"bytes",
            async pull(controller) {
                const {done,value}=await reader.read();
                if (done) {
                    controller.close();
                    controller.byobRequest?.respond(0);
                } else if (!(value instanceof Uint8Array)) {
                    const error=new TypeError("Expected body bytes");
                    reader.cancel(error).catch(()=>{});
                    throw error;
                } else if (value.length) controller.enqueue(new Uint8Array(value));
            },
            cancel:reason=>reader.cancel(reason)
        }).tee();
    }
    // Adapted from Undici 8.14.1 extractBody (see undici.LICENSE).
    // Convert iterable chunks on demand. Web streams already supply bytes.
    function iterableBody(source) {
        const reader=ReadableStream.from(source).getReader();
        let cancelled=false;
        return new ReadableStream({
            async pull(controller) {
                try {
                    const {done,value}=await reader.read();
                    if (cancelled) return;
                    if (done) {
                        reader.releaseLock();
                        return controller.close();
                    }
                    controller.enqueue(value instanceof Uint8Array ? value : Buffer.from(value));
                } catch (error) {
                    if (!cancelled) {
                        reader.cancel(error).catch(()=>{});
                        reader.releaseLock();
                    }
                    throw error;
                }
            },
            cancel(reason) {
                cancelled=true;
                const stopped=reader.cancel(reason);
                reader.releaseLock();
                return stopped;
            }
        },{highWaterMark:0});
    }
    class Request {
        #view;
        #transferred=false;
        get duplex() { return "half"; }
        get bodyUsed() {
            return this.#transferred || !!this.#view?.bodyUsed || !!payloads.get(this)?.[disturbed];
        }
        #response() {
            if (this.#transferred) throw new TypeError("Body already consumed");
            const view=payloads.has(this) ? this.#view ??= new Response(payloads.get(this)) : new Response();
            view.headers=this.headers;
            return view;
        }
        get body() {
            const body=payloads.get(this);
            if (streaming(body)) return body;
            if (!payloads.has(this)) return this.#view?.body ?? null;
            return this.#response().body;
        }
        async formData() { return this.#response().formData(); }
        async bytes() { return this.#response().bytes(); }
        async text() { return this.#response().text(); }
        async json() { return this.#response().json(); }
        async arrayBuffer() { return this.#response().arrayBuffer(); }
        async blob() { return this.#response().blob(); }
        clone() {
            const body=payloads.get(this);
            if (this.bodyUsed || this.#view?.body.locked || body?.locked) throw new TypeError("Body already consumed");
            if (!streaming(body)) return new Request(this,{body});
            const [first,second]=splitBody(body);
            payloads.set(this,first);
            this.#view=undefined;
            return new Request(this,{body:second,duplex:"half"});
        }
        constructor(input, init = {}) {
            if (init.duplex!==undefined && init.duplex!=="half") throw new TypeError("Invalid duplex");
            const src = input instanceof Request ? input : {};
            this.url = new URL(src.url ?? input).href.split("#")[0];
            parse(this.url);
            this.method = String(init.method ?? src.method ?? "GET").toUpperCase();
            this.headers = new Headers(init.headers ?? src.headers);
            this.signal = init.signal ?? src.signal ?? new AbortSignal();
            this.redirect = init.redirect ?? src.redirect ?? "follow";
            if (!["follow","error","manual"].includes(this.redirect)) throw new TypeError("Invalid redirect");
            const transfer=init.body==null && input instanceof Request;
            if (transfer && (src.bodyUsed || src.#view?.body.locked))
                throw new TypeError("Body already consumed");
            let body = init.body ?? payloads.get(src);
            if (body != null) {
                if (["GET","HEAD"].includes(this.method)) throw new TypeError("Unexpected body");
                if (forms.has(body)) body=serialize(body);
                if (blobBytes.has(body) || multipart.has(body)) {
                    if (body.type && !this.headers.has("content-type")) this.headers.set("content-type",body.type);
                } else if (body instanceof URLSearchParams) {
                    body = String(body);
                    if (!this.headers.has("content-type"))
                        this.headers.set("content-type","application/x-www-form-urlencoded;charset=UTF-8");
                } else if (typeof body === "string") {
                    if (!this.headers.has("content-type")) this.headers.set("content-type","text/plain;charset=UTF-8");
                } else if (body instanceof ArrayBuffer) body = new Uint8Array(body.slice(0));
                else if (body instanceof Uint8Array) body = transfer ? body : new Uint8Array(body);
                else if (streaming(body) || typeof body[Symbol.asyncIterator]==="function") {
                    if (!transfer && init.duplex!=="half") throw new TypeError("Streaming bodies require duplex: half");
                    if (body.locked || body[disturbed] || body.readableDidRead || body.readableAborted)
                        throw new TypeError("Body already consumed");
                    if (!streaming(body)) body=iterableBody(body);
                    if (transfer) {
                        src.#view ??= new Response(body);
                        body=body.pipeThrough(new TransformStream());
                    }
                }
                else throw new TypeError("Invalid body");
                payloads.set(this,body);
                if (transfer) {
                    src.#transferred=true;
                    payloads.delete(src);
                    if (src.#view && !streaming(body)) src.#view.body.cancel();
                }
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
        #locked = false;
        #decoder;
        used = false;
        constructor(msg, cancel) { this.#msg = msg; this.#cancel = cancel; }
        stream() {
            return new ReadableStream({
                type:"bytes",
                pull:async controller=>{
                    if (this.locked) throw new TypeError("Body locked");
                    const value=await this.pull();
                    if (value===null) {
                        controller.close();
                        controller.byobRequest?.respond(0);
                    } else {
                        // Byte streams transfer ownership. Only a complete
                        // block may move; subviews can share a socket packet.
                        controller.enqueue(value.byteLength===value.buffer.byteLength ?
                            value : new Uint8Array(value));
                    }
                },
                cancel:reason=>this.cancel(reason)
            });
        }
        static fromBlob(bytes) { return Body.fromChunks([bytes]); }
        static fromChunks(chunks) {
            const body = new Body();
            body.#decoder = chunks.some(lazyPart) ? fileBlocks(chunks) : blocks(chunks);
            return body;
        }
        decoded(codings, signal) {
            const wire = this;
            const body = new Body(null, reason => wire.#stop(reason));
            // Pull through the same transforms as pipeline(). Do not inflate
            // ahead of a slow reader, even when all wire bytes have arrived.
            body.#decoder = (async function* () {
                const {decodeContent} = await import("node:zlib");
                signal.throwIfAborted();
                for await (const bytes of decodeContent(wire, codings)) {
                    signal.throwIfAborted();
                    yield bytes;
                }
                signal.throwIfAborted();
            })();
            return body;
        }
        push(value) {
            if (this.#end || !value.length) return;
            if (this.#waiting.length) this.#waiting.shift().resolve(value);
            else {
                this.#queue.push(value);
                this.#bytes += value.length;
                if (this.#bytes >= 32768 || this.#queue.length >= 64) this.#msg?.pause();
            }
        }
        finish() {
            this.#end = true;
            this.#msg = this.#cancel = null;
            for (const w of this.#waiting.splice(0)) w.resolve(null);
        }
        fail(error) {
            this.#failed = true;
            this.#error = error;
            this.#queue.length = this.#bytes = 0;
            for (const w of this.#waiting.splice(0)) w.reject(error);
            this.finish();
        }
        get locked() { return this.#locked; }
        #cancelled=false;
        get [Symbol.for("nodejs.stream.readable")]() { return !this.#end || !!this.#queue.length; }
        get [Symbol.for("nodejs.stream.disturbed")]() { return this.used; }
        get [Symbol.for("nodejs.stream.errored")]() { return this.#failed && !this.#cancelled; }
        // Private byte cursor. A byte view is ready, null is EOF, and
        // only a pending read needs a promise. Never publish the cursor.
        open() {
            if (this.locked) throw new TypeError("Body locked");
            this.#locked = true;
        }
        release() {
            this.#locked = false;
            if (!this.#end || this.#queue.length) return this.cancel();
        }
        pull() {
            this.used = true;
            if (this.#failed) throw this.#error;
            if (this.#decoder) return this.#decode();
            if (this.#queue.length) {
                const value = this.#queue.shift();
                this.#bytes -= value.length;
                if (!this.#queue.length) this.#msg?.resume();
                return value;
            }
            if (this.#end) return null;
            return new Promise((resolve,reject) => this.#waiting.push({resolve,reject}));
        }
        async #decode() {
            try {
                const result = await this.#decoder.next();
                if (this.#failed) throw this.#error;
                if (!result.done) return result.value;
                this.finish();
                return null;
            } catch (error) {
                if (!this.#failed) this.#stop(error);
                throw this.#error;
            }
        }
        #stop(reason) {
            this.used = true;
            this.#cancel?.(reason);
            this.fail(reason);
        }
        async cancel(reason = namedError("AbortError")) {
            if (this.locked) throw new TypeError("Body locked");
            if (!this.#failed) this.#cancelled=true;
            // Wake a blocked socket read before waiting for generator cleanup.
            this.#stop(reason);
            if (this.#decoder) await this.#decoder.return();
        }
        async *[Symbol.asyncIterator]() {
            this.open();
            try {
                for (;;) {
                    const value = await this.pull();
                    if (value===null) return;
                    yield value;
                }
            } finally {
                const closing=this.release();
                if (closing) await closing;
            }
        }
    }
    let decodeResponse;
    const internalResponse=Symbol();
    const jsonResponse=Symbol();
    const redirectCodes=new Set([301,302,303,307,308]);
    const noContent=status=>status===204 || status===205 || status===304;
    // Adapted from Undici 8.14.1 web/fetch/response (undici.LICENSE).
    class Response {
        #source;
        #stream;
        static {
            decodeResponse=(response,codings,signal)=>{
                response.#source=response.#source.decoded(codings,signal);
            };
        }
        static json(data,init={}) {
            const text=JSON.stringify(data);
            if (text===undefined) throw new TypeError("Value is not JSON serializable");
            return new Response(text,init,jsonResponse);
        }
        static error() {
            return new Response(null,{status:0,type:"error"},internalResponse);
        }
        static redirect(url,status=302) {
            const location=new URL(url).href;
            status=Number(status)&65535;
            if (!redirectCodes.has(status)) throw new RangeError("Invalid redirect status");
            return new Response(null,{status,headers:{location}},internalResponse);
        }
        clone() {
            if (this.bodyUsed || this.#stream?.locked) throw new TypeError("Body already consumed");
            let copy=null;
            if (this.body) {
                [this.#stream,copy]=splitBody(this.body);
                this.#source=undefined;
            }
            return new Response(copy,this,internalResponse);
        }
        get body() { return this.#stream ??= this.#source?.stream() ?? null; }
        get bodyUsed() { return !!(this.#stream?.[Symbol.for("nodejs.stream.disturbed")] || this.#source?.used); }
        constructor(body, init = {}, token) {
            init ??= {};
            const internal=token===internalResponse;
            const status=init.status===undefined ? 200 : Number(init.status)&65535;
            if (!internal && (status<200 || status>599)) throw new RangeError("Invalid response status");
            const reason=init.statusText===undefined ? "" : String(init.statusText);
            if (!internal && /[^\t\x20-\x7e\x80-\xff]/.test(reason)) throw new TypeError("Invalid statusText");
            if (body!=null && noContent(status)) throw new TypeError("Status forbids response body");
            this.status=status;
            this.statusText=reason;
            this.ok=status>=200 && status<300;
            this.headers=new Headers(init.headers);
            this.type=internal ? init.type ?? "default" : "default";
            this.url=internal ? init.url ?? "" : "";
            this.redirected=internal && !!init.redirected;
            if (internal && (!(init instanceof Response) || immutable.has(init.headers))) immutable.add(this.headers);
            if (body==null) return;
            if (forms.has(body)) body=serialize(body);
            const packed=multipart.get(body);
            let type=(packed || blobBytes.has(body)) ? body.type : "";
            if (body instanceof URLSearchParams) {
                type="application/x-www-form-urlencoded;charset=UTF-8";
                body=String(body);
            } else if (typeof body==="string") type=token===jsonResponse ? "application/json" : "text/plain;charset=UTF-8";
            if (!(body instanceof Body) && typeof body?.getReader==="function") {
                if (body.locked || body[Symbol.for("nodejs.stream.disturbed")]) throw new TypeError("Body already consumed");
                this.#stream=body;
            } else this.#source = packed ? Body.fromChunks(packed.chunks) : blobBytes.has(body) ?
                Body.fromBlob(blobBytes.get(body)) : body instanceof Body ? body : new Body();
            if (!this.#stream && !packed && !blobBytes.has(body) && !(body instanceof Body)) {
                if (typeof body === "string") this.#source.push(partBytes(body,false));
                else if (body != null) this.#source.push(new Uint8Array(
                    body instanceof ArrayBuffer ? body.slice(0) : body));
                this.#source.finish();
            }
            if (type && !this.headers.has("content-type")) this.headers.set("content-type",type);
        }
        async #consumeBody(padding = 0) {
            const body=this.#stream ?? this.#source;
            if (!body) return new Uint8Array(padding);
            if (this.bodyUsed || body.locked) throw new TypeError("Body already consumed");
            const chunks = [];
            let length = 0;
            if (this.#stream) {
                // Web streams retain their own locks, tee and cancellation.
                for await (const chunk of body) {
                    if (!(chunk instanceof Uint8Array)) throw new TypeError("Expected byte stream");
                    chunks.push(chunk); length += chunk.length;
                }
            } else {
                body.open();
                try {
                    for (;;) {
                        let chunk=body.pull();
                        if (chunk instanceof Promise) chunk=await chunk;
                        if (chunk===null) break;
                        chunks.push(chunk); length += chunk.length;
                    }
                } finally {
                    const closing=body.release();
                    if (closing) await closing;
                }
            }
            // A complete, single-use buffer can move to the caller. A view
            // could expose HTTP headers or unrelated bytes through .buffer.
            if (!padding && chunks.length === 1 && chunks[0].byteOffset === 0 &&
                chunks[0].buffer.byteLength === length) return chunks[0];
            const bytes = new Uint8Array(length + padding);
            let at = 0;
            for (const chunk of chunks) {
                bytes.set(chunk, at);
                at += chunk.length;
            }
            return bytes;
        }
        async bytes() { return this.#consumeBody(); }
        async formData() {
            const type=this.headers.get("content-type") || "";
            const bytes=await this.#consumeBody();
            const {parseForm}=await import("./form-parser.js");
            return parseForm(bytes,type);
        }
        async blob() {
            return ownBlob(Object.create(Blob.prototype),await this.#consumeBody(),this.headers.get("content-type") || "");
        }
        async arrayBuffer() { return (await this.#consumeBody()).buffer; }
        async text() {
            return new TextDecoder().decode(await this.#consumeBody());
        }
        async json() {
            const bytes = await this.#consumeBody(1);
            const value = parseBytes(bytes);
            if (value !== undefined) return value;
            return JSON.parse(new TextDecoder().decode(bytes.subarray(0, -1)));
        }
    }
    async function exchange(request, redirected) {
        const {url, signal, method, headers} = request;
        const body=payloads.get(request);
        const data=blobBytes.get(body),packed=multipart.get(body);
        const fileParts=packed?.chunks.some(lazyPart) ? packed.chunks : data && lazyPart(data) ? [data] : null;
        let reader=fileParts ? Body.fromChunks(fileParts).stream().getReader() :
            streaming(body) ? body.getReader() : null;
        let web;
        function release(cancel,reason) {
            if (!reader) return;
            const current=reader;
            reader=null;
            if (cancel) current.cancel(reason).catch(()=>{});
            current.releaseLock();
        }
        try {
            signal.throwIfAborted();
            web = parse(url).secure ? await import("node:https") : await import("node:http");
            signal.throwIfAborted();
        } catch (error) {
            release(true,error);
            throw error;
        }
        return new Promise((accept, reject) => {
            let req, stream, wake, done = false;
            function stopUpload(reason) {
                if (!reader) return;
                release(true,reason);
                wake?.();
                req?.destroy();
            }
            function complete() {
                if (done) return;
                done = true;
                signal.removeEventListener("abort", abort);
                stopUpload(new Error("Response completed before upload"));
                stream.finish();
            }
            function fail(error) {
                if (done) return;
                done = true;
                signal.removeEventListener("abort", abort);
                stopUpload(error);
                if (stream) stream.fail(error);
                else reject(error);
                req?.destroy();
            }
            function abort() { fail(signal.reason); }
            async function upload() {
                // HTTP owns chunk framing. The socket holds borrowed views
                // until its queue drains, so never pull a reusable block
                // from the producer while a previous write still owns it.
                req.flushHeaders();
                const barrier=new Uint8Array(0);
                let empty=0;
                while (!done) {
                    const part=await reader.read();
                    if (done) return;
                    if (part.done) {
                        release(false);
                        req.end();
                        return;
                    }
                    const bytes=part.value;
                    if (!(bytes instanceof Uint8Array)) throw new TypeError("Expected upload bytes");
                    if (!bytes.length) {
                        if (++empty===64) {
                            empty=0;
                            await new Promise(resolve=>setImmediate(resolve));
                        }
                        continue;
                    }
                    empty=0;
                    for (let at=0;at<bytes.length && !done;at+=16384) {
                        const ready=req.write(bytes.subarray(at,at+16384));
                        await new Promise(resolve=>{
                            wake=resolve;
                            if (ready) req.socket.write(barrier,resolve);
                            else req.once("drain",resolve);
                        });
                        wake=undefined;
                    }
                }
            }
            try {
                const outgoing = Object.fromEntries(headers);
                outgoing["accept-encoding"] ??= headers.has("range") ? "identity" : "gzip, deflate";
                req = web.request(url, {method, headers:outgoing}, msg => {
                    const result = new Body(msg, fail);
                    const empty=method==="HEAD" || noContent(msg.statusCode);
                    const response = new Response(empty ? null : result, {url, redirected, status:msg.statusCode,
                        statusText:msg.statusMessage, headers:msg.headers,type:"basic"},internalResponse);
                    msg.on("data", bytes => { if (!empty) result.push(bytes); });
                    msg.on("end", complete);
                    stream = result;
                    accept(response);
                });
                req.on("error", fail);
                req.on("close", () => fail(new Error("Incomplete response")));
                signal.addEventListener("abort", abort, {once:true,[Symbol.for("nodejs.resistStopPropagation")]:true});
                if (reader) {
                    if (fileParts) req.setHeader("Content-Length",packed ? packed.length : data.length);
                    upload().catch(fail);
                    return;
                }
                if (!data && !packed) req.end(body);
                else {
                    // Socket queues are mutable. Give each write an isolated
                    // block and wait for drain before copying the next one.
                    req.setHeader("Content-Length",packed ? packed.length : data.length);
                    const parts=blocks(packed ? packed.chunks : [data]);
                    function send() {
                        if (done || req.destroyed) return;
                        try {
                            for (;;) {
                                const part=parts.next();
                                if (part.done) { req.end(); return; }
                                if (!req.write(part.value)) {
                                    req.once("drain",send);
                                    return;
                                }
                            }
                        } catch (e) { fail(e); }
                    }
                    send();
                }
            } catch (e) { fail(e); }
        });
    }
    async function fetch(input, init) {
        const request = new Request(input, init);
        for (let i = 0; ; ++i) {
            const response = await exchange(request, i !== 0);
            const loc = response.headers.get("location");
            if (!loc || !redirectCodes.has(response.status) ||
                request.redirect === "manual") {
                const encoding = response.headers.get("content-encoding");
                if (encoding && request.method !== "HEAD" && !noContent(response.status)) {
                    const codings = encoding.toLowerCase().split(",", 6).map(s => s.trim());
                    if (codings.length > 5) {
                        await response.body.cancel();
                        throw new TypeError("Too many content encodings");
                    }
                    if (codings.every(s => ["gzip","x-gzip","deflate"].includes(s)))
                        decodeResponse(response,codings.reverse(),request.signal);
                }
                return response;
            }
            // Finish the previous exchange before starting a new one.
            if (response.body) for await (const chunk of response.body) { /* discard */ }
            if (request.redirect === "error" || i >= 20) throw new TypeError("Redirect refused");
            if (response.status!==303 && streaming(payloads.get(request)))
                throw new TypeError("Cannot replay a streaming request body");
            const url = resolve(request.url, loc).split("#")[0];
            const prev = parse(request.url), next = parse(url);
            if (prev.secure && !next.secure) throw new TypeError("HTTPS downgrade");
            if (prev.origin !== next.origin) {
                for (const key of ["authorization","cookie","proxy-authorization"]) request.headers.delete(key);
            }
            if ((response.status === 303 && request.method !== "HEAD") ||
                ([301,302].includes(response.status) && request.method === "POST")) {
                request.method = "GET";
                payloads.delete(request);
                request.headers.delete("content-type");
            }
            request.url = url;
        }
    }
    globalThis.__czCollectBytes = concatParts;
    globalThis.__czFileBlob = (parts,type)=>ownBlob(Object.create(Blob.prototype),parts,type);
    Object.assign(globalThis, {fetch, Headers, Request, Response, AbortController, AbortSignal, Blob, File, FormData});
})();
