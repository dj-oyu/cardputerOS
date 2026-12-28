// What a page's scripts find: window, document, events and timers.  Every script of a page and
// this file share one engine without files, sockets or any other part of the system; `host` is the
// only way out, and lib/web/js.c and blood/dom.blood check whatever comes through it.
// Answers step(kind, value, x, y), which js.c's loop calls: a string is a script to run, a number
// the milliseconds until the next timer (-1: none).
((host, native, codecs, crypto, events, network, canvas, webgl) => {
"use strict";
const [INFO, NEAR, GET, SET, UNSET, NAMES, TEXT, PUT_TEXT, NEW, INSERT, REMOVE, QUERY, MATCHES, CLOSEST, HTML, PARSE,
       CLONE, BY_ID, RECT, STYLE, MARK, AT, INSIDE, RESOLVE] = Array.from({length: 24}, (_, i) => i);
const LOG = 100, NOW = 101, LOAD = 102, GO = 103, ADDRESS = 104, SAY = 105, SCROLL = 106, SCROLLED = 107, FROM = 109, DATA = 110, BLANK = 111;
const NAME = 200, BASE = 201, MAP = 202, RUN = 203, LOST = 204;       // lib/oxide/page.rs
const ROOT = 0, WIDTH = host(108, 0), HEIGHT = host(108, 1);
const id = Symbol("node"), listeners = Symbol("listeners"), handlers = Symbol("handlers");
const now = () => host(NOW);
let lookAt = 0;                            // when to look what an error has done to the page
const say = (level, args) => { if (!level) lookAt ||= now() + 500; host(LOG, level, 0, 0, args.map(v => show(v) + place(v)).join(" ")); };
// Where an error comes from, for the log.
function place(e) {
    const at = e instanceof Error && /((?:https?|file):[^\s)]*:\d+)/.exec(e.stack);
    return at ? " at " + at[1].replace(/^.*\//, "") : "";
}
function show(v) {
    if (typeof v === "string") return v;
    if (v instanceof Error) return `${v.name}: ${v.message}`;
    if (v instanceof Node) return `[${v.nodeName}]`;
    if (typeof v === "object" && v) try { return JSON.stringify(v) ?? String(v); } catch { return Object.prototype.toString.call(v); }
    return String(v);
}
globalThis.console = {};
["error", "warn", "info", "log", "debug"].forEach((name, i) => { console[name] = (...a) => say(i, a); });
console.trace = console.debug;
console.assert = (ok, ...a) => { if (!ok) say(0, ["Assertion failed:", ...a]); };
for (const name of ["group", "groupEnd", "groupCollapsed", "time", "timeEnd", "table", "dir", "count"]) console[name] = () => {};

// ---- what node has too (lib/node/sd): text codecs, crypto, AbortSignal, structuredClone ----
globalThis.performance = {now: () => host(NOW)};
codecs(); crypto(); events();
{
    const encode = s => new Uint8Array(native(0, s));
    // As much of the text as fits into max bytes, whole characters only.
    const writeText = (into, text, at, max) => {
        let read = 0, written = 0;
        for (const c of text) {
            const u = c.codePointAt(0), n = u < 0x80 ? 1 : u < 0x800 ? 2 : u < 0x10000 ? 3 : 4;
            if (written + n > max) break;
            written += n;
            read += c.length;
        }
        into.set(encode(text.slice(0, read)), at);
        return {read, written};
    };
    const {bytes, TextEncoder, TextDecoder} = __textCodecs({encode, writeText, decode: b => native(1, b), validText: b => native(2, b)});
    Object.assign(globalThis, {TextEncoder, TextDecoder});
    globalThis.crypto = __webCrypto(b => native(3, b), async (algorithm, data) => {
        const bits = /^sha-(256|384|512)$/i.exec(algorithm?.name ?? algorithm);
        if (!bits) refuse("Unsupported hash", "NotSupportedError");
        return native(4, bytes(data), +bits[1]);
    });
    // fetch() with Headers, Request, Response, Blob, File and FormData. GET and HEAD, and one at a time: the
    // scripts wait for the answer. Who may read it is up to fetch.c.
    const base = () => document.baseURI;
    const failure = why => { say(1, ["fetch:", why]); return new TypeError("Failed to fetch"); };
    globalThis.__webTransport = {base, async send(request, init, respond) {
        const mode = init?.mode ?? "cors", {signal, method, headers, url} = request;
        signal.throwIfAborted();
        if (method !== "GET" && method !== "HEAD") throw failure(method + " is not supported");
        if (mode !== "cors" && mode !== "same-origin") throw failure(`mode ${mode} is not supported`);
        await new Promise((done, stop) => {
            const timer = setTimeout(done, 0);
            signal.addEventListener("abort", () => { clearTimeout(timer); stop(signal.reason); }, {once: true});
        });
        const flags = (method === "HEAD" ? 1 : 0) | (mode === "same-origin" ? 2 : 0) | (request.redirect === "follow" ? 0 : 4);
        const answer = host(DATA, flags, 0, 0, url, [...headers].map(([k, v]) => `${k}: ${v}\r\n`).join(""));
        if (!answer || answer[0] === "!") throw failure(answer?.slice(1) ?? "no answer");
        const body = new Uint8Array(native(5));
        signal.throwIfAborted();
        const [status, at, type, ...lines] = answer.split("\n");
        const list = lines.slice(0, -1).map(l => { const i = l.indexOf(":"); return [l.slice(0, i), l.slice(i + 1).trim()]; });
        const make = () => {
            const r = respond(method === "HEAD" || /^(204|205|304)$/.test(status) ? null : body,
                              {status, url: at, type, redirected: at !== url, headers: list});
            // There are no streams: the body comes as a whole.
            return Object.defineProperties(r, {body: {value: null}, clone: {value() {
                if (r.bodyUsed) throw new TypeError("Body already consumed");
                return make();
            }}});
        };
        return make();
    }};
    network();
    delete globalThis.__czCollectBytes;
    delete globalThis.__czFileBlob;
    delete globalThis.__textCodecs;
    delete globalThis.__webCrypto;
}
const nodes = {Event: globalThis.Event, EventTarget: globalThis.EventTarget};      // AbortSignal is made of these

class DOMException extends Error {
    constructor(message = "", name = "Error") { super(message); this.name = name; }
}
const refuse = (message, name) => { throw new DOMException(message, name); };

// ---- events ----
class Event {
    constructor(type, init = {}) {
        this.type = String(type);
        this.bubbles = !!init?.bubbles;
        this.cancelable = !!init?.cancelable;
        this.composed = !!init?.composed;
        this.defaultPrevented = this.isTrusted = false;
        this.target = this.currentTarget = null;
        this.eventPhase = 0;
        this.timeStamp = now();
        Object.defineProperty(this, "_", {value: {stop: false, now: false, path: []}});
    }
    preventDefault() { if (this.cancelable) this.defaultPrevented = true; }
    stopPropagation() { this._.stop = true; }
    stopImmediatePropagation() { this._.stop = this._.now = true; }
    composedPath() { return this._.path.slice(); }
    get returnValue() { return !this.defaultPrevented; }
    set returnValue(v) { if (!v) this.preventDefault(); }
}
class CustomEvent extends Event {
    constructor(type, init) { super(type, init); this.detail = init?.detail ?? null; }
}
class UIEvent extends Event {
    constructor(type, init) { super(type, init); this.view = globalThis; this.detail = init?.detail ?? 0; }
}
class MouseEvent extends UIEvent {
    constructor(type, init = {}) {
        super(type, init);
        for (const k of ["clientX", "clientY", "button", "buttons"]) this[k] = init[k] ?? 0;
        for (const k of ["ctrlKey", "shiftKey", "altKey", "metaKey"]) this[k] = !!init[k];
        this.pageX = this.clientX + scrollX;
        this.pageY = this.clientY + scrollY;
        this.relatedTarget = null;
    }
}
class PointerEvent extends MouseEvent {
    constructor(type, init) { super(type, init); this.pointerId = 1; this.pointerType = "mouse"; this.isPrimary = true; }
}
// The events that scripts make themselves, or look for by name.
const events2 = {};
for (const [name, C, more] of [
    ["KeyboardEvent", UIEvent, {key: "", code: "", location: 0, repeat: false, ctrlKey: false, shiftKey: false, altKey: false, metaKey: false}],
    ["FocusEvent", UIEvent, {relatedTarget: null}], ["InputEvent", UIEvent, {data: null, inputType: "", isComposing: false}],
    ["WheelEvent", MouseEvent, {deltaX: 0, deltaY: 0, deltaZ: 0, deltaMode: 0}], ["TouchEvent", UIEvent, {touches: [], changedTouches: []}],
    ["ErrorEvent", Event, {message: "", filename: "", lineno: 0, colno: 0, error: null}],
    ["PromiseRejectionEvent", Event, {promise: null, reason: undefined}], ["ProgressEvent", Event, {lengthComputable: false, loaded: 0, total: 0}],
    ["MessageEvent", Event, {data: null, origin: "", lastEventId: "", source: null, ports: []}],
    ["PopStateEvent", Event, {state: null}], ["HashChangeEvent", Event, {oldURL: "", newURL: ""}],
    ["TransitionEvent", Event, {propertyName: "", elapsedTime: 0}], ["AnimationEvent", Event, {animationName: "", elapsedTime: 0}]])
    events2[name] = class extends C {
        static { Object.defineProperty(this, "name", {value: name}); }
        constructor(type, init) { super(type, init); for (const k in more) this[k] = init?.[k] ?? more[k]; }
    };

const CLICKS = new Set(["click", "mousedown", "mouseup", "pointerdown", "pointerup"]);
function mark(target) {
    if (!(target instanceof Element)) return;
    let on = false;
    for (const type of CLICKS) on ||= !!target[listeners]?.get(type)?.length || typeof target[handlers]?.get(type) === "function";
    host(MARK, target[id], on ? 1 : 0);
}
const captures = o => typeof o === "object" ? !!o?.capture : !!o;
class EventTarget {
    addEventListener(type, fn, options) {
        if (fn === null || fn === undefined) return;
        if (options?.signal?.aborted) return;
        type = String(type);
        if (!this[listeners]) Object.defineProperty(this, listeners, {value: new Map()});
        const all = this[listeners], capture = captures(options);
        const list = all.get(type) ?? [];
        if (list.some(l => l.fn === fn && l.capture === capture)) return;
        all.set(type, [...list, {fn, capture, once: !!options?.once, gone: false}]);
        if (CLICKS.has(type)) mark(this);
        options?.signal?.addEventListener("abort", () => this.removeEventListener(type, fn, capture), {once: true});
    }
    removeEventListener(type, fn, options) {
        const list = this[listeners]?.get(type = String(type)), capture = captures(options);
        if (!list) return;
        this[listeners].set(type, list.filter(l => l.fn !== fn || l.capture !== capture || !(l.gone = true)));
        if (CLICKS.has(type)) mark(this);
    }
    dispatchEvent(event) {
        if (!(event instanceof Event)) throw new TypeError("not an Event");
        const path = [this];
        if (this instanceof Node) {
            for (let n = this.parentNode; n; n = n.parentNode) path.push(n);
            if (path[path.length - 1] === document && event.type !== "load") path.push(globalThis);
        }
        event.target = this;
        event._.path = path;
        event._.stop = event._.now = false;
        for (let i = path.length - 1; i > 0 && !event._.stop; i--) fire(path[i], event, 1);
        if (!event._.stop) fire(this, event, 2);
        if (event.bubbles) for (let i = 1; i < path.length && !event._.stop; i++) fire(path[i], event, 3);
        event.currentTarget = null;
        event.eventPhase = 0;
        return !event.defaultPrevented;
    }
}
// So that a signal and its event are what `instanceof` takes them for.
Object.setPrototypeOf(nodes.Event.prototype, Event.prototype);
Object.setPrototypeOf(nodes.EventTarget.prototype, EventTarget.prototype);
function guarded(fn, self, args) {
    try { return fn.apply(self, args); } catch (e) { failed(e); }
}
function fire(target, event, phase) {
    event.currentTarget = target;
    event.eventPhase = phase;
    if (phase !== 1) {
        const fn = handler(target, event.type);
        if (fn && guarded(fn, target, [event]) === false) event.preventDefault();
    }
    for (const l of target[listeners]?.get(event.type) ?? []) {
        if (event._.now) return;
        if (l.gone || (phase === 1 && !l.capture) || (phase === 3 && l.capture)) continue;
        if (l.once) target.removeEventListener(event.type, l.fn, l.capture);
        if (typeof l.fn === "function") guarded(l.fn, target, [event]);
        else if (typeof l.fn.handleEvent === "function") guarded(l.fn.handleEvent, l.fn, [event]);
    }
}
// What the body's attributes say for the window.
const BODY = new Set(["load", "error", "scroll", "resize", "message", "focus", "blur", "unhandledrejection"]);
// onclick and its like: a property, or an attribute with the source.
function handler(target, type) {
    const set = target[handlers]?.get(type);
    if (set !== undefined) return set;
    if (target === globalThis && !BODY.has(type)) return null;
    const at = target === globalThis ? document.body : target;
    if (!(at instanceof Element) || (target !== globalThis && type === "load" && at === document.body)) return null;
    const source = host(GET, at[id], 0, 0, "on" + type);
    if (source === null) return null;
    let made = at[handlers]?.get("attribute " + type);
    if (made?.source !== source) {
        let fn = null;
        try { fn = Function("event", source); } catch (e) { failed(e); }
        keep(at).set("attribute " + type, made = {source, fn});
    }
    return made.fn;
}
function keep(target) {
    if (!target[handlers]) Object.defineProperty(target, handlers, {value: new Map()});
    return target[handlers];
}
function handlerProperties(proto, types = ["click", "mousedown", "mouseup", "pointerdown", "pointerup", "load", "error", "submit", "change", "input",
                        "keydown", "keyup", "focus", "blur", "scroll", "resize", "message", "toggle", "unhandledrejection"]) {
    for (const type of types)
        Object.defineProperty(proto, "on" + type, {
            configurable: true, enumerable: true,
            get() { return handler(this, type); },
            set(fn) { keep(this).set(type, typeof fn === "function" ? fn : null); if (CLICKS.has(type)) mark(this); },
        });
}
let failing = false;
function failed(e) {
    const text = show(e);
    const set = globalThis[handlers]?.get("error");
    let handled = false;
    if (!failing) {                                                  // not for what these throw themselves
        failing = true;
        if (set) globalThis[handlers].delete("error");               // onerror has arguments of its own
        try {
            handled = typeof set === "function" && set.call(globalThis, text, "", 0, 0, e) === true;
            const event = Object.assign(new Event("error", {cancelable: true}), {message: text, error: e, filename: "", lineno: 0, colno: 0});
            handled = !globalThis.dispatchEvent(event) || handled;
        } catch {}
        if (set && !globalThis[handlers].has("error")) globalThis[handlers].set("error", set);
        failing = false;
    }
    if (!handled) say(0, ["Uncaught", e instanceof Error ? e : text]);
}

// ---- nodes ----
const known = new Map();
function wrap(n) {
    if (n === null || n < 0) return null;
    let node = known.get(n);
    if (!node) {
        const [type, name] = host(INFO, n).split(" ");
        const C = {1: name in tags ? tags[name] : HTMLElement, 3: Text, 4: Text, 8: Comment, 9: Document, 11: DocumentFragment}[type] ?? Node;
        node = Object.create(C.prototype);
        Object.defineProperty(node, id, {value: n});
        Object.defineProperty(node, "nodeType", {value: +type});
        Object.defineProperty(node, "localName", {value: name || undefined});
        known.set(n, node);
    }
    return node;
}
const near = (n, which) => wrap(host(NEAR, n[id], which));
const list = text => text.split(" ", 100000).slice(0, -1).map(n => wrap(+n));
function make(type, text, svg = 0) {
    const n = host(NEW, ROOT, type, svg, text);
    if (n < 0) refuse(n === -3 ? "The page has too many nodes" : "Not a valid name", n === -3 ? "QuotaExceededError" : "InvalidCharacterError");
    return wrap(n);
}
const nodeOf = v => v instanceof Node ? v : make(3, String(v));
function bundle(items) {
    if (items.length === 1) return nodeOf(items[0]);
    const f = make(11, "");
    for (const v of items) f.appendChild(nodeOf(v));
    return f;
}
// ---- who wants to know of changes: MutationObserver, and elements that a page defines ----
const watchers = new Set(), custom = new Map(), ready = Symbol("definition");
const watched = (target, kind, record) => {
    for (const w of watchers) w.see(target, kind, record);
};
class MutationObserver {
    #on = new Map();
    #records = [];
    #fn;
    constructor(fn) {
        if (typeof fn !== "function") throw new TypeError("not a function");
        this.#fn = fn;
    }
    observe(target, options = {}) {
        const o = {...options};
        if (o.attributeFilter || o.attributeOldValue) o.attributes ??= true;
        if (o.characterDataOldValue) o.characterData ??= true;
        if (!(target instanceof Node) || !(o.childList || o.attributes || o.characterData)) throw new TypeError("Nothing to observe");
        this.#on.set(target, o);
        watchers.add(this);
    }
    disconnect() { this.#on.clear(); this.#records = []; watchers.delete(this); }
    takeRecords() { const r = this.#records; this.#records = []; return r; }
    see(target, kind, record) {
        for (const [at, o] of this.#on) {
            if (!o[kind] || !(at === target || (o.subtree && at.contains(target)))) continue;
            if (kind === "attributes" && o.attributeFilter && !o.attributeFilter.includes(record.attributeName)) continue;
            const old = kind === "attributes" ? o.attributeOldValue : o.characterDataOldValue;
            if (!this.#records.length) queueMicrotask(() => { const r = this.takeRecords(); if (r.length) this.#fn(r, this); });
            if (this.#records.length < 10000)
                this.#records.push({type: kind, target, addedNodes: [], removedNodes: [], previousSibling: null, nextSibling: null,
                                    attributeName: null, attributeNamespace: null, ...record, oldValue: old ? record.oldValue : null});
            return;
        }
    }
}
// Everything in `nodes` that has a definition or could have one.
const customIn = nodes => {
    if (!custom.size) return [];
    const names = [...custom.keys()].join(",");
    return nodes.flatMap(n => n.nodeType === 1 || n.nodeType === 11 ? [...(custom.has(n.localName) ? [n] : []), ...select(n, names, false)] : []);
};
let upgrading = null;
function upgrade(e) {
    const C = custom.get(e.localName);
    if (!C || e[ready]) return;
    Object.defineProperty(e, ready, {value: C});
    upgrading = e;
    guarded(() => new C.make(), undefined, []);
    upgrading = null;
    for (const name of C.attributes) {
        const v = e.getAttribute(name);
        if (v !== null) changedAttribute(e, name, null, v);
    }
}
const changedAttribute = (e, name, old, value) => {
    if (e[ready]?.attributes.has(name) && e.attributeChangedCallback) guarded(e.attributeChangedCallback, e, [name, old, value, null]);
};
function attributeSet(e, name, oldValue, value) {
    if (watchers.size) watched(e, "attributes", {attributeName: name, oldValue});
    if (e[ready]) changedAttribute(e, name, oldValue, value);
    if (e instanceof plain.Canvas || e instanceof plain.Image) drawing.changed(e, name);
}
function arrived(nodes) {
    for (const e of customIn(nodes)) {
        upgrade(e);
        if (e.connectedCallback && e.isConnected) guarded(e.connectedCallback, e, []);
    }
}
// Does `act`, which takes `nodes` out of `parent`.
function without(parent, nodes, act) {
    const gone = custom.size && parent?.isConnected ? customIn(nodes).filter(e => e[ready]) : [];
    act();
    if (watchers.size && parent && nodes.length) watched(parent, "childList", {removedNodes: nodes});
    for (const e of gone) if (e.disconnectedCallback) guarded(e.disconnectedCallback, e, []);
}
const removeNode = n => { const p = n.parentNode; if (p) without(p, [n], () => host(REMOVE, n[id])); };

function put(parent, node, before) {
    if (!(node instanceof Node)) throw new TypeError("not a Node");
    if (before === node) before = node.nextSibling;
    const fresh = scriptsMade ? scriptsIn(node) : [];
    const told = watchers.size || custom.size ? node.nodeType === 11 ? node.childNodes : [node] : null;
    if (told && node.nodeType !== 11 && !node.contains(parent) && (!before || before.parentNode === parent)) removeNode(node);
    if (host(INSERT, parent[id], node[id], before ? before[id] : -1) < 0)
        refuse("The node cannot go there", before && before.parentNode !== parent ? "NotFoundError" : "HierarchyRequestError");
    if (told?.length) {
        if (watchers.size) watched(parent, "childList", {addedNodes: told, nextSibling: before ?? null});
        if (parent.isConnected) arrived(told);
    }
    if (fresh.length && parent.isConnected) enqueue(fresh);
    // The renderer fetches a sheet when it lays the page out and says nothing: code that waits for it goes on.
    if (node instanceof HTMLLinkElement && node.href && node.isConnected) setTimeout(() => node.dispatchEvent(new Event("load")), 50);
    return node;
}
function select(root, selector, first) {
    const r = host(QUERY, root[id], first ? 1 : 0, 0, String(selector));
    if (r === -2) refuse(`Not a valid selector: ${selector}`, "SyntaxError");
    return list(r);
}
class Node extends EventTarget {
    get baseURI() { return document.baseURI; }
    get nodeName() {
        return {1: this.tagName, 3: "#text", 8: "#comment", 9: "#document", 10: "html", 11: "#document-fragment"}[this.nodeType] ?? "";
    }
    get parentNode() { return near(this, 0); }
    get parentElement() { const p = this.parentNode; return p?.nodeType === 1 ? p : null; }
    get firstChild() { return near(this, 1); }
    get lastChild() { return near(this, 2); }
    get previousSibling() { return near(this, 3); }
    get nextSibling() { return near(this, 4); }
    get childNodes() {
        const out = [];
        for (let n = this.firstChild; n; n = n.nextSibling) out.push(n);
        out.item = i => out[i] ?? null;
        return out;
    }
    get isConnected() { return host(INSIDE, ROOT, this[id]) === 1; }
    get ownerDocument() { return this === document ? null : document; }
    get textContent() { return this.nodeType === 9 ? null : host(TEXT, this[id]); }
    set textContent(v) {
        v = v === null || v === undefined ? "" : String(v);
        const act = () => host(PUT_TEXT, this[id], 0, 0, v);
        if (!watchers.size && !custom.size) { act(); return; }
        if (this.nodeType === 3 || this.nodeType === 8) {
            const oldValue = host(TEXT, this[id]);
            act();
            watched(this, "characterData", {oldValue});
            return;
        }
        without(this, this.childNodes, act);
        if (v) watched(this, "childList", {addedNodes: this.childNodes});
    }
    get nodeValue() { return this.nodeType === 3 || this.nodeType === 8 ? host(TEXT, this[id]) : null; }
    set nodeValue(v) { if (this.nodeType === 3 || this.nodeType === 8) this.textContent = v; }
    hasChildNodes() { return host(NEAR, this[id], 1) >= 0; }
    contains(n) { return n instanceof Node && host(INSIDE, this[id], n[id]) === 1; }
    appendChild(n) { return put(this, n, null); }
    insertBefore(n, before) { return put(this, n, before ?? null); }
    removeChild(n) {
        if (!(n instanceof Node) || n.parentNode !== this) refuse("Not a child of this node", "NotFoundError");
        removeNode(n);
        return n;
    }
    replaceChild(n, old) {
        if (!(old instanceof Node) || old.parentNode !== this) refuse("Not a child of this node", "NotFoundError");
        if (n !== old) { put(this, n, old); old.remove(); }
        return old;
    }
    cloneNode(deep = false) {
        const n = host(CLONE, this[id], deep ? 1 : 0);
        if (n < 0) refuse("The page has too many nodes", "QuotaExceededError");
        const copy = wrap(n);
        if (this.localName === "script" || (deep && this.querySelector?.("script"))) scriptsMade++;
        return copy;
    }
    isSameNode(n) { return this === n; }
    getRootNode() { let n = this; for (let p; (p = n.parentNode);) n = p; return n; }
    normalize() {}
}
Object.assign(Node, {ELEMENT_NODE: 1, TEXT_NODE: 3, COMMENT_NODE: 8, DOCUMENT_NODE: 9, DOCUMENT_FRAGMENT_NODE: 11});

// Of elements, documents and fragments; and what they share with text.
const parent = {
    querySelector(s) { return select(this, s, true)[0] ?? null; },
    querySelectorAll(s) { const out = select(this, s, false); out.item = i => out[i] ?? null; return out; },
    getElementsByTagName(name) { return this.querySelectorAll(name === "*" ? "*" : CSS.escape(String(name))); },
    getElementsByClassName(names) {
        const s = String(names).trim();
        return s ? this.querySelectorAll(s.split(/\s+/).map(c => "." + CSS.escape(c)).join("")) : [];
    },
    append(...v) { put(this, bundle(v), null); },
    prepend(...v) { put(this, bundle(v), this.firstChild); },
    replaceChildren(...v) { this.textContent = ""; if (v.length) this.append(...v); },
};
const parentGetters = {
    children: {get() { return this.childNodes.filter(n => n.nodeType === 1); }},
    childElementCount: {get() { return this.children.length; }},
    firstElementChild: {get() { let n = this.firstChild; while (n && n.nodeType !== 1) n = n.nextSibling; return n; }},
    lastElementChild: {get() { let n = this.lastChild; while (n && n.nodeType !== 1) n = n.previousSibling; return n; }},
};
const child = {
    remove() { removeNode(this); },
    before(...v) { const p = this.parentNode; if (p) put(p, bundle(v), this); },
    after(...v) { const p = this.parentNode; if (p) put(p, bundle(v), this.nextSibling); },
    replaceWith(...v) { const p = this.parentNode; if (p) { put(p, bundle(v), this); this.remove(); } },
};
const siblings = {
    nextElementSibling: {get() { let n = this.nextSibling; while (n && n.nodeType !== 1) n = n.nextSibling; return n; }},
    previousElementSibling: {get() { let n = this.previousSibling; while (n && n.nodeType !== 1) n = n.previousSibling; return n; }},
};
class CharacterData extends Node {
    get data() { return host(TEXT, this[id]); }
    set data(v) { this.textContent = v; }
    get length() { return this.data.length; }
    appendData(s) { this.data += s; }
}
class Text extends CharacterData { constructor(s = "") { return make(3, String(s)); } }
class Comment extends CharacterData { constructor(s = "") { return make(8, String(s)); } }
class DocumentFragment extends Node {
    constructor() { return make(11, ""); }
    getElementById(name) { return wrap(host(BY_ID, this[id], 0, 0, String(name))); }
}

function parsed(context, markup) {
    const n = host(PARSE, context[id], 0, 0, String(markup));
    if (n < 0) refuse("The page has too many nodes", "QuotaExceededError");
    const f = wrap(n);
    for (const s of select(f, "script", false)) started.add(s);       // these never run
    return f;
}
class Element extends Node {
    get tagName() { return this.localName.toUpperCase(); }
    get id() { return this.getAttribute("id") ?? ""; }
    set id(v) { this.setAttribute("id", v); }
    get className() { return this.getAttribute("class") ?? ""; }
    set className(v) { this.setAttribute("class", v); }
    get classList() { return tokens(this); }
    // The renderer does not say: SVG is what is inside of <svg>.
    get namespaceURI() {
        const svg = this instanceof SVGElement || this.closest("svg, foreignObject")?.localName === "svg";
        return svg ? "http://www.w3.org/2000/svg" : "http://www.w3.org/1999/xhtml";
    }
    get shadowRoot() { const s = shadows.get(this); return s?.mode === "open" ? s : null; }
    // Scripts can fill it, but it is not drawn: the page shows the element's own content.
    attachShadow({mode} = {}) {
        if (shadows.has(this)) refuse("There is one already", "NotSupportedError");
        const s = Object.setPrototypeOf(make(11, ""), ShadowRoot.prototype);
        Object.defineProperties(s, {host: {value: this}, mode: {value: mode}});
        s.adoptedStyleSheets = [];
        shadows.set(this, s);
        return s;
    }
    get attributes() { return this.getAttributeNames().map(name => ({name, value: this.getAttribute(name)})); }
    getAttribute(name) { return host(GET, this[id], 0, 0, String(name).toLowerCase()); }
    setAttribute(name, value) {
        name = String(name).toLowerCase();
        if (!name || /[\s"'>/=]/.test(name)) refuse("Not a valid attribute name", "InvalidCharacterError");
        const old = watchers.size || this[ready] ? this.getAttribute(name) : null;
        host(SET, this[id], 0, 0, name, value = String(value));
        attributeSet(this, name, old, value);
    }
    removeAttribute(name) {
        name = String(name).toLowerCase();
        const old = watchers.size || this[ready] ? this.getAttribute(name) : null;
        host(UNSET, this[id], 0, 0, name);
        if (old !== null) attributeSet(this, name, old, null);
    }
    hasAttribute(name) { return this.getAttribute(name) !== null; }
    toggleAttribute(name, on = !this.hasAttribute(name)) {
        if (on) { if (!this.hasAttribute(name)) this.setAttribute(name, ""); } else this.removeAttribute(name);
        return !!on;
    }
    getAttributeNames() { return host(NAMES, this[id]).split("\n").slice(0, -1); }
    matches(s) {
        const r = host(MATCHES, this[id], 0, 0, String(s));
        if (r === -2) refuse(`Not a valid selector: ${s}`, "SyntaxError");
        return r === 1;
    }
    closest(s) {
        const r = host(CLOSEST, this[id], 0, 0, String(s));
        if (r === -2) refuse(`Not a valid selector: ${s}`, "SyntaxError");
        return wrap(r);
    }
    get innerHTML() { return host(HTML, (this.content ?? this)[id], 0); }
    set innerHTML(v) {
        const f = parsed(this, v === null ? "" : v), into = this.content ?? this;
        into.textContent = "";
        put(into, f, null);
    }
    get outerHTML() { return host(HTML, this[id], 1); }
    set outerHTML(v) { this.replaceWith(parsed(this.parentNode ?? this, v)); }
    insertAdjacentHTML(where, markup) {
        where = String(where).toLowerCase();
        const inside = where === "afterbegin" || where === "beforeend";
        this.insertAdjacentElement(where, parsed(inside ? this : this.parentNode ?? this, markup));
    }
    insertAdjacentElement(where, n) {
        switch (String(where).toLowerCase()) {
        case "beforebegin": this.before(n); break;
        case "afterbegin": this.prepend(n); break;
        case "beforeend": this.append(n); break;
        case "afterend": this.after(n); break;
        default: refuse("Not a place", "SyntaxError");
        }
        return n;
    }
    insertAdjacentText(where, text) { this.insertAdjacentElement(where, make(3, String(text))); }
    getBoundingClientRect() {
        const [x, y, width, height] = (host(RECT, this[id]) || "0 0 0 0").split(" ").map(Number);
        const top = y - scrollY;
        return {x, y: top, left: x, top, width, height, right: x + width, bottom: top + height};
    }
    get offsetWidth() { return Math.round(this.getBoundingClientRect().width); }
    get offsetHeight() { return Math.round(this.getBoundingClientRect().height); }
    get clientWidth() { return this.offsetWidth; }
    get clientHeight() { return this.offsetHeight; }
    scrollIntoView() { host(SCROLL, Math.max(0, Math.round(this.getBoundingClientRect().top + scrollY))); }
}
const shadows = new WeakMap();
class ShadowRoot extends DocumentFragment {
    get innerHTML() { return host(HTML, this[id], 0); }
    set innerHTML(v) { this.textContent = ""; put(this, parsed(this.host, v), null); }
}
class HTMLElement extends Element {
    // Only for elements that the page defines: the others are wrapped nodes (wrap).
    constructor() {
        let node = upgrading;
        upgrading = null;
        if (!node) {
            const name = [...custom].find(([, C]) => C.make === new.target)?.[0];
            if (!name) throw new TypeError("Illegal constructor");
            node = make(1, name);
            Object.defineProperty(node, ready, {value: custom.get(name)});
        }
        return Object.setPrototypeOf(node, new.target.prototype);
    }
    get style() { return declarations(this); }
    set style(v) { this.setAttribute("style", v); }
    get dataset() { return data(this); }
    get innerText() { return this.textContent; }
    set innerText(v) { this.textContent = v; }
    click() { if (!this.hasAttribute("disabled")) press(this, 0, 0); }
    focus() {}
    blur() {}
    showPopover() {}
    hidePopover() {}
    togglePopover() { return false; }
}
// The renderer does not say what is SVG: elements that only SVG has are told by name.
class SVGElement extends Element {}
for (const k of ["style", "dataset", "focus", "blur"])
    Object.defineProperty(SVGElement.prototype, k, Object.getOwnPropertyDescriptor(HTMLElement.prototype, k));
class SVGSVGElement extends SVGElement {}
class SVGAElement extends SVGElement {}
handlerProperties(Element.prototype);
for (const C of [Element, DocumentFragment]) {
    Object.assign(C.prototype, parent);
    Object.defineProperties(C.prototype, parentGetters);
}
for (const C of [Element, CharacterData]) {
    Object.assign(C.prototype, child);
    Object.defineProperties(C.prototype, siblings);
}
for (const name of ["title", "lang", "type", "name", "rel", "alt", "value", "placeholder"])
    Object.defineProperty(HTMLElement.prototype, name, {configurable: true, enumerable: true,
        get() { return this.getAttribute(name) ?? ""; }, set(v) { this.setAttribute(name, v); }});
for (const name of ["hidden", "disabled", "checked", "open", "async", "defer", "required", "readonly"])
    Object.defineProperty(HTMLElement.prototype, name, {configurable: true, enumerable: true,
        get() { return this.hasAttribute(name); }, set(v) { this.toggleAttribute(name, !!v); }});
for (const name of ["href", "src"])
    Object.defineProperty(HTMLElement.prototype, name, {configurable: true, enumerable: true,
        get() { const v = this.getAttribute(name); if (v === null) return ""; try { return new URL(v, document.baseURI).href; } catch { return v; } },
        set(v) { this.setAttribute(name, v); }});
const tags = {__proto__: null};
const tag = (name, C) => { tags[name] = C; };
class HTMLTemplateElement extends HTMLElement { get content() { return near(this, 5); } }
tag("template", HTMLTemplateElement);
class HTMLScriptElement extends HTMLElement { get text() { return this.textContent; } set text(v) { this.textContent = v; }
    get noModule() { return this.hasAttribute("nomodule"); }
    set noModule(v) { this.toggleAttribute("nomodule", !!v); }
    static supports(type) { return ["classic", "module", "importmap"].includes(type); }
}
tag("script", HTMLScriptElement);
class HTMLLinkElement extends HTMLElement {
    get rel() { return this.getAttribute("rel") ?? ""; }
    set rel(v) { this.setAttribute("rel", v); }
    get relList() {
        const list = this.rel.toLowerCase().split(/\s+/).filter(Boolean);
        return {contains: c => list.includes(c), supports: c => ["stylesheet", "preload", "modulepreload"].includes(c), length: list.length};
    }
}
tag("link", HTMLLinkElement);
tag("svg", SVGSVGElement);
for (const name of ("g path rect circle ellipse line polyline polygon text tspan textPath defs use symbol marker mask pattern clipPath " +
                    "linearGradient radialGradient stop filter foreignObject animate animateTransform desc").split(" "))
    tag(name, SVGElement);
// Classes that scripts name, mostly after `instanceof`; they add nothing of their own.
const plain = {};
for (const entry of "Input Form Anchor:a Button Image:img Div Span Body Head Html Meta Style Label Select Option TextArea:textarea Canvas Video Audio IFrame Table Paragraph:p Dialog Details Picture Source UList:ul OList:ol LI Slot Unknown:-".split(" ")) {
    const [name, of = name.toLowerCase()] = entry.split(":");
    const C = plain[name] = class extends HTMLElement {};
    Object.defineProperty(C, "name", {value: `HTML${name}Element`});
    tag(of, C);
}
for (const n of [1, 2, 3, 4, 5, 6]) tag("h" + n, plain.Heading ??= class HTMLHeadingElement extends HTMLElement {});

function tokens(e) {
    const read = () => (e.getAttribute("class") ?? "").split(/\s+/).filter(Boolean);
    const write = v => { const s = [...new Set(v)].join(" "); if (s !== e.getAttribute("class")) e.setAttribute("class", s); };
    return {
        add(...v) { write([...read(), ...v.map(String)]); },
        remove(...v) { if (e.hasAttribute("class")) write(read().filter(c => !v.includes(c))); },
        toggle(c, on = !read().includes(c)) { if (on) this.add(c); else this.remove(c); return !!on; },
        replace(a, b) { const v = read(), i = v.indexOf(a); if (i < 0) return false; v[i] = b; write(v); return true; },
        contains: c => read().includes(c),
        item: i => read()[i] ?? null,
        get length() { return read().length; },
        get value() { return read().join(" "); },
        toString: () => read().join(" "),
        forEach: (fn, self) => read().forEach(fn, self),
        [Symbol.iterator]: () => read()[Symbol.iterator](),
    };
}
const dashed = k => k.startsWith("--") ? k : k === "cssFloat" ? "float" : k.replace(/[A-Z]/g, c => "-" + c.toLowerCase());
// "a: b; c: url(x;y)" as pairs; semicolons in brackets and strings stay.
function pairs(text) {
    const out = [];
    for (const part of text.match(/(?:[^;"'(]|"[^"]*"|'[^']*'|\([^)]*\)|["'(])+/g) ?? []) {
        const at = part.indexOf(":");
        if (at > 0) out.push([part.slice(0, at).trim().toLowerCase(), part.slice(at + 1).trim()]);
    }
    return out;
}
const styles = new WeakMap();
function declarations(e) {
    if (styles.has(e)) return styles.get(e);
    const read = () => pairs(e.getAttribute("style") ?? "");
    const write = v => e.setAttribute("style", v.map(([k, x]) => `${k}: ${x};`).join(" "));
    const set = (k, v, important) => {
        const rest = read().filter(p => p[0] !== k);
        if (v !== "" && v !== null && v !== undefined) rest.push([k, String(v) + (important ? " !important" : "")]);
        write(rest);
    };
    const get = k => (read().findLast(p => p[0] === k)?.[1] ?? "").replace(/\s*!important$/i, "");
    const own = {
        setProperty(k, v, priority) { set(dashed(String(k)), v, priority === "important"); },
        getPropertyValue: k => get(dashed(String(k))),
        removeProperty(k) { const old = get(k = dashed(String(k))); set(k, ""); return old; },
    };
    const all = new Proxy(own, {
        get: (_, k) => typeof k === "symbol" || k in own ? own[k] : k === "cssText" ? e.getAttribute("style") ?? "" :
            k === "length" ? read().length : get(dashed(k)),
        set(_, k, v) { if (typeof k === "symbol") own[k] = v; else if (k === "cssText") e.setAttribute("style", v); else set(dashed(k), v); return true; },
        has: (_, k) => typeof k === "string",
    });
    styles.set(e, all);
    return all;
}
function data(e) {
    const name = k => "data-" + dashed(k);
    return new Proxy({}, {
        get: (_, k) => typeof k === "symbol" ? undefined : e.getAttribute(name(k)) ?? undefined,
        set(_, k, v) { e.setAttribute(name(k), v); return true; },
        has: (_, k) => typeof k === "string" && e.hasAttribute(name(k)),
        deleteProperty(_, k) { e.removeAttribute(name(k)); return true; },
        ownKeys: () => e.getAttributeNames().filter(n => n.startsWith("data-")).map(n => n.slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase())),
        getOwnPropertyDescriptor: (_, k) => e.hasAttribute(name(k)) ? {value: e.getAttribute(name(k)), enumerable: true, configurable: true, writable: true} : undefined,
    });
}

// ---- the document ----
let state = "loading", current = null;
class Document extends Node {
    get documentElement() { return this.firstElementChild; }
    get head() { return select(this, "head", true)[0] ?? null; }
    get body() { return select(this, "body", true)[0] ?? null; }
    get title() { return select(this, "title", true)[0]?.textContent.trim() ?? ""; }
    set title(v) {
        let t = select(this, "title", true)[0];
        if (!t) { t = make(1, "title"); (this.head ?? this.documentElement).appendChild(t); }
        t.textContent = v;
    }
    get URL() { return host(ADDRESS); }
    get documentURI() { return this.URL; }
    get baseURI() {
        const b = select(this, "base[href]", true)[0];
        try { return b ? new URL(b.getAttribute("href"), this.URL).href : this.URL; } catch { return this.URL; }
    }
    get location() { return location; }
    get domain() { return location.hostname; }
    get adoptedStyleSheets() { return []; }
    set adoptedStyleSheets(_) {}
    set location(v) { location.href = v; }
    get readyState() { return state; }
    get currentScript() { return current; }
    get defaultView() { return globalThis; }
    get activeElement() { return this.body; }
    get cookie() { return ""; }
    set cookie(_) {}
    get referrer() { return ""; }
    get characterSet() { return "UTF-8"; }
    get compatMode() { return "CSS1Compat"; }
    get hidden() { return false; }
    get visibilityState() { return "visible"; }
    get forms() { return this.querySelectorAll("form"); }
    get images() { return this.querySelectorAll("img"); }
    get links() { return this.querySelectorAll("a[href]"); }
    get scripts() { return this.querySelectorAll("script"); }
    getElementById(name) { return wrap(host(BY_ID, ROOT, 0, 0, String(name))); }
    getElementsByName(name) { return this.querySelectorAll(`[name="${CSS.escape(String(name))}"]`); }
    createElement(name) {
        name = String(name).toLowerCase();
        if (!/^[a-z][^\s/>\0]*$/.test(name)) refuse("Not a valid name", "InvalidCharacterError");
        if (name === "script") scriptsMade++;
        const e = make(1, name);
        if (custom.has(name)) upgrade(e);
        return e;
    }
    createElementNS(ns, name) { return ns === "http://www.w3.org/2000/svg" ? make(1, String(name), 1) : this.createElement(name); }
    createTextNode(s) { return make(3, String(s)); }
    createComment(s) { return make(8, String(s)); }
    createDocumentFragment() { return make(11, ""); }
    createEvent() { const e = new Event(""); e.initEvent = (type, bubbles, cancelable) => Object.assign(e, {type, bubbles, cancelable}); return e; }
    importNode(n, deep) { return n.cloneNode(deep); }
    elementFromPoint(x, y) { return wrap(host(AT, ROOT, x | 0, (y + scrollY) | 0)); }
    write() { say(1, ["document.write is not supported"]); }
    writeln() { this.write(); }
    hasFocus() { return true; }
}
Object.assign(Document.prototype, parent);
Object.defineProperties(Document.prototype, parentGetters);
handlerProperties(Document.prototype);

// ---- the window ----
globalThis.CSS = {
    escape: s => String(s).replace(/^-?\d|[^\w\u0080-\uffff-]/g, c => c.length > 1 ? `-\\${c.charCodeAt(1).toString(16)} ` :
        /\d/.test(c) ? `\\${c.charCodeAt(0).toString(16)} ` : "\\" + c),
    supports: () => false,
};
const go = v => { host(GO, 0, 0, 0, new URL(String(v), document.baseURI).href); };
const location = {
    assign: go, replace: go,
    reload() { host(GO, 1, 0, 0, host(ADDRESS)); },
    toString: () => host(ADDRESS),
};
for (const k of ["href", "protocol", "host", "hostname", "port", "pathname", "search", "hash", "origin"])
    Object.defineProperty(location, k, {enumerable: true,
        get: () => k === "href" ? host(ADDRESS) : new URL(host(ADDRESS))[k],
        set(v) { if (k === "href") return go(v); if (k === "origin") return; const u = new URL(host(ADDRESS)); u[k] = v; go(u.href); }});
Object.defineProperty(globalThis, "location", {enumerable: true, get: () => location, set: go});
class Storage {
    #m = new Map();
    get length() { return this.#m.size; }
    key(i) { return [...this.#m.keys()][i] ?? null; }
    getItem(k) { return this.#m.get(String(k)) ?? null; }
    setItem(k, v) { this.#m.set(String(k), String(v)); }
    removeItem(k) { this.#m.delete(String(k)); }
    clear() { this.#m.clear(); }
}
for (const [k, f] of Object.entries(Object.getOwnPropertyDescriptors(EventTarget.prototype)))
    if (k !== "constructor") Object.defineProperty(globalThis, k, {...f, value: (...a) => f.value.apply(globalThis, a)});
handlerProperties(globalThis);
const define = (name, value) => Object.defineProperty(globalThis, name, {value, writable: true, configurable: true});
for (const C of [DOMException, Event, CustomEvent, UIEvent, MouseEvent, PointerEvent, EventTarget, Node, Element, HTMLElement, CharacterData,
                 Text, Comment, Document, DocumentFragment, HTMLTemplateElement, HTMLScriptElement, HTMLLinkElement, Storage, SVGElement, SVGSVGElement, SVGAElement,
                 ...Object.values(plain), ShadowRoot, ...Object.values(events2)]) define(C.name, C);
for (const name of ["NodeList", "HTMLCollection"])                   // they are arrays here
    define(name, class { static [Symbol.hasInstance](v) { return Array.isArray(v); } });
define("NodeFilter", {SHOW_ALL: 0xffffffff, SHOW_ELEMENT: 1, SHOW_TEXT: 4, SHOW_COMMENT: 128, FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3});
define("reportError", failed);
define("origin", location.origin);
define("isSecureContext", /^https:/.test(location.protocol));
define("btoa", s => {
    s = String(s);
    if (/[^\0-\xff]/.test(s)) refuse("A character beyond Latin-1", "InvalidCharacterError");
    return Uint8Array.from(s, c => c.charCodeAt(0)).toBase64();
});
define("atob", s => {
    let bytes;
    try { bytes = Uint8Array.fromBase64(String(s)); } catch { refuse("Not base64", "InvalidCharacterError"); }
    return Array.from(bytes, b => String.fromCharCode(b)).join("");
});
define("getSelection", () => ({rangeCount: 0, isCollapsed: true, type: "None", anchorNode: null, focusNode: null, toString: () => "", removeAllRanges() {}, addRange() {}}));
// For shadow roots, which are not drawn either.
define("CSSStyleSheet", class CSSStyleSheet { cssRules = []; replaceSync() {} async replace() { return this; } insertRule() { return 0; } deleteRule() {} });
define("postMessage", data => {
    const copy = structuredClone(data);
    setTimeout(() => globalThis.dispatchEvent(new events2.MessageEvent("message", {data: copy, origin: location.origin, source: globalThis})), 0);
});
class MessagePort extends EventTarget {
    other = null;
    postMessage(data) {
        const to = this.other, copy = structuredClone(data);
        if (to) setTimeout(() => { if (to.other) to.dispatchEvent(new events2.MessageEvent("message", {data: copy})); }, 0);
    }
    start() {}
    close() { this.other = null; }
}
handlerProperties(MessagePort.prototype, ["message", "messageerror"]);
define("MessagePort", MessagePort);
define("MessageChannel", class MessageChannel {
    constructor() { this.port1 = new MessagePort(); this.port2 = new MessagePort(); this.port1.other = this.port2; this.port2.other = this.port1; }
});
// canvas.js: canvas 2D, and the pictures scripts load; webgl.js: WebGL
const drawing = canvas()({host, native, id, refuse, define, webgl: webgl(),
    computed: (e, name) => host(STYLE, e[id], 0, 0, name) || "black",
    later(act, e) {
        setTimeout(() => {
            const type = act();
            if (!type) return;
            drawing.arrived(e);
            e.dispatchEvent(new Event(type));
        }, 0);
    }});
drawing.canvasElement(plain.Canvas);
drawing.imageElement(plain.Image);
define("Image", function (w, h) {
    const e = document.createElement("img");
    if (w !== undefined) e.setAttribute("width", w);
    if (h !== undefined) e.setAttribute("height", h);
    return e;
});
define("document", wrap(ROOT));
// The built-in faces are there from the start; those of the page are not loaded.
Object.defineProperty(document, "fonts", {value: Object.assign(new EventTarget(), {
    status: "loaded", size: 0, load: async () => [], check: () => true, add() {}, delete: () => false, has: () => false, forEach() {}, [Symbol.iterator]: () => [][Symbol.iterator]()})});
document.fonts.ready = Promise.resolve(document.fonts);
for (const name of ["window", "self", "top", "parent", "frames"]) define(name, globalThis);
define("navigator", {userAgent: "Mozilla/5.0 (CardputerOS) CardputerWeb/1.0", language: "en", languages: ["en"], onLine: true, platform: "CardputerOS", vendor: "", appName: "Netscape", appVersion: "5.0",
                     cookieEnabled: false, maxTouchPoints: 0, hardwareConcurrency: 1});
define("screen", {width: WIDTH, height: HEIGHT, availWidth: WIDTH, availHeight: HEIGHT, colorDepth: 16});
Object.assign(globalThis, {innerWidth: WIDTH, innerHeight: HEIGHT, outerWidth: WIDTH, outerHeight: HEIGHT, devicePixelRatio: 1, scrollX: 0, pageXOffset: 0});
for (const k of ["scrollY", "pageYOffset"]) Object.defineProperty(globalThis, k, {get: () => host(SCROLLED)});
const start = now();
define("performance", {now: () => now() - start, timeOrigin: Date.now(), mark() {}, measure() {},
    clearMarks() {}, clearMeasures() {}, getEntries: () => [], getEntriesByType: () => [], getEntriesByName: () => [],
    timing: {navigationStart: Date.now()}});
define("localStorage", new Storage());
define("sessionStorage", new Storage());
define("history", {length: 1, state: null, pushState(s) { this.state = s; }, replaceState(s) { this.state = s; }, back() {}, forward() {}, go() {}});
define("alert", v => { host(SAY, 0, 0, 0, show(v ?? "")); });
define("confirm", v => { alert(v); return false; });
define("prompt", v => { alert(v); return null; });
define("scrollTo", (x, y) => { host(SCROLL, Math.max(0, (typeof x === "object" ? x?.top ?? scrollY : y ?? 0) | 0)); });
define("scroll", scrollTo);
define("scrollBy", (x, y) => scrollTo(0, scrollY + (typeof x === "object" ? x?.top ?? 0 : y ?? 0)));
define("customElements", {
    define(name, C) {
        name = String(name);
        if (typeof C !== "function") throw new TypeError("not a class");
        if (!/^[a-z][^\s\/>\0A-Z]*-[^\s\/>\0A-Z]*$/.test(name)) refuse("Not a valid name for an element", "SyntaxError");
        if (custom.has(name) || [...custom.values()].some(c => c.make === C)) refuse("Defined already", "NotSupportedError");
        custom.set(name, {make: C, attributes: new Set([...C.observedAttributes ?? []].map(String))});
        for (const e of select(document, name, false)) {
            upgrade(e);
            if (e.connectedCallback) guarded(e.connectedCallback, e, []);
        }
        awaited.get(name)?.done(C);
        awaited.delete(name);
    },
    get: name => custom.get(name)?.make,
    getName: C => [...custom].find(([, c]) => c.make === C)?.[0] ?? null,
    whenDefined(name) {
        if (custom.has(name)) return Promise.resolve(custom.get(name).make);
        if (!awaited.has(name)) { const w = {}; w.promise = new Promise(done => { w.done = done; }); awaited.set(name, w); }
        return awaited.get(name).promise;
    },
    upgrade(root) { for (const e of customIn([root])) upgrade(e); },
});
const awaited = new Map();
define("MutationObserver", MutationObserver);
// The screen keeps its size and scripts do not hear of scrolling: every element is reported once, as being in view.
function once(entry) {
    return class {
        #seen = new Set();
        #fresh = [];
        #fn;
        constructor(fn) { this.#fn = fn; }
        observe(e) {
            if (!(e instanceof Element)) throw new TypeError("not an Element");
            if (this.#seen.has(e)) return;
            this.#seen.add(e);
            if (this.#fresh.push(e) === 1) setTimeout(() => {
                const list = this.#fresh.filter(e => this.#seen.has(e)).map(entry);
                this.#fresh = [];
                if (list.length) this.#fn(list, this);
            }, 0);
        }
        unobserve(e) { this.#seen.delete(e); }
        disconnect() { this.#seen.clear(); }
        takeRecords() { return []; }
    };
}
define("ResizeObserver", once(target => {
    const r = target.getBoundingClientRect(), size = [{inlineSize: r.width, blockSize: r.height}];
    return {target, contentRect: {...r, x: 0, y: 0, left: 0, top: 0, right: r.width, bottom: r.height}, borderBoxSize: size, contentBoxSize: size};
}));
define("IntersectionObserver", once(target => {
    const r = target.getBoundingClientRect();
    return {target, isIntersecting: true, intersectionRatio: 1, boundingClientRect: r, intersectionRect: r, rootBounds: null, time: performance.now()};
}));
// The older way to ask, on top of fetch().
class XMLHttpRequest extends EventTarget {
    #ask = null;
    #headers = new Headers();
    #answer = null;
    #bytes = null;
    #stop = null;
    #type = null;
    readyState = 0;
    status = 0;
    statusText = "";
    responseURL = "";
    responseType = "";
    timeout = 0;
    withCredentials = false;
    upload = new EventTarget();
    #to(state) { this.readyState = state; this.dispatchEvent(new Event("readystatechange")); }
    #reset() { this.#stop = null; this.#answer = this.#bytes = null; this.status = 0; this.statusText = this.responseURL = ""; }
    open(method, url, async = true) {
        if (!async) refuse("Only asynchronous requests", "InvalidAccessError");
        this.#stop?.abort();
        this.#reset();
        this.#ask = {method: String(method).toUpperCase(), url: new URL(url, document.baseURI).href};
        this.#headers = new Headers();
        this.#to(1);
    }
    setRequestHeader(name, value) {
        if (this.readyState !== 1 || this.#stop) refuse("Not open", "InvalidStateError");
        this.#headers.append(name, value);
    }
    overrideMimeType(type) { this.#type = type; }
    send(body = null) {
        if (this.readyState !== 1 || this.#stop) refuse("Not open", "InvalidStateError");
        const stop = this.#stop = new AbortController(), {url, method} = this.#ask;
        const timer = this.timeout > 0 ? setTimeout(() => stop.abort(new DOMException("Too late", "TimeoutError")), this.timeout) : 0;
        const end = type => { this.dispatchEvent(new Event(type)); this.dispatchEvent(new Event("loadend")); };
        this.dispatchEvent(new Event("loadstart"));
        (async () => {
            const r = await fetch(url, {method, headers: this.#headers, signal: stop.signal, body: /^(GET|HEAD)$/.test(method) ? null : body});
            return [r, await r.bytes()];
        })().then(([r, bytes]) => {
            clearTimeout(timer);
            if (this.#stop !== stop) return;
            this.#answer = r;
            this.#bytes = bytes;
            this.status = r.status;
            this.statusText = r.statusText;
            this.responseURL = r.url;
            for (const state of [2, 3, 4]) if (this.#stop === stop) this.#to(state);
            if (this.#stop === stop) { this.#stop = null; end("load"); }
        }, e => {
            clearTimeout(timer);
            if (this.#stop !== stop) return;
            this.#reset();
            this.#to(4);
            end(e?.name === "TimeoutError" ? "timeout" : "error");
        });
    }
    abort() {
        const stop = this.#stop;
        this.#reset();
        if (!stop) { if (this.readyState === 4) this.readyState = 0; return; }
        stop.abort();
        this.#to(4);
        this.dispatchEvent(new Event("abort"));
        this.dispatchEvent(new Event("loadend"));
        this.readyState = 0;
    }
    getResponseHeader(name) { return this.#answer?.headers.get(name) ?? null; }
    getAllResponseHeaders() { return this.#answer ? [...this.#answer.headers].map(([k, v]) => `${k}: ${v}\r\n`).join("") : ""; }
    get responseText() {
        if (this.responseType && this.responseType !== "text") refuse("It is no text", "InvalidStateError");
        return this.#bytes ? new TextDecoder().decode(this.#bytes) : "";
    }
    get response() {
        if (!this.responseType || this.responseType === "text") return this.responseText;
        if (!this.#bytes) return null;
        if (this.responseType === "arraybuffer") return this.#bytes.slice().buffer;
        if (this.responseType === "blob") return new Blob([this.#bytes], {type: this.#type ?? this.getResponseHeader("content-type") ?? ""});
        if (this.responseType === "json") try { return JSON.parse(new TextDecoder().decode(this.#bytes)); } catch {}
        return null;
    }
    get responseXML() { return null; }
}
["UNSENT", "OPENED", "HEADERS_RECEIVED", "LOADING", "DONE"].forEach((k, i) => { XMLHttpRequest[k] = XMLHttpRequest.prototype[k] = i; });
handlerProperties(XMLHttpRequest.prototype, ["readystatechange", "loadstart", "progress", "load", "error", "abort", "timeout", "loadend"]);
define("XMLHttpRequest", XMLHttpRequest);
define("getComputedStyle", e => {
    const read = k => host(STYLE, e[id], 0, 0, dashed(String(k)));
    return new Proxy({getPropertyValue: read}, {get: (o, k) => typeof k === "symbol" ? undefined : k in o ? o[k] : read(k)});
});
define("matchMedia", media => ({media, matches: false, addListener() {}, removeListener() {}, addEventListener() {}, removeEventListener() {}}));
const settled = Promise.resolve();
define("queueMicrotask", fn => {
    if (typeof fn !== "function") throw new TypeError("not a function");
    settled.then(() => guarded(fn, undefined, []));
});

// ---- timers: at most 60 calls a second each, 20 for animation frames ----
const timers = new Map();
let nextTimer = 1;
function timer(fn, ms, every, args) {
    if (timers.size >= 10000) refuse("Too many timers", "QuotaExceededError");
    ms = Math.min(Math.max(+ms || 0, 0), 0x7fffffff);
    timers.set(nextTimer, {fn, args, due: now() + ms, every: every ? Math.max(ms, 16) : 0});
    return nextTimer++;
}
define("setTimeout", (fn, ms, ...a) => timer(fn, ms, false, a));
define("setInterval", (fn, ms, ...a) => timer(fn, ms, true, a));
define("clearTimeout", n => { timers.delete(n); });
define("clearInterval", clearTimeout);
define("requestAnimationFrame", fn => timer(() => fn(performance.now()), 16, false, []));
define("cancelAnimationFrame", clearTimeout);
define("requestIdleCallback", fn => timer(() => fn({didTimeout: false, timeRemaining: () => 10}), 50, false, []));
define("cancelIdleCallback", clearTimeout);
function earliest() {
    let first = null;
    for (const [n, t] of timers) if (!first || t.due < first[1].due) first = [n, t];
    return first;
}

// ---- scripts ----
// Those of the page run once it is complete: the ones that a browser runs while it reads, then `defer`
// and modules, then `async`, each in the order of the page.
const started = new Set(), queue = [];
let scriptsMade = 0, finish = null, loaded = false;
const scriptsIn = n => n.localName === "script" ? [n] : n.nodeType === 1 || n.nodeType === 11 ? select(n, "script", false) : [];
function enqueue(all) {
    for (const s of all) if (!started.has(s) && (s.hasAttribute("src") || s.textContent)) { started.add(s); queue.push(s); }
}
function deferred(s) {
    const module = kindOf(s) === "module";
    if (!module && !s.hasAttribute("src")) return 0;
    return s.async ? 2 : module || s.defer ? 1 : 0;
}
const kindOf = s => {
    const type = (s.getAttribute("type") ?? "").trim().toLowerCase();
    return !type || /^(text|application)\/(x-)?(java|ecma)script$/.test(type) ? "classic" : type;
};
// {"imports": {"name": "address"}, "scopes": {"place/": {...}}}; what is known already stays.
function importMap(text) {
    const base = document.baseURI;
    const seen = v => { const r = typeof v === "string" ? host(RESOLVE, 0, 0, 0, v, base) : -1; return typeof r === "string" ? r : ""; };
    const like = v => /^(\.{0,2}\/|[a-z][a-z0-9+.-]*:)/i.test(v);
    const add = (scope, map) => {
        for (const [k, v] of Object.entries(map ?? {})) {
            if (!k) continue;
            const to = typeof v === "string" && like(v) ? seen(v) : "";
            host(MAP, 0, 0, 0, scope + "\n" + (like(k) ? seen(k) || k : k), k.endsWith("/") && !to.endsWith("/") ? "" : to);
        }
    };
    const map = JSON.parse(text);
    if (typeof map !== "object" || !map) throw new TypeError("An import map is an object");
    add("", map.imports);
    for (const [k, v] of Object.entries(map.scopes ?? {})) if (seen(k)) add(seen(k), v);
}
let inlineModules = 0;
function runModule(s) {
    const from = s.hasAttribute("src");
    if (from && !s.src) { s.dispatchEvent(new Event("error")); return; }
    try {
        const end = from ? host(RUN, 0, 0, 0, s.src) : host(RUN, 1, 0, 0, `inline:${++inlineModules}`, s.textContent);
        end.then(undefined, failed);
    } catch (e) {
        if (host(LOST)) { say(1, [e]); s.dispatchEvent(new Event("error")); return; }
        failed(e);
    }
    if (from) finish = () => { s.dispatchEvent(new Event("load")); };
}
// The source of the next one; undefined after one that ran here; null for none.
function nextScript() {
    for (let s; (s = queue.shift());) {
        const kind = kindOf(s);
        host(BASE, 0, 0, 0, document.baseURI);
        if (kind === "importmap") { guarded(importMap, undefined, [s.textContent]); return undefined; }
        if (kind === "module") { runModule(s); return undefined; }
        if (kind !== "classic" || s.noModule) continue;
        let source = s.textContent;
        const from = s.hasAttribute("src");
        if (from) {
            source = s.src ? host(LOAD, 0, 0, 0, s.src) : null;
            if (source === null) { s.dispatchEvent(new Event("error")); continue; }
        }
        host(NAME, 0, 0, 0, from ? host(FROM) : document.baseURI);     // what import() in it goes by
        current = s;
        finish = () => { current = null; if (from) s.dispatchEvent(new Event("load")); };
        return source;
    }
    return null;
}

// What a click does when no handler objects.
function press(target, x, y) {
    const init = {bubbles: true, cancelable: true, composed: true, clientX: x, clientY: y, detail: 1};
    for (const [C, type] of [[PointerEvent, "pointerdown"], [MouseEvent, "mousedown"], [PointerEvent, "pointerup"], [MouseEvent, "mouseup"]])
        target.dispatchEvent(new C(type, init));
    if (!target.dispatchEvent(new MouseEvent("click", init))) return;
    const e = target.nodeType === 1 ? target.closest("a[href], summary, button, input") : null;
    if (e?.localName === "a") {
        if (!/^\s*javascript:/i.test(e.getAttribute("href"))) host(GO, 0, 0, 0, e.href);
    } else if (e?.localName === "summary") {
        const d = e.parentElement;
        if (d?.localName === "details") { d.toggleAttribute("open"); d.dispatchEvent(new Event("toggle")); }
    } else if (e && /^(submit|)$/i.test(e.localName === "button" ? e.type : e.type || "text")) {
        e.closest("form")?.dispatchEvent(new Event("submit", {bubbles: true, cancelable: true}));
    }
}

// Is there anything to read?  When scripts fail, some libraries take the whole page away; then the app shows
// it without scripts.
const filled = () => !!document.body?.childNodes.some(n => !/^(script|style|template|noscript|link)$/.test(n.localName) &&
    (n.textContent.trim() || n.localName === "canvas" || n.querySelector?.("canvas")));
const began = filled();
enqueue(select(document, "script", false));
{
    const rank = new Map(queue.map(s => [s, kindOf(s) === "importmap" ? -1 : deferred(s)]));
    queue.sort((a, b) => rank.get(a) - rank.get(b));
}
host(BASE, 0, 0, 0, document.baseURI);
const turn = (kind, value, x, y) => {
    if (kind === 2) {
        failed(value);
    } else if (kind === 1) {
        const target = value >= 0 ? wrap(value) : wrap(host(AT, ROOT, x, y + scrollY));
        if (target && !target.closest?.("[disabled]")) press(target, x, y);
    } else {
        if (finish) { const f = finish; finish = null; f(); }
        const source = nextScript();
        if (typeof source === "string") return source;
        if (source === undefined) return 0;
        if (!loaded) {
            loaded = true;
            state = "interactive";
            document.dispatchEvent(new Event("DOMContentLoaded", {bubbles: true}));
            state = "complete";
            globalThis.dispatchEvent(new Event("load"));
        } else {
            const first = earliest();
            if (first && first[1].due <= now()) {
                const [n, t] = first;
                if (t.every) t.due = now() + t.every; else timers.delete(n);
                guarded(typeof t.fn === "function" ? t.fn : () => (0, eval)(String(t.fn)), globalThis, t.args);
            }
        }
    }
    if (queue.length || finish) return 0;
    if (lookAt && lookAt <= now()) {
        lookAt = 0;
        if (began && !filled()) host(BLANK);
    }
    const due = Math.min(earliest()?.[1].due ?? Infinity, lookAt || Infinity);
    return due < Infinity ? Math.max(0, Math.ceil(due - now())) : -1;
};
return (...a) => { try { return turn(...a); } finally { drawing.flushAll(); } };
})
