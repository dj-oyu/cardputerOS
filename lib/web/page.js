// What a page's scripts find: window, document, events and timers.  Every script of a page and
// this file share one engine without files, sockets or any other part of the system; `host` is the
// only way out, and lib/web/js.c and blood/dom.blood check whatever comes through it.
// Answers step(kind, value, x, y), which js.c's loop calls: a string is a script to run, a number
// the milliseconds until the next timer (-1: none).
((host, native, codecs, crypto, events, network, canvas, webgl, controls, state_, apis, loading) => {
"use strict";
const [INFO, NEAR, GET, SET, UNSET, NAMES, TEXT, PUT_TEXT, NEW, INSERT, REMOVE, QUERY, MATCHES, CLOSEST, HTML, PARSE,
       CLONE, BY_ID, RECT, STYLE, MARK, AT, INSIDE, RESOLVE] = Array.from({length: 24}, (_, i) => i);
const LOG = 100, NOW = 101, LOAD = 102, SAY = 105, SCROLL = 106, SCROLLED = 107, FROM = 109, BLANK = 111;
const NAME = 200, BASE = 201, MAP = 202, RUN = 203, LOST = 204, POLICY = 207;       // lib/oxide/page.rs
const ROOT = 0, SIZE = 108;
const id = Symbol("node"), listeners = Symbol("listeners"), handlers = Symbol("handlers");
const now = () => host(NOW);
// What the renderer has said is kept while it is true, each part in the record of its node (`facts`):
//   near    the nodes beside it, as NEAR counts them (undefined: not known), of the time `at`.  put() and removeNode() keep
//           them right for a single node; whatever else moves nodes begins a new time (`shape`).
//   attrs   values of attributes; `bare`: it has no others.  Only setAttribute() and removeAttribute() change any.
//   rect    its box, and `looks`, computed values: until anything changes that could matter (`edits`), at most for a turn.
// `tree` counts the changes that can bring or take a <body>, <base> and so on.
const facts = Symbol("facts");
let shape = 1, tree = 1, edits = 1;
const ODD = new Set(["html", "head", "body", "base", "title"]);
const moved = () => { shape++; tree++; edits++; };
// For the other parts of this file: what is not known to only read makes everything unknown.
const READS = new Set([INFO, NEAR, GET, NAMES, TEXT, QUERY, MATCHES, CLOSEST, HTML, CLONE, BY_ID, RECT, STYLE, MARK, AT, INSIDE, RESOLVE,
    25, 26, 30, 31,                          // canvas.blood
    32, 33, 37, 39, 41, 44, 45, 46,          // forms.blood
    NOW, 105, 106, 107, 113, 114, 115, 116, 117, 118, 120, 121, 122, 124, 160, 161, 162, 165, 166, 167, 168, 171, 172]);
// Rules that scripts have changed go to the renderer before it is asked how the page looks, and at the end of the turn (sheets.js).
let unsent = false;
const send = () => { if (unsent) { unsent = false; extra.flush(); } };
const asked = (op, ...a) => { send(); if (!READS.has(op)) moved(); return host(op, ...a); };
const drawn = (...a) => { edits++; return native(...a); };
let lookAt = 0;                            // when to look what an error has done to the page
let until = Infinity;                      // when the next timer or look is due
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
console.timeStamp = name => { host(170, 0, 0, 0, String(name)); };       // prof.c
console.assert = (ok, ...a) => { if (!ok) say(0, ["Assertion failed:", ...a]); };
for (const name of ["group", "groupEnd", "groupCollapsed", "time", "timeEnd", "table", "dir", "count"]) console[name] = () => {};

// state.js: requests, cookies, location, history, storage
const tells = new WeakSet();              // links whose load event does not come with that of the page
const loads = loading()({host, native, later: (f, ms) => timer(f, ms, false, [])});       // loads.js
const kept = state_()({host, native, say, loads, locked: r => extra.locked(() => r.body)});
let sendBeacon, complete = false;          // complete: the load event is over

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
    // fetch() with Headers, Request, Response, Blob, File and FormData; state.js has the requests.
    const base = () => document.baseURI;
    globalThis.__webTransport = {base, send: kept.send};
    network();
    sendBeacon = kept.network(base);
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
        Object.defineProperty(this, "_", {value: {stop: false, now: false, passive: false, path: []}});
    }
    initEvent(type, bubbles = false, cancelable = false) { if (!this.eventPhase) Object.assign(this, {type: String(type), bubbles: !!bubbles, cancelable: !!cancelable, defaultPrevented: false}); }
    get srcElement() { return this.target; }
    get cancelBubble() { return this._.stop; }
    set cancelBubble(v) { if (v) this._.stop = true; }
    preventDefault() { if (this.cancelable && !this._.passive) this.defaultPrevented = true; }
    stopPropagation() { this._.stop = true; }
    stopImmediatePropagation() { this._.stop = this._.now = true; }
    composedPath() { return this._.path.slice(); }
    get returnValue() { return !this.defaultPrevented; }
    set returnValue(v) { if (!v) this.preventDefault(); }
}
["NONE", "CAPTURING_PHASE", "AT_TARGET", "BUBBLING_PHASE"].forEach((k, i) => { Event[k] = Event.prototype[k] = i; });
class CustomEvent extends Event {
    constructor(type, init) { super(type, init); this.detail = init?.detail ?? null; }
    initCustomEvent(type, bubbles, cancelable, detail = null) { this.initEvent(type, bubbles, cancelable); this.detail = detail; }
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
// The renderer hears of it once, not for every listener.
function marked(target, on) {
    const f = target[facts];
    if (f.marked !== on) { f.marked = on; host(MARK, target[id], on ? 1 : 0); }
}
function mark(target) {
    if (!(target instanceof Element)) return;
    let on = false;
    for (const type of CLICKS) on ||= !!target[listeners]?.get(type)?.length || typeof target[handlers]?.get(type) === "function";
    marked(target, on);
}
const captures = o => typeof o === "object" ? !!o?.capture : !!o;
const heard = target => { const all = new Map(); Object.defineProperty(target, listeners, {value: all}); return all; };
class EventTarget {
    addEventListener(type, fn, options) {
        if (fn === null || fn === undefined) return;
        if (typeof fn !== "function" && typeof fn !== "object") throw new TypeError("A listener is a function or an object");
        if (options?.signal?.aborted) return;
        type = String(type);
        const all = this[listeners] ?? heard(this), capture = captures(options);
        const list = all.get(type), one = {fn, capture, once: !!options?.once, passive: !!options?.passive, gone: false};
        if (!list) all.set(type, [one]);
        else if (list.some(l => l.fn === fn && l.capture === capture)) return;
        else all.set(type, [...list, one]);
        if (type === "scroll") extra.watch(true);
        if (CLICKS.has(type) && this instanceof Element) marked(this, true);
        if (type.startsWith("key")) forms.listen(type);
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
        for (let i = path.length - 1; i > 0 && !event._.stop; i--) if (path[i][listeners]) fire(path[i], event, 1);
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
        event._.passive = l.passive;
        if (typeof l.fn === "function") guarded(l.fn, target, [event]);
        else guarded(e => l.fn.handleEvent(e), undefined, [event]);
        event._.passive = false;
    }
}
// What the body's attributes say for the window.
const BODY = new Set(["load", "error", "popstate", "hashchange", "scroll", "resize", "message", "focus", "blur", "unhandledrejection"]);
const evaluate = eval, FunctionOf = Function;     // the page may put others in their place
// onclick and its like: a property, or an attribute with the source.
function handler(target, type) {
    const set = target[handlers]?.get(type);
    if (set !== undefined) return set;
    if (target === globalThis && !BODY.has(type)) return null;
    const at = target === globalThis ? document.body : target;
    if (!(at instanceof Element) || (target !== globalThis && type === "load" && at === document.body)) return null;
    const source = attribute(at, "on" + type);
    if (source === null) return null;
    let made = at[handlers]?.get("attribute " + type);
    if (made?.source !== source) {
        let fn = null;
        host(POLICY, 1);
        try { fn = FunctionOf("event", source); } catch (e) { failed(e); }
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
            set(fn) { keep(this).set(type, typeof fn === "function" ? fn : null); if (CLICKS.has(type)) mark(this); if (type.startsWith("key")) forms.listen(type); if (type === "scroll") extra.watch(true); },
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
// By number, in pieces of 256.  Not a Map: with whole numbers as keys the engine's get slower the more they hold.
const known = [];
const more = {};                           // node types whose class is in apis.js
// The node n of the renderer as an object of a class.
function adopt(n, proto, type, name) {
    const node = Object.create(proto);
    node[id] = n;
    node[facts] = new Facts(name || undefined, 0, null, false);
    if (proto.nodeType !== type) Object.defineProperty(node, "nodeType", {value: type});
    (known[n >> 8] ??= [])[n & 255] = node;
    return node;
}
// What most nodes never need is in the prototype, which makes a new one cheaper.
class Facts {
    constructor(name, at, near, bare) { this.name = name; this.at = at; this.near = near; this.bare = bare; }
}
Object.assign(Facts.prototype, {attrs: null, marked: false, rectAt: 0, rect: null, looksAt: 0, looks: null, tokens: null});
const classOf = (type, name) => type === 1 ? name in tags ? tags[name] : HTMLElement : type === 3 || type === 4 ? Text : type === 8 ? Comment :
    type === 9 ? Document : type === 11 ? DocumentFragment : more[type] ?? Node;
function wrap(n) {
    if (n === null || n < 0) return null;
    let node = known[n >> 8]?.[n & 255];
    if (!node) {
        const [type, name] = host(INFO, n).split(" ");
        node = adopt(n, classOf(+type, name).prototype, +type, name);
    }
    return node;
}
function slots(n) {
    const f = n[facts];
    if (f.at !== shape) { f.at = shape; f.near = [undefined, undefined, undefined, undefined, undefined, undefined]; }
    return f.near;
}
// 0 the parent, 1 first, 2 last, 3 previous, 4 next, 5 the content of a template
function near(n, which) {
    const s = slots(n);
    let to = s[which];
    if (to !== undefined) return to;
    s[which] = to = wrap(host(NEAR, n[id], which));
    if (!to || !which || which === 5) return to;
    const t = slots(to);                   // what that says about the other one
    if (which === 1) { t[0] = n; t[3] = null; }
    else if (which === 2) { t[0] = n; t[4] = null; }
    else { t[7 - which] = n; if (s[0]) t[0] = s[0]; }
    return to;
}
// n, which has been in a tree, is not any more.
function taken(n) {
    const s = slots(n), up = s[0], before = s[3], after = s[4];
    if (!up || before === undefined || after === undefined) { moved(); return; }
    edits++;
    if (s[1] !== null || ODD.has(n.localName)) tree++;
    if (before) slots(before)[4] = after; else slots(up)[1] = after;
    if (after) slots(after)[3] = before; else slots(up)[2] = before;
    s[0] = s[3] = s[4] = null;
}
// n is in `parent` now, before `after`.
function placed(parent, n, after) {
    if (n.nodeType === 11) {
        moved();
        const s = slots(n);
        s[1] = s[2] = null;
        return;
    }
    const f = n[facts], up = parent[facts];
    if (f.at === shape && up.at === shape && f.near[0] === null && !after && up.near[2] !== undefined) {      // a new one, at the end
        const s = f.near, all = up.near, last = all[2];
        edits++;
        if (s[1] !== null || ODD.has(f.name)) tree++;
        if (last) slots(last)[4] = n; else all[1] = n;
        s[0] = parent; s[3] = last; s[4] = null;
        all[2] = n;
        return;
    }
    const was = slots(n)[0];
    if (was) taken(n); else if (was === undefined) moved();
    const s = slots(n), before = after ? slots(after)[3] : slots(parent)[2];
    edits++;
    if (before === undefined) moved();
    else {
        if (s[1] !== null || ODD.has(n.localName)) tree++;
        if (before) slots(before)[4] = n; else slots(parent)[1] = n;
    }
    const now = slots(n);
    now[0] = parent; now[3] = before; now[4] = after;
    if (after) slots(after)[3] = n; else slots(parent)[2] = n;
}
const list = text => text.split(" ", 100000).slice(0, -1).map(n => wrap(+n));
function make(type, text, svg = 0) {
    const n = host(NEW, ROOT, type, svg, text);
    if (n < 0) refuse(n === -3 ? "The page has too many nodes" : "Not a valid name", n === -3 ? "QuotaExceededError" : "InvalidCharacterError");
    let proto = type === 1 ? sure.get(text) : type === 3 ? Text.prototype : classOf(type, "").prototype;
    if (!proto) {
        const first = wrap(n);
        proto = Object.getPrototypeOf(first);
        if (first.localName === text && sure.size < 1000) sure.set(text, proto);
        const f = first[facts];
        f.at = shape;
        f.near = [null, null, null, null, null, undefined];
        f.bare = true;
        return first;
    }
    const node = Object.create(proto);
    node[id] = n;
    node[facts] = new Facts(type === 1 ? text : undefined, shape, [null, null, null, null, null, undefined], true);
    if (type !== 1 && type !== 3 && proto.nodeType !== type) Object.defineProperty(node, "nodeType", {value: type});
    (known[n >> 8] ??= [])[n & 255] = node;
    return node;
}
const sure = new Map();                    // names that the renderer has given back as they were, and their prototypes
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
const PICTURES = new Set(["canvas", "img"]);
function attributeSet(e, name, oldValue, value) {
    if (watchers.size) watched(e, "attributes", {attributeName: name, oldValue});
    if (e[ready]) changedAttribute(e, name, oldValue, value);
    if (PICTURES.has(e[facts].name)) drawing.changed(e, name);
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
    const around = watchers.size && nodes.length ? {previousSibling: nodes[0].previousSibling, nextSibling: nodes.at(-1).nextSibling} : null;
    act();
    if (around && parent) watched(parent, "childList", {removedNodes: nodes, ...around});
    for (const e of gone) if (e.disconnectedCallback) guarded(e.disconnectedCallback, e, []);
}
const removeNode = n => { const p = n.parentNode; if (p) without(p, [n], () => { host(REMOVE, n[id]); taken(n); }); };

function put(parent, node, before) {
    if (!(node instanceof Node)) throw new TypeError("not a Node");
    if (before === node) before = node.nextSibling;
    const fresh = scriptsMade ? scriptsIn(node) : [];
    const told = watchers.size || custom.size ? node.nodeType === 11 ? node.childNodes : [node] : null;
    if (told && node.nodeType !== 11 && parent.nodeType !== 3 && parent.nodeType !== 8 && !node.contains(parent) && (!before || before.parentNode === parent)) removeNode(node);
    if (host(INSERT, parent[id], node[id], before ? before[id] : -1) < 0)
        refuse("The node cannot go there", before && before.parentNode !== parent ? "NotFoundError" : "HierarchyRequestError");
    placed(parent, node, before ?? null);
    if (told?.length) {
        if (watchers.size) watched(parent, "childList", {addedNodes: told, nextSibling: before ?? null});
        if (parent.isConnected) arrived(told);
    }
    if (fresh.length && parent.isConnected) enqueue(fresh, true);
    // The renderer takes the sheet when it lays the page out.
    if (node[facts].name === "link" && node.href && node.isConnected) {
        tells.add(node);
        const end = ok => { node.dispatchEvent(new Event(ok ? "load" : "error")); };
        if (!node.relList.contains("stylesheet") || loads.want(4, node.href, false, end) <= 0) setTimeout(end, 50, true);
    }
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
    get textContent() { return this.nodeType === 9 ? null : host(TEXT, this[id]); }
    set textContent(v) {
        v = v === null || v === undefined ? "" : String(v);
        const act = () => {
            const text = host(PUT_TEXT, this[id], 0, 0, v);
            if (this.nodeType === 3 || this.nodeType === 8) { edits++; return; }
            let s = slots(this);
            const only = s[1];
            // One child, or the text from here that nobody has asked for: nothing else has to be forgotten.
            const was = only ? only === s[2] && only : only === undefined && s[2] === undefined && s[6] > 0 && (known[s[6] >> 8]?.[s[6] & 255] ?? 0);
            if (was || was === 0) {
                if (was) { const c = slots(was); c[0] = c[3] = c[4] = null; }
                tree++; edits++;
            } else if (only !== null) { moved(); s = slots(this); } else edits++;
            s[1] = s[2] = v ? undefined : null;
            s[6] = Math.max(0, text);
        };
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
    hasChildNodes() { return this.firstChild !== null; }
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
        const r = host(CLONE, this[id], deep ? 1 : 0), n = r & 0xFFFFFF;
        if (r < 0) refuse("The page has too many nodes", "QuotaExceededError");
        if (r !== n) scriptsMade++;
        return adopt(n, classOf(this.nodeType, this.localName).prototype, this.nodeType, this.localName);
    }
    isSameNode(n) { return this === n; }
}

// The type is the class's; adopt() gives a node of another one its own.
const typed = (C, type) => Object.defineProperty(C.prototype, "nodeType", {value: type});
typed(Node, 0);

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
}
class Text extends CharacterData { constructor(s = "") { return make(3, String(s)); } }
class Comment extends CharacterData { constructor(s = "") { return make(8, String(s)); } }
typed(Text, 3);
typed(Comment, 8);
class DocumentFragment extends Node {
    constructor() { return make(11, ""); }
    getElementById(name) { return wrap(host(BY_ID, this[id], 0, 0, String(name))); }
}
typed(DocumentFragment, 11);

function parsed(context, markup, run = false) {
    const n = host(PARSE, context[id], 0, 0, String(markup));
    if (n < 0) refuse("The page has too many nodes", "QuotaExceededError");
    const f = wrap(n);
    for (const s of select(f, "script", false)) if (run) scriptsMade++; else started.add(s);       // these never run
    return f;
}
// Names of attributes are lower case, except in SVG: viewBox.
const names = new Map();                   // true: safe to keep a value under it; "low": and lower case already
function kindOfName(name) {
    let k = names.get(name);
    if (k === undefined && typeof name === "string") {
        k = /^[a-z][a-z0-9_.-]*$/.test(name) ? "low" : /^[\w.-]+$/.test(name);
        if (names.size < 2000 && name.length < 100) names.set(name, k);
    }
    return k;
}
function attribute(e, name) {
    const f = e[facts];
    let v = f.attrs?.get(name);
    if (v !== undefined) return v;
    if (!kindOfName(name)) return host(GET, e[id], 0, 0, name);
    if (f.bare) return null;
    v = host(GET, e[id], 0, 0, name);
    if (v === null || v.length <= 4096) (f.attrs ??= new Map()).set(name, v);
    return v;
}
// An attribute has changed: null, it is gone.
function noted(e, name, v) {
    const f = e[facts];
    edits++;
    if (f.name === "base") tree++;
    if (!kindOfName(name)) { f.attrs = null; f.bare = false; }           // the renderer may know it by another name
    else if (v === null || (v.length <= 4096 && v.isWellFormed())) (f.attrs ??= new Map()).set(name, v);
    else { f.attrs?.delete(name); f.bare = false; }
}
const caseOf = (e, name) => { if (kindOfName(name) === "low") return name; const low = String(name).toLowerCase(); return low !== name && e instanceof SVGElement ? String(name) : low; };
class Element extends Node {
    get localName() { return this[facts].name; }
    get tagName() { return this.localName.toUpperCase(); }
    get id() { return this.getAttribute("id") ?? ""; }
    set id(v) { this.setAttribute("id", v); }
    get className() { return this.getAttribute("class") ?? ""; }
    set className(v) { this.setAttribute("class", v); }
    get classList() { return this[facts].tokens ??= tokens(this); }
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
    getAttribute(name) {
        if (names.get(name) === "low") {                 // attribute() without its calls, each of which costs over 1 us
            const f = this[facts], v = f.attrs?.get(name);
            if (v !== undefined) return v;
            if (f.bare) return null;
        }
        return attribute(this, caseOf(this, name));
    }
    setAttribute(name, value) {
        if (names.get(name) === "low" && !watchers.size && !custom.size) {               // nobody asks what it was
            const f = this[facts];
            host(SET, this[id], 0, 0, name, value = String(value));
            edits++;
            if (value.length <= 4096 && value.isWellFormed()) (f.attrs ??= new Map()).set(name, value);
            else { f.attrs?.delete(name); f.bare = false; }
            if (f.name === "base") tree++;
            else if (PICTURES.has(f.name)) drawing.changed(this, name);
            return;
        }
        name = caseOf(this, name);
        if (!kindOfName(name) && (!name || /[\s"'>/=]/.test(name))) refuse("Not a valid attribute name", "InvalidCharacterError");
        const old = watchers.size || this[ready] ? this.getAttribute(name) : null;
        host(SET, this[id], 0, 0, name, value = String(value));
        noted(this, name, value);
        attributeSet(this, name, old, value);
    }
    removeAttribute(name) {
        name = caseOf(this, name);
        const old = watchers.size || this[ready] ? this.getAttribute(name) : null;
        host(UNSET, this[id], 0, 0, name);
        noted(this, name, null);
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
    getBoundingClientRect() {
        const r = boxOf(this);
        return extra.rect(r[0] - scrollX, r[1] - scrollY, r[2], r[3]);
    }
    get offsetWidth() { return Math.round(boxOf(this)[2]); }
    get offsetHeight() { return Math.round(boxOf(this)[3]); }
    get clientWidth() { return this.offsetWidth; }
    get clientHeight() { return this.offsetHeight; }
    scrollIntoView() { host(SCROLL, Math.max(0, Math.round(this.getBoundingClientRect().top + scrollY))); }
}
typed(Element, 1);
// Its place on the page, x y width height.
const NO_BOX = [0, 0, 0, 0];
function boxOf(e) {
    const f = e[facts];
    if (f.rectAt !== edits) { send(); const r = host(RECT, e[id]); f.rect = r ? r.split(" ").map(Number) : NO_BOX; f.rectAt = edits; }
    return f.rect;
}
function computed(e, name) {
    const f = e[facts];
    if (f.looksAt !== edits) { f.looks = new Map(); f.looksAt = edits; }
    let v = f.looks.get(name);
    if (v === undefined) { send(); v = host(STYLE, e[id], 0, 0, name); if (f.looks.size < 500) f.looks.set(name, v); }
    return v;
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
    showPopover() {}
    hidePopover() {}
    togglePopover() { return false; }
}
// The renderer does not say what is SVG: elements that only SVG has are told by name.
class SVGElement extends Element { get tagName() { return this.localName; } }
for (const k of ["style", "dataset"])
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
for (const name of ["title", "lang", "type", "name", "rel", "alt", "value", "placeholder", "media"])
    Object.defineProperty(HTMLElement.prototype, name, {configurable: true, enumerable: true,
        get() { return this.getAttribute(name) ?? ""; }, set(v) { this.setAttribute(name, v); }});
for (const name of ["hidden", "disabled", "checked", "open", "async", "defer", "required", "readonly"])
    Object.defineProperty(HTMLElement.prototype, name, {configurable: true, enumerable: true,
        get() { return this.hasAttribute(name); }, set(v) { this.toggleAttribute(name, !!v); }});
for (const name of ["href", "src"])
    Object.defineProperty(HTMLElement.prototype, name, {configurable: true, enumerable: true,
        get() { const v = this.getAttribute(name); return v === null ? "" : addressOf(v); },
        set(v) { this.setAttribute(name, v); }});
const addresses = new Map();
function addressOf(v) {
    const base = document.baseURI, key = base + "\n" + v;
    let to = addresses.get(key);
    if (to !== undefined) return to;
    try { to = new URL(v, base).href; } catch { to = v; }
    if (addresses.size >= 500) addresses.clear();
    if (key.length < 2000) addresses.set(key, to);
    return to;
}
const tags = {__proto__: null};
const tag = (name, C) => { tags[name] = C; };
class HTMLTemplateElement extends HTMLElement { get content() { return near(this, 5); } }
tag("template", HTMLTemplateElement);
class HTMLScriptElement extends HTMLElement { get text() { return this.textContent; } set text(v) { this.textContent = v; }
    get noModule() { return this.hasAttribute("nomodule"); }
    set noModule(v) { this.toggleAttribute("nomodule", !!v); }
    static supports(type) { return ["classic", "module", "importmap"].includes(type); }
    // One that a script made is, until it says otherwise.
    get async() { return this.hasAttribute("async") || !(inOrder.has(this) || (started.has(this) && !loose.has(this))); }
    set async(v) { this.toggleAttribute("async", !!v); if (v) inOrder.delete(this); else inOrder.add(this); }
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
    let text = "", list = [];              // what read() has made of the attribute; nobody changes that array
    const read = () => {
        const now = e.getAttribute("class") ?? "";
        if (now !== text) { list = now.split(/\s+/).filter(Boolean); text = now; }
        return list;
    };
    const write = v => { const s = [...new Set(v)].join(" "); if (s !== e.getAttribute("class")) e.setAttribute("class", s); };
    return {
        add(...v) { write([...read(), ...v.map(String)]); },
        remove(...v) { if (e.hasAttribute("class")) write(read().filter(c => !v.includes(c))); },
        toggle(c, on = !read().includes(c)) { if (on) this.add(c); else this.remove(c); return !!on; },
        replace(a, b) { const v = [...read()], i = v.indexOf(a); if (i < 0) return false; v[i] = b; write(v); return true; },
        contains: c => read().includes(c),
        item: i => read()[i] ?? null,
        get length() { return read().length; },
        get value() { return read().join(" "); },
        toString: () => read().join(" "),
        forEach: (fn, self) => read().forEach(fn, self),
        [Symbol.iterator]: () => read()[Symbol.iterator](),
    };
}
const dashes = new Map();
const dashed = k => {
    let d = dashes.get(k);
    if (d === undefined) {
        d = k.startsWith("--") ? k : k === "cssFloat" ? "float" : k.replace(/[A-Z]/g, c => "-" + c.toLowerCase());
        if (dashes.size < 1000 && k.length < 100) dashes.set(k, d);
    }
    return d;
};
// "a: b; c: url(x;y)" as pairs; semicolons in brackets and strings stay.
function pairs(text) {
    const out = [];
    for (const part of text.match(/(?:[^;"'(]|"[^"]*"|'[^']*'|\([^)]*\)|["'(])+/g) ?? []) {
        const at = part.indexOf(":");
        if (at > 0) out.push([(k => k.startsWith("--") ? k : k.toLowerCase())(part.slice(0, at).trim()), part.slice(at + 1).trim()]);
    }
    return out;
}
const styles = new WeakMap();
/** `e`: an element, or what has an attribute "style" like one: a rule of a sheet. */
function declarations(e, parentRule = null) {
    if (styles.has(e)) return styles.get(e);
    let text = "", list = [];              // as in tokens()
    const read = () => {
        const now = e.getAttribute("style") ?? "";
        if (now !== text) { list = pairs(now); text = now; }
        return list;
    };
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
        getPropertyPriority: k => /!\s*important$/i.test(read().findLast(p => p[0] === dashed(String(k)))?.[1]) ? "important" : "",
        item: i => read()[i]?.[0] ?? "",
        parentRule,
        removeProperty(k) { const old = get(k = dashed(String(k))); set(k, ""); return old; },
    };
    const all = new Proxy(own, {
        get: (_, k) => typeof k === "symbol" || k in own ? own[k] : k === "cssText" ? e.getAttribute("style") ?? "" :
            k === "length" ? read().length : k >= "0" && k < ":" ? read()[k]?.[0] : get(dashed(k)),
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
// The first element of a document with one of these names; those of the page are remembered.
const first = new Map();
let firstAt = 0, base = "", baseAt = 0, baseFor = "";
function the(d, selector) {
    if (d[id] !== ROOT) return select(d, selector, true)[0] ?? null;
    if (firstAt !== tree) { first.clear(); firstAt = tree; }
    let e = first.get(selector);
    if (e === undefined) first.set(selector, e = select(d, selector, true)[0] ?? null);
    return e;
}
class Document extends Node {
    get documentElement() { return this.firstElementChild; }
    get head() { return the(this, "head"); }
    get body() { return the(this, "body"); }
    get title() { return the(this, "title")?.textContent.trim() ?? ""; }
    set title(v) {
        let t = the(this, "title");
        if (!t) { t = make(1, "title"); (this.head ?? this.documentElement).appendChild(t); }
        t.textContent = v;
    }
    get URL() { return kept.address(); }
    get documentURI() { return this.URL; }
    get baseURI() {
        const own = this[id] === ROOT, url = this.URL;
        if (own && baseAt === tree && baseFor === url) return base;
        const b = the(this, "base[href]");
        let to = url;
        if (b) try { to = new URL(b.getAttribute("href"), url).href; } catch {}
        if (own) { base = to; baseAt = tree; baseFor = url; }
        return to;
    }
    get location() { return location; }
    get domain() { return location.hostname; }
    set location(v) { location.href = v; }
    get readyState() { return state; }
    get currentScript() { return current; }
    get defaultView() { return globalThis; }
    get cookie() { return kept.cookies(); }
    set cookie(v) { kept.cookie(v); }
    get referrer() { return kept.referrer(); }
    get characterSet() { return "UTF-8"; }
    get compatMode() { return "CSS1Compat"; }
    get hidden() { return false; }
    get visibilityState() { return "visible"; }
    get forms() { return this.querySelectorAll("form"); }
    get images() { return this.querySelectorAll("img"); }
    get links() { return this.querySelectorAll("a[href]"); }
    get scripts() { return this.querySelectorAll("script"); }
    getElementById(name) { return wrap(host(BY_ID, this[id], 0, 0, String(name))); }
    getElementsByName(name) { return this.querySelectorAll(`[name="${CSS.escape(String(name))}"]`); }
    createElement(name) {
        if (sure.has(name) && name !== "script" && !custom.size) return make(1, name);
        if (kindOfName(name) !== "low") name = String(name).toLowerCase();
        if (kindOfName(name) !== "low" && !/^[a-z][^\s/>\0]*$/.test(name)) refuse("Not a valid name", "InvalidCharacterError");
        if (name === "script") scriptsMade++;
        const e = make(1, name);
        if (custom.has(name)) upgrade(e);
        return e;
    }
    createElementNS(ns, name) { return ns === "http://www.w3.org/2000/svg" ? make(1, String(name), 1) : this.createElement(name); }
    createTextNode(s) { return make(3, String(s)); }
    createComment(s) { return make(8, String(s)); }
    createDocumentFragment() { return make(11, ""); }
    createEvent(kind) {
        const C = {event: Event, events: Event, htmlevents: Event, customevent: CustomEvent, uievent: UIEvent, uievents: UIEvent, mouseevent: MouseEvent, mouseevents: MouseEvent}[String(kind).toLowerCase()];
        if (!C) refuse("Not a kind of event", "NotSupportedError");
        return new C("");
    }
    importNode(n, deep) { return n.cloneNode(deep); }
    elementFromPoint(x, y) { return wrap(host(AT, ROOT, (x + scrollX) | 0, (y + scrollY) | 0)); }
    hasFocus() { return true; }
}
typed(Document, 9);
Object.assign(Document.prototype, parent);
Object.defineProperties(Document.prototype, parentGetters);
handlerProperties(Document.prototype);

// ---- the window ----
const {location, go, History, history, Storage, localStorage, sessionStorage, follow: go_to, travelled} = kept.pages({
    base: () => document.baseURI, loaded: () => complete, emit: (C, type, init) => globalThis.dispatchEvent(new events2[C](type, init))});
Object.defineProperty(globalThis, "location", {enumerable: true, get: () => location, set: go});
for (const [k, f] of Object.entries(Object.getOwnPropertyDescriptors(EventTarget.prototype)))
    if (k !== "constructor") Object.defineProperty(globalThis, k, {...f, value: (...a) => f.value.apply(globalThis, a)});
handlerProperties(globalThis);
handlerProperties(globalThis, ["popstate", "hashchange"]);
const define = (name, value) => Object.defineProperty(globalThis, name, {value, writable: true, configurable: true});
for (const C of [DOMException, Event, CustomEvent, UIEvent, MouseEvent, PointerEvent, EventTarget, Node, Element, HTMLElement, CharacterData,
                 Text, Comment, Document, DocumentFragment, HTMLTemplateElement, HTMLScriptElement, HTMLLinkElement, Storage, History, SVGElement, SVGSVGElement, SVGAElement,
                 ...Object.values(plain), ShadowRoot, ...Object.values(events2)]) define(C.name, C);
for (const name of ["NodeList", "HTMLCollection"])                   // they are arrays here
    define(name, class { static [Symbol.hasInstance](v) { return Array.isArray(v); } });
define("NodeFilter", {SHOW_ALL: 0xffffffff, SHOW_ELEMENT: 1, SHOW_ATTRIBUTE: 2, SHOW_TEXT: 4, SHOW_CDATA_SECTION: 8, SHOW_PROCESSING_INSTRUCTION: 64, SHOW_COMMENT: 128,
                      SHOW_DOCUMENT: 256, SHOW_DOCUMENT_TYPE: 512, SHOW_DOCUMENT_FRAGMENT: 1024, FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3});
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
define("postMessage", (data, to, list) => {
    const {copy, ports} = extra.carried(data, list ?? (typeof to === "object" ? to?.transfer : undefined));
    setTimeout(() => globalThis.dispatchEvent(new events2.MessageEvent("message", {data: copy, ports, origin: location.origin, source: globalThis})), 0);
});
class MessagePort extends EventTarget {
    other = null;
    postMessage(data, list) {
        const to = this.other, {copy, ports} = extra.carried(data, Array.isArray(list) ? list : list?.transfer);
        if (to) setTimeout(() => { if (to.other) to.dispatchEvent(new events2.MessageEvent("message", {data: copy, ports})); }, 0);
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
const drawing = canvas()({host: asked, native: drawn, id, refuse, define, webgl: webgl(),
    computed: (e, name) => computed(e, name) || "black",
    later(act, e) {
        const url = e.src;
        const go = () => {
            const other = e.src !== url;           // then the later one of these says so
            if (n && (other || drawing.has(e))) loads.drop(n);
            if (other) return;
            const type = act();
            if (!type) return;
            drawing.arrived(e);
            e.dispatchEvent(new Event(type));
        };
        const n = /^https?:/i.test(url) && !drawing.has(e) ? loads.want(3, url, true, go) : 0;
        if (n <= 0) setTimeout(go, 0);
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
                     cookieEnabled: kept.enabled(), sendBeacon, maxTouchPoints: 0, hardwareConcurrency: 1});
// The screen is what the page has room for: on a monitor that changes with the window (event 7).
const sized = (o, names, which) => { for (const k of names.split(" ")) Object.defineProperty(o, k, {configurable: true, enumerable: true, get: () => host(SIZE, which),
    set(value) { Object.defineProperty(o, k, {value, configurable: true, enumerable: true, writable: true}); }}); };
define("screen", {colorDepth: 16});
sized(screen, "width availWidth", 0);
sized(screen, "height availHeight", 1);
sized(globalThis, "innerWidth outerWidth", 0);
sized(globalThis, "innerHeight outerHeight", 1);
globalThis.devicePixelRatio = 1;
for (const k of ["scrollY", "pageYOffset"]) Object.defineProperty(globalThis, k, {get: () => host(SCROLLED)});
for (const k of ["scrollX", "pageXOffset"]) Object.defineProperty(globalThis, k, {get: () => host(SCROLLED, 1)});
const start = now();
define("localStorage", localStorage);
define("sessionStorage", sessionStorage);
define("history", history);
define("alert", v => { host(SAY, 0, 0, 0, show(v ?? "")); });
define("confirm", v => { alert(v); return false; });
define("prompt", v => { alert(v); return null; });
define("scrollTo", (x, y) => {
    if (typeof x === "object") { y = x?.top ?? scrollY; x = x?.left ?? scrollX; }
    host(SCROLL, Math.max(0, y | 0), Math.max(0, x | 0) + 1);
});
define("scroll", scrollTo);
define("scrollBy", (x, y) => {
    if (typeof x === "object") { y = x?.top; x = x?.left; }
    scrollTo(scrollX + (x | 0), scrollY + (y | 0));
});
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
            const r = await fetch(url, {method, headers: this.#headers, signal: stop.signal, body: /^(GET|HEAD)$/.test(method) ? null : body,
                                       credentials: this.withCredentials ? "include" : "same-origin"});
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
    const read = k => computed(e, dashed(String(k)));
    return new Proxy({getPropertyValue: read}, {get: (o, k) => typeof k === "symbol" ? undefined : k in o ? o[k] : read(k)});
});
// forms.js: controls, the focus, keys and submitting
const forms = controls()({host: asked, id, wrap, refuse, define, plain, tags, handlerProperties, follow, events: events2, Event, MouseEvent,
                          Element, HTMLElement, SVGElement, Document});
const settled = Promise.resolve();
define("queueMicrotask", fn => {
    if (typeof fn !== "function") throw new TypeError("not a function");
    settled.then(() => guarded(fn, undefined, []));
});

// ---- apis.js: ranges, other documents, streams, observers and more ----
const extra = apis()({host: asked, id, computed, styleOf: declarations, at: () => edits, changed() { unsent = true; edits++; }, HTMLLinkElement, boxed: e => boxOf(e) !== NO_BOX, refuse, define, guarded, wrap, adopt, make, more, parsed, select, start, ready, MessagePort, watchers, events: events2, listeners, plain, handlerProperties,
    classes: {Node, Element, HTMLElement, SVGElement, CharacterData, Text, Document, DocumentFragment, ShadowRoot, EventTarget, Event},
    scripts: {
        never(s) { started.add(s); },
        // Before those that wait.
        soon(all) { queue.unshift(...all.filter(s => s.hasAttribute("src") || s.textContent)); unseen = true; },
        // The script that the reading of the page waits for.
        reading: () => state === "loading" && current && !deferred(current) && !(loose.has(current) && current.hasAttribute("src")) ? current : null,
    }});

// ---- timers: at most 60 calls a second each ----
const timers = new Map();
let nextTimer = 1;
function timer(fn, ms, every, args, from = now()) {
    if (timers.size >= 10000) refuse("Too many timers", "QuotaExceededError");
    ms = Math.min(Math.max(+ms || 0, 0), 0x7fffffff);
    timers.set(nextTimer, {fn, args, due: from + ms, every: every ? Math.max(ms, 16) : 0});
    return nextTimer++;
}
define("setTimeout", (fn, ms, ...a) => timer(fn, ms, false, a));
define("setInterval", (fn, ms, ...a) => timer(fn, ms, true, a));
define("clearTimeout", n => { timers.delete(n); });
define("clearInterval", clearTimeout);
// 16 ms after the last frame began, not after it ended; 4 ms at least are for the others.
let frameAt = -Infinity;
define("requestAnimationFrame", fn => {
    const at = now();
    const n = timer(() => {
        const t = now();
        if (t - frameAt >= 15) frameAt = t;     // else another one of the same frame
        fn(performance.now());
    }, Math.max(4, frameAt + 16 - at), false, [], at);
    timers.get(n).late = 4;                     // of the 16 ms nothing goes: js.c, go_ahead()
    return n;
});
define("cancelAnimationFrame", clearTimeout);
define("requestIdleCallback", (fn, {timeout = 0} = {}) => {
    const asked = now(), ms = timeout > 0 ? Math.min(timeout, 50) : 50;
    return timer(() => {
        // Until another timer is due, but not longer than a person takes for at once.
        const end = Math.min(now() + 50, earliest()?.[1].due ?? Infinity);
        fn({didTimeout: timeout > 0 && now() - asked >= timeout, timeRemaining: () => Math.max(0, end - now())});
    }, ms, false, []);
});
define("cancelIdleCallback", clearTimeout);
function earliest() {
    let first = null;
    for (const [n, t] of timers) if (!first || t.due < first[1].due) first = [n, t];
    return first;
}

// ---- scripts ----
// Those of the page run once it is complete: the ones that a browser runs while it reads, then `defer`
// and modules, then `async`, these as they come.  A script that waits for its file holds up those behind it in its
// lane; timers and events go on.  Those that scripts add run as they come, or among themselves in order (async = false).
const started = new Set(), queue = [], loose = new Set(), inOrder = new WeakSet();
const files = new WeakMap();               // script -> {ready}: is its file here, or known not to come?
let scriptsMade = 0, finish = null, read = false, loaded = false, unseen = true;
const scriptsIn = n => n.localName === "script" ? [n] : n[facts].at === shape && n[facts].near[1] === null ? [] : n.nodeType === 1 || n.nodeType === 11 ? select(n, "script", false) : [];
function enqueue(all, added = false) {
    for (const s of all) if (!started.has(s) && (s.hasAttribute("src") || s.textContent)) {
        started.add(s);
        if (added) loose.add(s);
        queue.push(s);
        unseen = true;
    }
}
const PAGE = 0, ASYNC = 1, LOOSE = 2, ORDERED = 3;
const lane = s => !loose.has(s) ? deferred(s) === 2 ? ASYNC : PAGE : inOrder.has(s) && s.hasAttribute("src") && !s.hasAttribute("async") ? ORDERED : LOOSE;
function prepare(s) {
    if (files.has(s)) return;
    const f = {ready: true}, kind = kindOf(s), from = s.hasAttribute("src"), there = () => { f.ready = true; };
    files.set(s, f);
    if (kind === "classic" && from && s.src && !s.noModule) {
        f.ready = loads.want(0, s.src, false, there) <= 0;
    } else if (kind === "module" && (!from || s.src)) {
        f.ready = false;
        loads.graph(s.src, from ? null : s.textContent, document.baseURI, there);
    }
}
/** The place in the queue of the script to run now, or -1. */
function runnable() {
    if (unseen) {
        unseen = false;
        host(BASE, 0, 0, 0, document.baseURI);
        for (const s of queue) {
            // What a map changes is looked up after it.
            if (kindOf(s) === "importmap") { files.set(s, {ready: true}); unseen = true; break; }
            prepare(s);
        }
    }
    const held = [false, false, false, false];
    for (let i = 0; i < queue.length; i++) {
        const l = lane(queue[i]);
        if (held[l] || (l === ASYNC && held[PAGE])) continue;
        if (files.get(queue[i])?.ready) return i;
        if (l === PAGE || l === ORDERED) held[l] = true;
    }
    return -1;
}
function deferred(s) {
    const module = kindOf(s) === "module";
    if (!module && !s.hasAttribute("src")) return 0;
    return s.hasAttribute("async") ? 2 : module || s.defer ? 1 : 0;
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
// <meta http-equiv=Content-Security-Policy> in <head> holds for what comes after it.  Before `s` runs, or without one once the
// page is read to its end: has one come into force that changes something?  Then the engine has to hear of it first.
const policies = [...document.head?.querySelectorAll("meta[http-equiv]") ?? []].filter(m => /^\s*content-security-policy\s*$/i.test(m.getAttribute("http-equiv")));
function restricted(s) {
    const early = s && lane(s) === PAGE && !deferred(s);
    let news = false;
    while (policies.length && (!early || policies[0].compareDocumentPosition(s) & 4))
        if (host(POLICY, 0, 0, 0, policies.shift().getAttribute("content") ?? "")) news = true;
    return news;
}
// The source of the next one; undefined after one that ran here; null for none that could run now.
function nextScript() {
    for (let i; (i = runnable()) >= 0;) {
        if (restricted(queue[i])) return undefined;
        const [s] = queue.splice(i, 1);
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
        finish = () => { extra.written(); current = null; if (from) s.dispatchEvent(new Event("load")); };
        return source;
    }
    return policies.length && !queue.some(s => lane(s) === PAGE && !deferred(s)) && restricted() ? undefined : null;
}

// A press of the user; `key`: on the link or control that the app has chosen.
function press(target, x, y, key) {
    // What happens in a frame is none of the page's business; here it opens (blood/frames.blood).
    if (target.localName === "iframe") {
        if (!/^https?:/i.test(target.src) || target.hasAttribute("srcdoc")) return;
        let about = "";
        try { about = new URL(decodeURIComponent(target.getAttribute("data-content") ?? "")).href; } catch {}
        go_to(/^https?:/.test(about) ? about : target.src);
        return;
    }
    const init = {bubbles: true, cancelable: true, composed: true, clientX: x, clientY: y, detail: 1};
    const user = (C, type) => Object.assign(new C(type, init), {isTrusted: true});
    target.dispatchEvent(user(PointerEvent, "pointerdown"));
    if (target.dispatchEvent(user(MouseEvent, "mousedown"))) forms.pointed(target, x, y, key);
    target.dispatchEvent(user(PointerEvent, "pointerup"));
    target.dispatchEvent(user(MouseEvent, "mouseup"));
    forms.press(target, user(MouseEvent, "click"));
}
// What a click on a link or <summary> does; the rest is in forms.js.
function follow(target) {
    const e = target.nodeType === 1 ? target.closest("a[href], summary") : null;
    if (e?.localName === "a") {
        if (!/^\s*javascript:/i.test(e.getAttribute("href"))) go_to(e.href);
    } else if (e?.localName === "summary") {
        const d = e.parentElement;
        if (d?.localName === "details") { d.toggleAttribute("open"); d.dispatchEvent(new Event("toggle")); }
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
    edits++;
    if (kind === 2) {
        failed(value);
    } else if (kind === 1) {
        const target = value >= 0 ? wrap(value) : wrap(asked(AT, ROOT, x + scrollX, y + scrollY));
        if (target) press(target, x, y, value >= 0);
    } else if (kind === 140) {
        travelled();
    } else if (kind === 180) {
        loads.told(value, !!x);
    } else if (kind === 7) {
        extra.resized();
    } else if (kind > 2) {
        forms.event(kind, value, x, y);
    } else {
        if (finish) { const f = finish; finish = null; f(); }
        const source = nextScript();
        if (typeof source === "string") return source;
        if (source === undefined) return 0;
        if (!read && !queue.some(s => lane(s) === PAGE)) {
            read = true;
            state = "interactive";
            document.dispatchEvent(new Event("DOMContentLoaded", {bubbles: true}));
        }
        if (read && !loaded && !queue.length) {
            loaded = true;
            // Sheets that are there but wait for this: <link media=print onload="this.media='all'">
            for (const e of document.querySelectorAll("link[onload]")) if (e.href && !tells.has(e)) e.dispatchEvent(new Event("load"));
            state = "complete";
            globalThis.dispatchEvent(new Event("load"));
            forms.loaded();
            complete = true;
            host(170, 0, 0, 0, "load");
        } else {
            const first = earliest();
            if (first && first[1].due - (value ? first[1].late ?? 0 : 0) <= now()) {
                const [n, t] = first;
                if (t.every) t.due = now() + t.every; else timers.delete(n);
                if (typeof t.fn === "function") guarded(t.fn, globalThis, t.args);
                else if (host(POLICY, 2)) say(1, ["A timer with a text: the Content-Security-Policy of this page does not allow it"]);
                else guarded(() => evaluate(String(t.fn)), globalThis, t.args);
            }
        }
    }
    if (finish || runnable() >= 0 || (!loaded && !queue.length)) return 0;
    if (lookAt && lookAt <= now()) {
        lookAt = 0;
        if (began && !filled()) host(BLANK);
    }
    until = Math.min(extra.look(), earliest()?.[1].due ?? Infinity, lookAt || Infinity);
    return until < Infinity ? 1 : -1;
};
return (...a) => {
    let wait = 0;
    try { wait = turn(...a); } finally { send(); drawing.flushAll(); edits++; }
    // Only now: drawing takes a good part of a frame.
    return wait > 0 ? Math.max(0, Math.ceil(until - now())) : wait;
};
})
