// The rarer things of the window: performance entries, tasks, channels, animations, element internals, pictures
// off the page, and what answers "denied" here.  apis.js compiles this at the first use of one of them.
(env => {
"use strict";
const {host, id, refuse, define, guarded, make, events, plain, handlerProperties, carried, now, start, token, ready, classes: {EventTarget, Event, HTMLElement, Element, SVGElement, ShadowRoot}} = env;
const STYLE = 19;
const illegal = t => { if (t !== token) throw new TypeError("Illegal constructor"); };
const text = v => { if (typeof v === "symbol") throw new TypeError("A symbol is no text"); return String(v); };
const listed = (proto, names) => { for (const k of names.split(" ")) Object.defineProperty(proto, k, {...Object.getOwnPropertyDescriptor(proto, k), enumerable: true}); };
const time = () => now() - start;

// ---- performance: what the page itself measures ----
const KEPT = 1000;                                 // entries; the oldest go
let entries = [];
class PerformanceEntry {
    constructor(t, name, startTime, duration) { illegal(t); Object.assign(this, {name, startTime, duration}); }
    get entryType() { return ""; }
    toJSON() { return {name: this.name, entryType: this.entryType, startTime: this.startTime, duration: this.duration, detail: this.detail}; }
}
class PerformanceMark extends PerformanceEntry {
    constructor(name, {startTime, detail} = {}) {
        if (startTime !== undefined && !(+startTime >= 0)) throw new TypeError("startTime cannot be negative");
        super(token, text(name), startTime === undefined ? time() : +startTime, 0);
        this.detail = detail === undefined || detail === null ? null : structuredClone(detail);
    }
    get entryType() { return "mark"; }
}
class PerformanceMeasure extends PerformanceEntry {
    constructor(t, name, from, to, detail) { super(t, name, from, to - from); this.detail = detail === undefined || detail === null ? null : structuredClone(detail); }
    get entryType() { return "measure"; }
}
const record = e => { entries.push(e); if (entries.length > KEPT) entries.shift(); return e; };
const at = v => {
    if (typeof v === "number") { if (!(v >= 0)) throw new TypeError("A time cannot be negative"); return v; }
    const e = entries.findLast(e => e.entryType === "mark" && e.name === String(v));
    if (e) return e.startTime;
    if (v === "navigationStart") return 0;
    return refuse(`The mark '${String(v).slice(0, 60)}' does not exist.`, "SyntaxError");
};
const sorted = list => list.map((e, i) => [e, i]).sort((a, b) => a[0].startTime - b[0].startTime || a[1] - b[1]).map(x => x[0]);
const clear = (type, name) => { entries = entries.filter(e => e.entryType !== type || (name !== undefined && e.name !== String(name))); };
const timeline = {
    mark: (name, options) => record(new PerformanceMark(name, options)),
    measure(name, a, b) {
        name = text(name);
        let from = 0, to, detail;
        if (typeof a === "object" && a !== null) {
            const {start, end, duration} = a;
            if (b !== undefined || (start !== undefined && end !== undefined && duration !== undefined)) throw new TypeError("Start, end and duration exclude each other");
            if (start === undefined && end === undefined && (duration !== undefined || a.detail !== undefined)) throw new TypeError("There is no start and no end");
            to = end !== undefined ? at(end) : start !== undefined && duration !== undefined ? at(start) + at(+duration) : time();
            from = start !== undefined ? at(start) : duration !== undefined ? to - +duration : 0;
            detail = a.detail;
        } else {
            to = b === undefined ? time() : at(b);
            if (a !== undefined) from = at(a);
        }
        return record(new PerformanceMeasure(token, name, from, to, detail));
    },
    clearMarks: name => clear("mark", name),
    clearMeasures: name => clear("measure", name),
    getEntries: () => sorted(entries),
    getEntriesByType: type => sorted(entries.filter(e => e.entryType === String(type))),
    getEntriesByName: (name, type) => sorted(entries.filter(e => e.name === String(name) && (type === undefined || e.entryType === type))),
};
// Nothing is reported: supportedEntryTypes, which scripts ask first, is empty.
class PerformanceObserver {
    constructor(fn) { if (typeof fn !== "function") throw new TypeError("not a function"); }
    static get supportedEntryTypes() { return Object.freeze([]); }
    observe(o) { if (!o || (o.entryTypes === undefined && o.type === undefined)) throw new TypeError("An observer needs entryTypes or a type"); }
    disconnect() {}
    takeRecords() { return []; }
}

// ---- tasks, one after the other ----
const ORDER = ["user-blocking", "user-visible", "background"], tasks = [[], [], []];
let going = false;
function run() {
    going = false;
    const next = tasks.find(l => l.length)?.shift();
    more();
    next?.();
}
function more() { if (!going && tasks.some(l => l.length)) { going = true; setTimeout(run, 0); } }
const scheduler = {
    postTask(fn, {priority = "user-visible", signal, delay = 0} = {}) {
        return new Promise((done, stop) => {
            if (typeof fn !== "function") throw new TypeError("not a function");
            const list = tasks[ORDER.indexOf(String(priority))];
            if (!list) throw new TypeError(`Not a priority: ${String(priority).slice(0, 40)}`);
            if (!(+delay >= 0)) throw new TypeError("Not a delay");
            if (signal !== undefined && signal !== null && !("aborted" in Object(signal))) throw new TypeError("not an AbortSignal");
            signal?.throwIfAborted();
            const task = () => { signal?.removeEventListener("abort", off); try { done(fn()); } catch (e) { stop(e); } };
            const off = () => { clearTimeout(timer); const i = list.indexOf(task); if (i >= 0) list.splice(i, 1); stop(signal.reason); };
            const add = () => { list.push(task); more(); };
            const timer = +delay > 0 ? setTimeout(add, +delay) : 0;
            if (!timer) add();
            signal?.addEventListener("abort", off, {once: true});
        });
    },
    yield: () => new Promise(done => { tasks[0].push(done); more(); }),
};

// ---- channels, between the scripts of this page ----
const channels = new Set();
class BroadcastChannel extends EventTarget {
    #open = true;
    constructor(name) {
        if (!arguments.length) throw new TypeError("A channel needs a name");
        super();
        Object.defineProperty(this, "name", {value: text(name), enumerable: true});
        channels.add(this);
    }
    postMessage(data) {
        if (!this.#open) refuse("The channel is closed", "InvalidStateError");
        const copy = structuredClone(data);
        for (const c of [...channels]) if (c !== this && c.name === this.name) {
            const mine = structuredClone(copy);
            setTimeout(() => { if (channels.has(c)) c.dispatchEvent(new events.MessageEvent("message", {data: mine, origin: location.origin})); }, 0);
        }
    }
    close() { this.#open = false; channels.delete(this); }
}
handlerProperties(BroadcastChannel.prototype, ["message", "messageerror"]);

// ---- what is not allowed here ----
class Notification extends EventTarget {
    constructor(title) {
        if (!arguments.length) throw new TypeError("A notification needs a title");
        super();
        this.title = text(title);
        setTimeout(() => this.dispatchEvent(new Event("error")), 0);
    }
    static get permission() { return "denied"; }
    static async requestPermission(fn) { if (typeof fn === "function") guarded(fn, undefined, ["denied"]); return "denied"; }
    close() {}
}
handlerProperties(Notification.prototype, ["click", "show", "error", "close"]);
class PermissionStatus extends EventTarget {
    constructor(t, name) { illegal(t); super(); this.name = name; }
    get state() { return "denied"; }
}
handlerProperties(PermissionStatus.prototype, ["change"]);
const KNOWN = new Set(("accelerometer background-fetch background-sync camera clipboard-read clipboard-write display-capture geolocation gyroscope idle-detection local-fonts " +
    "magnetometer microphone midi notifications payment-handler persistent-storage push screen-wake-lock storage-access window-management").split(" "));
const permissions = {async query(d) {
    const name = Object(d).name;
    if (!KNOWN.has(name)) throw new TypeError(`Not a permission: ${String(name).slice(0, 40)}`);
    return new PermissionStatus(token, name);
}};
const no = async () => refuse("Pages have no clipboard here", "NotAllowedError");
const clipboard = {readText: no, read: no, writeText: no, write: no};

// ---- animations: nothing moves; what an animation leaves behind is there at once ----
const animations = new Set();
const NOT_STYLE = new Set(["offset", "computedOffset", "easing", "composite"]);
const kebab = k => k.startsWith("--") ? k : k === "cssFloat" ? "float" : k === "cssOffset" ? "offset" : k.replace(/[A-Z]/g, c => "-" + c.toLowerCase());
function frames(v) {
    if (v === null || v === undefined) return [];
    if (typeof v !== "object") throw new TypeError("Keyframes are an object or a list");
    if (typeof v[Symbol.iterator] === "function") {
        const all = Array.from(v, f => { if (f === null || typeof f !== "object") throw new TypeError("A keyframe is an object"); return {...f}; });
        let last = 0;
        for (const f of all) if (f.offset !== undefined && f.offset !== null) {
            if (!(+f.offset >= last && +f.offset <= 1)) throw new TypeError("Offsets go from 0 to 1");
            last = +f.offset;
        }
        return all;
    }
    const lists = Object.entries(v).filter(([k]) => !NOT_STYLE.has(k)).map(([k, x]) => [k, Array.isArray(x) ? x : [x]]);
    const n = Math.min(Math.max(0, ...lists.map(l => l[1].length)), 1000), out = Array.from({length: n}, () => ({}));
    // Each property goes over the whole time on its own; only the ends matter here.
    for (const [k, x] of lists) x.slice(0, n).forEach((value, i) => { out[x.length === 1 || i === x.length - 1 ? n - 1 : i][k] = value; });
    return out;
}
function timing(o) {
    const t = {delay: 0, endDelay: 0, fill: "auto", iterationStart: 0, iterations: 1, duration: "auto", direction: "normal", easing: "linear"};
    if (typeof o === "number") t.duration = o; else for (const k in t) if (o?.[k] !== undefined) t[k] = o[k];
    if (t.duration !== "auto" && !(+t.duration >= 0)) throw new TypeError("Not a duration");
    if (!(+t.iterations >= 0)) throw new TypeError("Not a number of iterations");
    if (!(+t.iterationStart >= 0)) throw new TypeError("Not a start");
    if (!["auto", "none", "forwards", "backwards", "both"].includes(t.fill)) throw new TypeError("Not a way to fill");
    if (!["normal", "reverse", "alternate", "alternate-reverse"].includes(t.direction)) throw new TypeError("Not a direction");
    return t;
}
class KeyframeEffect {
    #frames;
    #timing;
    constructor(target, keyframes, options) {
        if (target !== null && !(target instanceof Element)) throw new TypeError("not an Element");
        this.target = target;
        this.#frames = frames(keyframes);
        this.#timing = timing(options);
        this.pseudoElement = options?.pseudoElement ?? null;
        this.composite = options?.composite ?? "replace";
    }
    getKeyframes() { const n = this.#frames.length; return this.#frames.map((f, i) => ({offset: null, easing: "linear", composite: "auto", computedOffset: n > 1 ? i / (n - 1) : 1, ...f})); }
    setKeyframes(v) { this.#frames = frames(v); }
    getTiming() { return {...this.#timing}; }
    updateTiming(o) { this.#timing = timing({...this.#timing, ...o}); }
    getComputedTiming() {
        const t = this.getTiming(), duration = t.duration === "auto" ? 0 : +t.duration, activeDuration = duration && t.iterations ? duration * t.iterations : 0;
        return {...t, fill: t.fill === "auto" ? "none" : t.fill, duration, activeDuration, endTime: Math.max(0, t.delay + activeDuration + t.endDelay), localTime: null, progress: null, currentIteration: null};
    }
    // The styles at the end, as [name, value].
    static final(e) {
        const {direction, iterations, iterationStart} = e.#timing, all = {};
        if (!/^(forwards|both)$/.test(e.#timing.fill)) return [];
        const last = Math.max(0, Math.ceil(iterations + iterationStart) - 1), odd = last % 2 === 1;
        let back = direction === "reverse" || (direction === "alternate" && odd) || (direction === "alternate-reverse" && !odd);
        if (!iterations) back = !back;
        for (const f of back ? [...e.#frames].reverse() : e.#frames) for (const k in f) if (!NOT_STYLE.has(k)) all[kebab(k)] = String(f[k]);
        return Object.entries(all);
    }
}
const {final} = KeyframeEffect;
delete KeyframeEffect.final;
class Animation extends EventTarget {
    #state = "idle";
    #old = null;                                   // the element's own styles under those of the end
    #finished;
    #timer = 0;
    constructor(effect = null) {
        if (effect !== null && !(effect instanceof KeyframeEffect)) throw new TypeError("not an effect");
        super();
        this.effect = effect;
        this.id = "";
        this.playbackRate = 1;
        this.timeline = document.timeline ?? null;
        this.startTime = null;
        this.#fresh();
    }
    #fresh() { const p = this.#finished = Promise.withResolvers(); p.promise.catch(() => {}); }
    get finished() { return this.#finished.promise; }
    get ready() { return Promise.resolve(this); }
    get pending() { return false; }
    get replaceState() { return "active"; }
    get playState() { return this.#state; }
    get currentTime() { return this.#state === "idle" ? null : this.#state === "finished" ? this.effect?.getComputedTiming().endTime ?? 0 : 0; }
    set currentTime(v) { if (this.#state !== "idle" && v !== null && +v >= (this.effect?.getComputedTiming().endTime ?? 0)) this.finish(); }
    #event(type) { this.dispatchEvent(Object.assign(new Event(type), {currentTime: this.currentTime, timelineTime: time()})); }
    #end() {
        const e = this.effect?.target;
        clearTimeout(this.#timer);
        this.#state = "finished";
        const styles = e && !this.effect.pseudoElement ? final(this.effect) : [];
        if (styles.length && !this.#old) this.#old = styles.map(([k]) => [k, e.style.getPropertyValue(k)]);
        for (const [k, v] of styles) e.style.setProperty(k, v);
        if (!styles.length) animations.delete(this);
        this.#finished.resolve(this);
        this.#event("finish");
    }
    play() {
        if (this.#state === "finished") this.#fresh();
        this.#state = "running";
        this.startTime = time();
        animations.add(this);
        clearTimeout(this.#timer);
        // One without an end stays as it is.
        if ((this.effect?.getComputedTiming().endTime ?? 0) < Infinity) this.#timer = setTimeout(() => { if (this.#state === "running") this.#end(); }, 0);
    }
    pause() { clearTimeout(this.#timer); this.#state = "paused"; animations.add(this); }
    finish() {
        if ((this.effect?.getComputedTiming().endTime ?? 0) === Infinity) refuse("The animation has no end", "InvalidStateError");
        if (this.#state !== "finished") this.#end();
    }
    cancel() {
        clearTimeout(this.#timer);
        if (this.#state === "idle") return;
        this.#under();
        animations.delete(this);
        if (this.#state !== "finished") this.#finished.reject(new DOMException("The animation was cancelled", "AbortError"));
        this.#state = "idle";
        this.startTime = null;
        this.#fresh();
        this.#event("cancel");
    }
    #under() { for (const [k, v] of this.#old ?? []) this.effect.target.style.setProperty(k, v); this.#old = null; }
    reverse() {
        const {direction} = this.effect.getTiming(), back = {normal: "reverse", reverse: "normal", alternate: "alternate-reverse", "alternate-reverse": "alternate"};
        this.#under();
        this.effect.updateTiming({direction: back[direction]});
        this.play();
    }
    updatePlaybackRate(v) { this.playbackRate = +v; }
    persist() {}
    commitStyles() { this.#old = null; }
}
handlerProperties(Animation.prototype, ["finish", "cancel", "remove"]);
function animate(e, keyframes, options) {
    const a = new Animation(new KeyframeEffect(e, keyframes, options));
    if (options?.id !== undefined) a.id = String(options.id);
    a.play();
    return a;
}
const running = (e, {subtree = false} = {}) => [...animations].filter(a => { const t = a.effect?.target; return t && (!e || t === e || (subtree && e.contains(t))); });

// ---- what an element that a page defines knows of itself ----
class CustomStateSet extends Set { constructor(t) { illegal(t); super(); } }
const FLAGS = ["valueMissing", "typeMismatch", "patternMismatch", "tooLong", "tooShort", "rangeUnderflow", "rangeOverflow", "stepMismatch", "badInput", "customError"];
const attached = new WeakSet();
class ElementInternals {
    #e;
    #flags = {};
    #message = "";
    #value = null;
    constructor(t, e) { illegal(t); this.#e = e; }
    get shadowRoot() { return this.#e.shadowRoot; }
    #states;
    get states() { return this.#states ??= new CustomStateSet(token); }
    #form() { if (!this.#e[ready].make.formAssociated) refuse("The element is not form-associated", "NotSupportedError"); return this.#e; }
    get form() { const e = this.#form(), name = e.getAttribute("form"); return name === null ? e.closest("form") : document.getElementById(name); }
    get labels() { const e = this.#form(); return [...document.querySelectorAll("label")].filter(l => l.contains(e) || (e.id && l.getAttribute("for") === e.id)); }
    get willValidate() { return !this.#form().hasAttribute("disabled"); }
    setFormValue(v) { this.#form(); this.#value = v; }
    setValidity(flags = {}, message = "") {
        this.#form();
        const on = Object.fromEntries(FLAGS.map(k => [k, !!flags[k]]));
        if (FLAGS.some(k => on[k]) && !message) throw new TypeError("What is wrong has to be said");
        this.#flags = on;
        this.#message = FLAGS.some(k => on[k]) ? String(message) : "";
    }
    get validity() { this.#form(); const all = Object.fromEntries(FLAGS.map(k => [k, !!this.#flags[k]])); return {...all, valid: !FLAGS.some(k => all[k])}; }
    get validationMessage() { this.#form(); return this.#message; }
    checkValidity() { const e = this.#form(); return this.validity.valid || (e.dispatchEvent(new Event("invalid", {cancelable: true})), false); }
    reportValidity() { return this.checkValidity(); }
    static of(o) { return o.#value; }
}
const valueOf = ElementInternals.of;
delete ElementInternals.of;
const inside = new WeakMap();
function attachInternals(e) {
    if (!e[ready]) refuse("Only for elements that the page defines", "NotSupportedError");
    if (e[ready].make.disabledFeatures?.includes?.("internals")) refuse("The element does not want it", "NotSupportedError");
    if (attached.has(e)) refuse("It is attached already", "NotSupportedError");
    attached.add(e);
    const o = new ElementInternals(token, e);
    inside.set(e, o);
    return o;
}

// ---- pictures off the page: canvases that are nowhere ----
const canvasOf = (w, h) => { const e = make(1, "canvas"); e.width = w; e.height = h; return e; };
class OffscreenCanvas extends plain.Canvas {
    constructor(w, h) {
        for (const v of [w, h]) if (!(+v >= 0 && +v <= 0x7fffffff)) throw new TypeError("Not a size");
        return Object.setPrototypeOf(canvasOf(w, h), OffscreenCanvas.prototype);
    }
    async convertToBlob() {
        if (!this.width || !this.height) refuse("The canvas is empty", "IndexSizeError");
        return new Promise((done, stop) => { try { this.toBlob(b => b ? done(b) : stop(new DOMException("No picture", "EncodingError"))); } catch (e) { stop(e); } });
    }
    transferToImageBitmap() {
        const c = this.getContext("2d");
        if (!c) refuse("Only for a canvas with a 2D context", "InvalidStateError");
        const b = bitmap(this, 0, 0, this.width, this.height);
        c.save(); c.resetTransform(); c.clearRect(0, 0, this.width, this.height); c.restore();
        return b;
    }
}
class ImageBitmap extends plain.Canvas {
    constructor() { illegal(); }
    close() { this.width = this.height = 0; }
}
function bitmap(v, x, y, w, h, {resizeWidth, resizeHeight, imageOrientation} = {}) {
    if (w < 0) { x += w; w = -w; }
    if (h < 0) { y += h; h = -h; }
    const W = resizeWidth ?? (resizeHeight ? Math.ceil(w * resizeHeight / h) : w), H = resizeHeight ?? (resizeWidth ? Math.ceil(h * resizeWidth / w) : h);
    if (!(W > 0 && H > 0)) refuse("The picture would be empty", "InvalidStateError");
    const e = canvasOf(W, H), c = e.getContext("2d");
    if (imageOrientation === "flipY") { c.translate(0, H); c.scale(1, -1); }
    c.drawImage(v, x, y, w, h, 0, 0, W, H);
    return Object.setPrototypeOf(e, ImageBitmap.prototype);
}
async function createImageBitmap(v, ...a) {
    const options = typeof a.at(-1) === "object" ? a.pop() ?? {} : {};
    if (a.length !== 0 && a.length !== 4) throw new TypeError("No, or four numbers");
    a = a.map(n => Math.trunc(n) || 0);
    if (a.length && (!a[2] || !a[3])) throw new RangeError("The part is empty");
    if (v instanceof Blob) {
        const img = make(1, "img"), bytes = await v.bytes();
        img.src = `data:${v.type || "image/png"};base64,${bytes.toBase64()}`;
        try { await img.decode(); } catch { refuse("The picture cannot be read", "InvalidStateError"); }
        v = img;
    } else if (v instanceof ImageData) {
        const e = canvasOf(v.width, v.height);
        e.getContext("2d").putImageData(v, 0, 0);
        v = e;
    } else if (v instanceof plain.Image) {
        if (!v.naturalWidth) refuse("The picture is not there", "InvalidStateError");
    } else if (!(v instanceof plain.Canvas)) throw new TypeError("Not a picture");
    return bitmap(v, ...(a.length ? a : [0, 0, v.naturalWidth || v.width, v.naturalHeight || v.height]), options);
}

class VisualViewport extends EventTarget {
    constructor(t) { illegal(t); super(); }
    get width() { return innerWidth; }
    get height() { return innerHeight; }
    get scale() { return 1; }
    get offsetLeft() { return 0; }
    get offsetTop() { return 0; }
    get pageLeft() { return scrollX; }
    get pageTop() { return scrollY; }
}
handlerProperties(VisualViewport.prototype, ["resize", "scroll"]);
return {PerformanceEntry, PerformanceMark, PerformanceMeasure, PerformanceObserver, BroadcastChannel, Notification, PermissionStatus, Animation, KeyframeEffect,
        ElementInternals, CustomStateSet, OffscreenCanvas, ImageBitmap, VisualViewport, createImageBitmap, visualViewport: new VisualViewport(token),
        timeline, scheduler, permissions, clipboard, animate, running, attachInternals, formValue: e => inside.has(e) ? valueOf(inside.get(e)) : null};
})
