// What scripts find of requests (fetch.js of node is under fetch()), cookies, location, history and storage.  state.c
// keeps all of it and decides who may have what: nothing here is a barrier against a page.
// page.js calls network() after fetch.js has run and window() when there are events; the numbers are those of state.c.
(tools => {
"use strict";
const {host, native, say, locked, loads} = tools;
const [, , COOKIE, SET_COOKIE, PUSH, STATE, TRAVEL, COUNT, HOW, RESTORE, ADDRESS, REFERRER, FRAGMENT, CAME_FROM,
       STORE_ALL, STORE_PUT, STORE_DROP, STORE_CLEAR, KEPT] = Array.from({length: 19}, (_, i) => 140 + i);
const GO = 103, SCROLLED = 107, ADD = 0, REPLACE = 1, RELOAD = 2;
const refuse = (message, name) => { throw new DOMException(message, name); };       // that of the page, once there is one

// ---- requests ----
const MODES = ["cors", "no-cors", "same-origin"], CREDENTIALS = ["omit", "same-origin", "include"];
const POLICIES = ["", "no-referrer", "no-referrer-when-downgrade", "same-origin", "origin", "strict-origin", "origin-when-cross-origin",
                  "strict-origin-when-cross-origin", "unsafe-url"];
const POLICY = {"no-referrer": "n", "same-origin": "s", origin: "o", "strict-origin": "o"};       // the others: as if none was given
const SAME_ORIGIN = 2, NO_REDIRECT = 4, MANUAL = 8, OMIT = 16, INCLUDE = 32, OPAQUE = 64, KEEP = 128;       // web.h
const CACHES = ["default", "no-store", "reload", "no-cache", "force-cache", "only-if-cached"];     // cache.h
const MAX_BODY = 1 << 20, MAX_BEACON = 64 << 10;
const bodiless = method => method === "GET" || method === "HEAD";
const simpleType = v => /^(application\/x-www-form-urlencoded|multipart\/form-data|text\/plain)$/i.test(v.split(";")[0].trim());
const simple = (k, v) => v.length <= 128 && (/^(accept|accept-language|content-language)$/.test(k) || (k === "content-type" && simpleType(v)));
const failure = why => { say(1, ["fetch:", why]); return new TypeError("Failed to fetch"); };
let settings;                            // of a Request

function network(base) {
    const Plain = globalThis.Request, ask = globalThis.fetch;
    const bodyOf = v => v instanceof Blob || v instanceof FormData || v instanceof URLSearchParams || v instanceof ArrayBuffer || typeof v === "string" ? v :
        ArrayBuffer.isView(v) ? new Uint8Array(v.buffer, v.byteOffset, v.byteLength) : String(v);
    class Request extends Plain {
        #set;
        static { settings = r => r.#set; }
        constructor(input, init) {
            init = {...init};
            const from = input instanceof Request ? input.#set : {};
            const pick = (k, list, other) => {
                const v = init[k] === undefined ? from[k] ?? other : String(init[k]);
                if (list && !list.includes(v)) throw new TypeError(`Not a valid ${k}: ${v}`);
                return v;
            };
            const set = {mode: pick("mode", MODES, "cors"), credentials: pick("credentials", CREDENTIALS, "same-origin"), referrerPolicy: pick("referrerPolicy", POLICIES, ""),
                         referrer: pick("referrer", null, "about:client"), cache: pick("cache", CACHES, "default"), integrity: pick("integrity", null, ""),
                         keepalive: !!(init.keepalive ?? from.keepalive), full: init.body != null || !!from.full || !!init.full};
            if (/^(connect|trace|track)$/i.test(init.method ?? "")) throw new TypeError("Not a method for pages");
            if (set.cache === "only-if-cached" && set.mode !== "same-origin") throw new TypeError("only-if-cached is for mode same-origin");
            if (init.body != null) init.body = bodyOf(init.body);
            super(input, init);
            this.#set = set;
            if (set.mode === "no-cors") {
                if (!/^(GET|HEAD|POST)$/.test(this.method)) throw new TypeError("Not a method for no-cors");
                for (const [k, v] of [...this.headers]) if (!simple(k, v)) this.headers.delete(k);
            }
        }
        get mode() { return this.#set.mode; }
        get credentials() { return this.#set.credentials; }
        get cache() { return this.#set.cache; }
        get referrer() { return this.#set.referrer; }
        get referrerPolicy() { return this.#set.referrerPolicy; }
        get integrity() { return this.#set.integrity; }
        get keepalive() { return this.#set.keepalive; }
        get destination() { return ""; }
        clone() { return new Request(super.clone(), this.#set); }
    }
    const fetch = async (input, init) => {
        const r = new Request(input, init);
        return ask(r, {own: settings(r)});
    };
    const put = (name, value) => Object.defineProperty(globalThis, name, {value, writable: true, configurable: true});
    put("Request", Request);
    put("fetch", fetch);
    const size = v => v == null ? 0 : typeof v === "string" ? new TextEncoder().encode(v).length : v.size ?? v.byteLength ??
        [...v].reduce((n, [k, x]) => n + size(k) + size(x) + 100, 0);
    /** navigator.sendBeacon: sent after the script, and nobody hears of the answer. */
    return function sendBeacon(url, data = null) {
        const u = new URL(url, base());
        if (!/^https?:$/.test(u.protocol)) throw new TypeError("Only http and https");
        if (size(data) > MAX_BEACON) return false;
        const set = {method: "POST", body: data, credentials: "include", keepalive: true};
        const type = new Request(u, set).headers.get("content-type");
        Object.assign(set, {mode: !type || simple("content-type", type) ? "no-cors" : "cors"});
        // Begun before this returns: the next thing a page does is often to leave.
        const bytes = data === null ? null : typeof data === "string" || data instanceof URLSearchParams ? new TextEncoder().encode(String(data)) :
            data instanceof ArrayBuffer ? new Uint8Array(data) : ArrayBuffer.isView(data) ? new Uint8Array(data.buffer, data.byteOffset, data.byteLength) : undefined;
        const r = new Request(u, set);
        (bytes === undefined ? fetch(r) : begin(r, settings(r), bytes)).catch(() => {});
        return true;
    };
}

function begin(request, own, body) {
    const {signal, method, headers, url, redirect} = request;
    const flags = (own.mode === "same-origin" ? SAME_ORIGIN : own.mode === "no-cors" ? OPAQUE : 0) |
        (redirect === "follow" ? 0 : redirect === "manual" ? MANUAL : NO_REDIRECT) |
        (own.credentials === "omit" ? OMIT : own.credentials === "include" ? INCLUDE : 0) |
        (own.keepalive && !(body?.length > MAX_BEACON) ? KEEP : 0);
    const policy = own.referrer === "" ? "n" : POLICY[own.referrerPolicy] ?? "";
    return loads.data(flags, CACHES.indexOf(own.cache), url, `${method} ${policy}\n` + [...headers].map(([k, v]) => `${k}: ${v}\r\n`).join(""), body, signal);
}

// What fetch.js calls.  Who may read the answer is up to fetch.c.
async function send(request, {own}, respond) {
    const {signal, method, url} = request;
    signal.throwIfAborted();
    const body = bodiless(method) || !own.full ? null : await request.bytes();
    if (body?.length > MAX_BODY) throw failure("the body is larger than 1 MB");
    signal.throwIfAborted();
    const [answer, got] = await begin(request, own, body);
    if (!answer || answer[0] === "!") throw failure(answer?.slice(1) ?? "no answer");
    const [status, at, type, ...lines] = answer.split("\n");
    const list = lines.slice(0, -1).map(l => { const i = l.indexOf(":"); return [l.slice(0, i), l.slice(i + 1).trim()]; });
    const make = () => {
        const r = respond(+status === 0 || method === "HEAD" || /^(204|205|304)$/.test(status) ? null : got,
                          {status, url: at, type, redirected: !!at && at !== url, headers: list});
        // The bytes are all here: a copy needs no tee.
        return Object.defineProperty(r, "clone", {value() {
            if (r.bodyUsed || locked(r)) throw new TypeError("Body already consumed");
            return make();
        }});
    };
    return make();
}

// ---- history.state as text: what structuredClone lets through ----
const VIEW = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Uint8Array.prototype), Symbol.toStringTag).get;
function pack(value) {
    const seen = new Map();
    const put = v => {
        switch (typeof v) {
        case "string": case "boolean": return v;
        case "number": return Number.isFinite(v) && !Object.is(v, -0) ? v : ["n", Object.is(v, -0) ? "-0" : String(v)];
        case "undefined": return ["u"];
        case "bigint": return ["b", String(v)];
        }
        if (v === null) return v;
        if (seen.has(v)) return ["r", seen.get(v)];
        seen.set(v, seen.size);
        if (v instanceof Date) return ["D", v.getTime()];
        if (v instanceof RegExp) return ["R", v.source, v.flags];
        if (v instanceof Map) return ["M", ...[...v].flatMap(([k, x]) => [put(k), put(x)])];
        if (v instanceof Set) return ["S", ...[...v].map(put)];
        if (v instanceof ArrayBuffer) return ["A", new Uint8Array(v).toBase64()];
        if (ArrayBuffer.isView(v)) return ["V", VIEW.call(v) ?? "DataView", put(v.buffer), v.byteOffset, v.length ?? v.byteLength];
        if (v instanceof Error) return ["E", v.name, v.message];
        if (v instanceof Blob) refuse("Files are not kept in history.state", "DataCloneError");
        const keys = Object.keys(v);
        if (Array.isArray(v)) return ["a", v.length, ...keys.flatMap(k => [k, put(v[k])])];
        return ["o", ...keys.flatMap(k => [k, put(v[k])])];
    };
    return JSON.stringify(put(value));
}
function unpack(text) {
    const all = [];
    const get = v => {
        if (!Array.isArray(v)) return v;
        const [kind, a, b, c, d] = v, rest = v.slice(1);
        switch (kind) {
        case "n": return Number(a);
        case "u": return undefined;
        case "b": return BigInt(a);
        case "r": return all[a];
        }
        const at = all.push(null) - 1;
        const keep = made => all[at] = made;
        const fill = (o, list) => {
            for (let i = 0; i < list.length; i += 2) Object.defineProperty(o, list[i], {value: get(list[i + 1]), writable: true, enumerable: true, configurable: true});
            return o;
        };
        switch (kind) {
        case "D": return keep(new Date(a ?? NaN));
        case "R": return keep(new RegExp(a, b));
        case "M": { const m = keep(new Map()); for (let i = 0; i < rest.length; i += 2) m.set(get(rest[i]), get(rest[i + 1])); return m; }
        case "S": { const s = keep(new Set()); for (const x of rest) s.add(get(x)); return s; }
        case "A": return keep(Uint8Array.fromBase64(a).buffer);
        case "V": { const buffer = get(b); return keep(new globalThis[a](buffer, c, d)); }
        case "E": { const e = keep(new Error(b)); e.name = a; return e; }
        case "a": return fill(keep(new Array(a)), rest.slice(1));
        default: return fill(keep({}), rest);
        }
    };
    return get(JSON.parse(text));
}

// ---- storage ----
// The map is this page's copy, for reading; every change goes to state.c, which has the limits.
const stores = new WeakMap();
// Text with half a surrogate pair would not survive as UTF-8: it travels as JSON behind \x01.
const pure = s => s[0] !== "\x01" && s.isWellFormed() ? s : "\x01" + JSON.stringify(s);
const back = s => s[0] === "\x01" ? JSON.parse(s.slice(1)) : s;
class Storage {
    constructor() { throw new TypeError("Illegal constructor"); }
    get [Symbol.toStringTag]() { return "Storage"; }
    get length() { return stores.get(this).all().size; }
    key(i) { return [...stores.get(this).all().keys()][i >>> 0] ?? null; }
    getItem(k) { return stores.get(this).all().get(String(k)) ?? null; }
    setItem(k, v) {
        if (arguments.length < 2) throw new TypeError("setItem needs a key and a value");
        stores.get(this).put(String(k), String(v));
    }
    removeItem(k) { stores.get(this).drop(String(k)); }
    clear() { stores.get(this).clear(); }
}
function storage(which) {
    let map = null;
    const all = () => {
        if (map) return map;
        map = new Map();
        const list = JSON.parse(host(STORE_ALL, which) || "[]").map(back);
        for (let i = 0; i + 1 < list.length; i += 2) map.set(list[i], list[i + 1]);
        return map;
    };
    const own = {
        all,
        put(k, v) {
            if (all().get(k) === v) return;
            if (host(STORE_PUT, which, 0, 0, pure(k), pure(v)) < 0) refuse("The storage of this site is full", "QuotaExceededError");
            map.set(k, v);
        },
        drop(k) { if (all().delete(k)) host(STORE_DROP, which, 0, 0, pure(k)); },
        clear() { all().clear(); host(STORE_CLEAR, which); },
    };
    const built = k => typeof k === "symbol" || k in Storage.prototype;
    const it = new Proxy(Object.create(Storage.prototype), {
        get: (o, k, self) => built(k) ? Reflect.get(o, k, self) : all().get(k),
        set(o, k, v) { if (typeof k === "symbol") o[k] = v; else own.put(k, String(v)); return true; },
        has: (o, k) => built(k) ? k in o : all().has(k),
        deleteProperty(o, k) { if (typeof k === "symbol") delete o[k]; else own.drop(k); return true; },
        ownKeys: o => [...all().keys(), ...Reflect.ownKeys(o)],
        getOwnPropertyDescriptor: (o, k) => built(k) ? Reflect.getOwnPropertyDescriptor(o, k) :
            all().has(k) ? {value: all().get(k), writable: true, enumerable: true, configurable: true} : undefined,
        defineProperty(o, k, d) { if (typeof k === "symbol") return Reflect.defineProperty(o, k, d); own.put(k, String(d.value)); return true; },
    });
    stores.set(it, own);
    return it;
}

// ---- location and history ----
/** emit(class, type, init): an event for the window.  base(): what addresses are relative to.  loaded(): the load event is over. */
function pages({emit, base, loaded}) {
    const {URL, structuredClone} = globalThis;           // a page may put others in their place
    const address = () => host(ADDRESS), page = url => url.split("#", 1)[0], scrolled = () => host(SCROLLED);
    let state = null;
    const kept = () => { const text = host(STATE); state = text === null ? null : unpack(text); };
    kept();
    const parse = (v, error) => { try { return new URL(String(v), base()).href; } catch { refuse(`Not an address: ${v}`, error); } };
    function open(url, how) {
        const now = address();
        if (/^javascript:/i.test(url)) return;
        if (!url.includes("#") || page(url) !== page(now)) {
            host(HOW, how);
            host(GO, 0, 0, 0, url);
        } else if (host(FRAGMENT, how === REPLACE || url === now ? 1 : 0, scrolled(), 0, url) === 0) {
            state = null;
            emit("PopStateEvent", "popstate", {state});
            if (url !== now) setTimeout(() => emit("HashChangeEvent", "hashchange", {oldURL: now, newURL: url}), 0);
        }
    }
    // A page that leads on before it is complete does not stay in the list.
    const go = v => open(parse(v, "SyntaxError"), loaded() ? ADD : REPLACE);
    const reload = () => { host(HOW, RELOAD); host(GO, 1, 0, 0, address()); };
    const location = {assign: go, replace: v => open(parse(v, "SyntaxError"), REPLACE), reload, toString: address};
    for (const k of ["href", "protocol", "host", "hostname", "port", "pathname", "search", "hash", "origin"])
        Object.defineProperty(location, k, {enumerable: true,
            get: () => k === "href" ? address() : new URL(address())[k],
            set(v) {
                if (k === "href") return go(v);
                if (k === "origin") return;
                const u = new URL(address()), old = u.hash;
                u[k] = v;
                if (k !== "hash" || u.hash !== old) go(u.href);
            }});
    function change(replace, data, url) {
        const copy = structuredClone(data), text = pack(copy);
        const to = url === undefined || url === null || url === "" ? address() : parse(url, "SecurityError");
        if (new TextEncoder().encode(text).length > 65536) refuse("The state is larger than 64 KB", "DataCloneError");
        if (host(PUSH, replace, scrolled(), 0, to, text) !== 0) refuse(`Not an address this page can have: ${to}`, "SecurityError");
        state = copy;
    }
    class History {
        get length() { return host(COUNT); }
        get state() { return state; }
        get scrollRestoration() { return host(RESTORE, -1) ? "manual" : "auto"; }
        set scrollRestoration(v) { if (v === "auto" || v === "manual") host(RESTORE, v === "manual" ? 1 : 0); }
        pushState(data, unused, url) {
            if (arguments.length < 2) throw new TypeError("pushState needs a state and a title");
            change(0, data, url);
        }
        replaceState(data, unused, url) {
            if (arguments.length < 2) throw new TypeError("replaceState needs a state and a title");
            change(1, data, url);
        }
        go(n = 0) { if (n |= 0) host(TRAVEL, n); else reload(); }
        back() { host(TRAVEL, -1); }
        forward() { host(TRAVEL, 1); }
    }
    return {
        location, go, History, history: new History(), Storage, localStorage: storage(0), sessionStorage: storage(1),
        /** A link of the page. */
        follow: href => open(href, ADD),
        /** The app went to another entry of this page. */
        travelled() {
            const old = host(CAME_FROM), now = address(), hash = url => url.slice(page(url).length);
            kept();
            emit("PopStateEvent", "popstate", {state});
            if (old && hash(old) !== hash(now)) emit("HashChangeEvent", "hashchange", {oldURL: old, newURL: now});
        },
    };
}
return {send, network, pages, address: () => host(ADDRESS), referrer: () => host(REFERRER), enabled: () => host(KEPT) > 0,
        cookies: () => host(COOKIE), cookie: v => { host(SET_COOKIE, 0, 0, 0, String(v)); }};
})
