// Canvas 2D and the pictures it draws, a part of page.js.  Here is what scripts can ask a context for; what they draw
// becomes a list of numbers (and texts) for each canvas, which blood/canvas.blood draws in one go: when the list is
// long, when a script wants to see the result, and at the end of its turn.
(page => {
"use strict";
const {host, native, id, refuse, define, computed, later, webgl} = page;
const PAINT = 24, MEASURE = 25, HIT = 26, PIXELS = 27, PUT = 28, PICTURE = 29, COLOR = 30, FONT = 31, LOAD_PICTURE = 112;
// As in blood/canvas.blood.
const SAVE = 0, RESTORE = 1, MATRIX = 2, ALPHA = 3, BLEND = 4, COLOUR = 5, GRADIENT = 6, PATTERN = 7, LINE = 8, DASH = 9, SHADOW = 10, SMOOTH = 11,
      TYPEFACE = 12, TYPE = 13, BEGIN = 20, MOVE = 21, LINE_TO = 22, QUAD = 23, CUBIC = 24, ARC = 25, ARC_TO = 26, RECT = 27, ROUND = 28, CLOSE = 29,
      SVG = 30, OTHER = 31, INTO = 32, OUT = 33, FILL = 40, STROKE = 41, CLIP = 42, FILL_RECT = 43, STROKE_RECT = 44, CLEAR_RECT = 45, TEXT = 46,
      IMAGE = 47, SIZE = 48;
const LONG = 16384, MAX_SAVES = 5000;
const finite = (...v) => v.every(Number.isFinite);

// ---- the list ----
class Tape {
    b = new Float32Array(64);
    n = 0;
    texts = [];
    // An operation with up to seven values, of which `count` matter.
    put(op, count = 0, a = 0, b = 0, c = 0, d = 0, e = 0, f = 0, g = 0) {
        let i = this.n;
        if (i + 8 > this.b.length) this.grow(8);
        const t = this.b;
        t[i] = op; t[++i] = a; t[++i] = b; t[++i] = c; t[++i] = d; t[++i] = e; t[++i] = f; t[++i] = g;
        this.n += count + 1;
    }
    all(values) {
        if (this.n + values.length > this.b.length) this.grow(values.length);
        this.b.set(values, this.n);
        this.n += values.length;
    }
    text(s) { this.texts.push(String(s).replaceAll("\0", " ")); }
    grow(by) {
        const b = new Float32Array(Math.max(this.b.length * 2, this.n + by));
        b.set(this.b.subarray(0, this.n));
        this.b = b;
    }
}
const waiting = new Set();                 // contexts with something in their list
const own = Symbol("context");
function flush(c) {
    if (c.finish) return c.finish();       // WebGL
    const t = c.tape;
    if (!t.n) return;
    waiting.delete(c);
    const bytes = new Uint8Array(t.b.buffer, 0, t.n * 4), texts = t.texts.join("\0");
    t.n = 0;
    t.texts = [];
    native(6, bytes, PAINT, c.node, 0, 0, texts);
}
function flushAll() { gl?.flushAll(); for (const c of [...waiting]) flush(c); }
// Where the next command of `c` goes.
function to(c) {
    if (c.tape.n > LONG) flush(c);
    if (!c.tape.n) waiting.add(c);
    return c.tape;
}

// ---- colours, gradients, patterns ----
const colours = new Map(), fonts = new Map();
function remembered(map, key, make) {
    let v = map.get(key);
    if (v === undefined) {
        if (map.size > 500) map.clear();
        map.set(key, v = make(key));
    }
    return v;
}
// {v: [r, g, b, a], text} or null.
const colour = (s, canvas) => /currentcolor/i.test(s) ? colour(canvas ? computed(canvas, "color") : "black") : remembered(colours, s, s => {
    const got = host(COLOR, 0, 0, 0, s);
    if (!got) return null;
    const v = got.split(" ").map(Number), hex = v.slice(0, 3).map(x => x.toString(16).padStart(2, "0")).join("");
    return {v, text: v[3] === 255 ? "#" + hex : `rgba(${v[0]}, ${v[1]}, ${v[2]}, ${+(v[3] / 255).toFixed(3)})`};
});
class CanvasGradient {
    constructor(kind, ...at) { Object.defineProperty(this, own, {value: {kind, at, stops: []}}); }
    addColorStop(at, text) {
        at = +at;
        const c = colour(String(text));
        if (!(at >= 0 && at <= 1)) refuse("The place of a stop is from 0 to 1", "IndexSizeError");
        if (!c) refuse(`Not a color: ${text}`, "SyntaxError");
        const {stops} = this[own];
        let i = stops.length;
        while (i && stops[i - 1][0] > at) i--;
        stops.splice(i, 0, [at, ...c.v]);
    }
}
class CanvasPattern {
    constructor(node, repeat, from) { Object.defineProperty(this, own, {value: {node, repeat, from, m: [1, 0, 0, 1, 0, 0], changes: 0}}); }
    setTransform(m) { this[own].m = matrixOf(m); this[own].changes++; }
}
const matrixOf = m => [m?.a ?? m?.m11 ?? 1, m?.b ?? m?.m12 ?? 0, m?.c ?? m?.m21 ?? 0, m?.d ?? m?.m22 ?? 1, m?.e ?? m?.m41 ?? 0, m?.f ?? m?.m42 ?? 0].map(Number);
const times = (m, n) => [m[0] * n[0] + m[2] * n[1], m[1] * n[0] + m[3] * n[1], m[0] * n[2] + m[2] * n[3], m[1] * n[2] + m[3] * n[3],
                         m[0] * n[4] + m[2] * n[5] + m[4], m[1] * n[4] + m[3] * n[5] + m[5]];
// The ink scripts have chosen last, if the renderer does not have it yet.  Gradients and patterns may still change.
function ink(c, stroke) {
    const s = c.s, v = stroke ? s.stroke : s.fill, k = v[own], as = k ? k.changes ?? k.stops.length : 0;
    if (s.sent[stroke] === v && s.sentAs[stroke] === as) return;
    s.sent = stroke ? [s.sent[0], v] : [v, s.sent[1]];
    s.sentAs = stroke ? [s.sentAs[0], as] : [as, s.sentAs[1]];
    const t = to(c);
    if (!k) t.put(COLOUR, 5, stroke, ...v.v);
    else if (k.stops) t.all([GRADIENT, stroke, k.kind, ...k.at, k.stops.length, ...k.stops.flat()]);
    else t.all([PATTERN, stroke, k.node, k.repeat, ...k.m]);
}
function patternReady(c, stroke) { const k = (stroke ? c.s.stroke : c.s.fill)[own]; if (k?.from && k.from !== c) flush(k.from); }

// ---- paths: of a context and of Path2D ----
const list = Symbol("list");
const paths = {
    closePath() { this[list]().put(CLOSE); },
    moveTo(x, y) { x = +x; y = +y; if (x * 0 + y * 0 === 0) this[list]().put(MOVE, 2, x, y); },
    lineTo(x, y) { x = +x; y = +y; if (x * 0 + y * 0 === 0) this[list]().put(LINE_TO, 2, x, y); },
    quadraticCurveTo(a, b, x, y) { if (finite(a = +a, b = +b, x = +x, y = +y)) this[list]().put(QUAD, 4, a, b, x, y); },
    bezierCurveTo(a, b, c, d, x, y) { if (finite(a = +a, b = +b, c = +c, d = +d, x = +x, y = +y)) this[list]().put(CUBIC, 6, a, b, c, d, x, y); },
    arc(x, y, r, from, to, back = false) { this.ellipse(x, y, r, r, 0, from, to, back); },
    ellipse(x, y, rx, ry, turned, from, to, back = false) {
        if (!finite(x = +x, y = +y, rx = +rx, ry = +ry, turned = +turned, from = +from, to = +to)) return;
        if (rx < 0 || ry < 0) refuse("A radius is negative", "IndexSizeError");
        const round = 2 * Math.PI;
        let sweep = to - from;
        if (back) { if (sweep <= -round) sweep = -round; else if (sweep > 0) sweep -= Math.ceil(sweep / round) * round; }
        else if (sweep >= round) sweep = round;
        else if (sweep < 0) sweep -= Math.floor(sweep / round) * round;
        this[list]().put(ARC, 7, x, y, rx, ry, turned, from % round, sweep);
    },
    arcTo(a, b, x, y, r) {
        if (!finite(a = +a, b = +b, x = +x, y = +y, r = +r)) return;
        if (r < 0) refuse("The radius is negative", "IndexSizeError");
        this[list]().put(ARC_TO, 5, a, b, x, y, r);
    },
    rect(x, y, w, h) { if (finite(x = +x, y = +y, w = +w, h = +h)) this[list]().put(RECT, 4, x, y, w, h); },
    roundRect(x, y, w, h, radii = 0) {
        const r = (typeof radii === "object" && radii?.[Symbol.iterator] ? [...radii] : [radii])
            .map(v => typeof v === "object" && v ? [+(v.x ?? 0), +(v.y ?? 0)] : [+v, +v]);
        if (!r.length || r.length > 4) throw new RangeError("One to four radii");
        if (!finite(x = +x, y = +y, w = +w, h = +h, ...r.flat())) return;
        if (r.flat().some(v => v < 0)) throw new RangeError("A radius is negative");
        const [a, b = a, c = a, d = b] = r;
        this[list]().all([ROUND, x, y, w, h, ...a, ...b, ...c, ...d]);
    },
};
class Path2D {
    #t = new Tape();
    constructor(from) {
        if (from instanceof Path2D) this.addPath(from);
        else if (from !== undefined) { this.#t.put(SVG); this.#t.text(from); }
    }
    [list]() { return this.#t; }
    addPath(p, m) {
        if (!(p instanceof Path2D)) throw new TypeError("not a Path2D");
        const from = p.#t, values = from.b.slice(0, from.n), texts = [...from.texts], at = matrixOf(m);
        if (!finite(...at)) return;
        this.#t.put(INTO, 6, ...at);
        this.#t.all(values);
        this.#t.texts.push(...texts);
        this.#t.put(OUT);
    }
}
Object.assign(Path2D.prototype, paths);
// Sends a Path2D along; 1 if there is one.
function other(c, p) {
    if (!(p instanceof Path2D)) return 0;
    const from = p[list](), t = to(c);
    t.put(OTHER);
    t.all(from.b.subarray(0, from.n));
    for (const s of from.texts) t.texts.push(s);
    return 1;
}
const evenOdd = rule => rule === "evenodd" ? 1 : 0;

// ---- pixels ----
class ImageData {
    constructor(a, b, c) {
        const given = a instanceof Uint8ClampedArray, width = (given ? b : a) >>> 0;
        const height = given ? c === undefined ? a.length / 4 / width : c >>> 0 : b >>> 0;
        if (!width || !height || (given && a.length !== width * height * 4)) refuse("Not the size of a picture", "IndexSizeError");
        for (const [k, value] of Object.entries({width, height, colorSpace: "srgb", data: given ? a : new Uint8ClampedArray(width * height * 4)}))
            Object.defineProperty(this, k, {value, enumerable: true});
    }
}

// ---- pictures: loaded when a script sets src, and those of the page when a script wants one ----
const pictures = new WeakMap();            // of <img>: {url, w, h}
function load(e) {
    const url = e.src, had = pictures.get(e);
    if (had?.url === url) return had;
    const p = {url, w: 0, h: 0};
    pictures.set(e, p);
    if (!url) return p;
    let size = null;
    const inline = /^data:image\/[^,;]*((?:;[^,;]*)*),(.*)$/is.exec(url);
    if (inline) {
        try {
            const text = decodeURIComponent(inline[2]);
            const bytes = /;\s*base64\s*$/i.test(inline[1]) ? Uint8Array.fromBase64(text) : Uint8Array.from(text, c => c.charCodeAt(0));
            const got = native(6, bytes, PICTURE, e[id], 1);
            if (got) size = native(1, new Uint8Array(got));
        } catch {}
    } else if (!url.startsWith("data:")) size = host(LOAD_PICTURE, e[id], 0, 0, url);
    if (size) [p.w, p.h] = size.split(" ").map(Number);
    return p;
}
// A script has set src: load it soon, and say so.
function wanted(e) {
    if (!e.src) return;
    later(() => { const p = load(e); return p.url !== e.src ? null : p.w ? "load" : "error"; }, e);
}
// What drawImage takes: the node, its size, and the context to finish first.  null: nothing to draw (yet).
function source(v) {
    if (v?.localName === "canvas") {
        if (!v.width || !v.height) refuse("The canvas is empty", "InvalidStateError");
        const from = v[own];
        return from ? {node: from[core].node, w: v.width, h: v.height, from: from[core]} : {node: v[id], w: v.width, h: v.height, blank: true};
    }
    if (v?.localName === "img") { const p = load(v); return p.w ? {node: v[id], w: p.w, h: p.h} : null; }
    throw new TypeError("Not a picture that can be drawn");
}

// ---- the context ----
const core = Symbol("core");
const BLENDS = ["source-over", "source-in", "source-out", "source-atop", "destination-over", "destination-in", "destination-out", "destination-atop", "xor",
                "copy", "lighter", "multiply", "screen", "overlay", "darken", "lighten", "color-dodge", "color-burn", "hard-light", "soft-light",
                "difference", "exclusion", "hue", "saturation", "color", "luminosity", "clear"];
const CHOICES = {
    lineCap: ["butt", "round", "square"], lineJoin: ["miter", "round", "bevel"],
    textAlign: ["start", "end", "left", "right", "center"],
    textBaseline: ["alphabetic", "top", "hanging", "middle", "ideographic", "bottom"], direction: ["ltr", "rtl", "inherit"],
    imageSmoothingQuality: ["low", "medium", "high"], globalCompositeOperation: BLENDS,
};
const black = colour("black");
const fresh = () => ({
    fill: black, stroke: black, sent: [black, black], sentAs: [0, 0], m: [1, 0, 0, 1, 0, 0], dash: [],
    globalAlpha: 1, globalCompositeOperation: "source-over", lineWidth: 1, lineCap: "butt", lineJoin: "miter", miterLimit: 10, lineDashOffset: 0,
    shadow: {v: [0, 0, 0, 0], text: "rgba(0, 0, 0, 0)"}, shadowBlur: 0, shadowOffsetX: 0, shadowOffsetY: 0, imageSmoothingEnabled: true,
    imageSmoothingQuality: "low", font: "10px sans-serif", textAlign: "start", textBaseline: "alphabetic", direction: "inherit",
    letterSpacing: "0px", wordSpacing: "0px",
});
const send = {
    line(c, s) { to(c).put(LINE, 4, s.lineWidth, CHOICES.lineCap.indexOf(s.lineCap), CHOICES.lineJoin.indexOf(s.lineJoin), s.miterLimit); },
    dash(c, s) { to(c).all([DASH, s.lineDashOffset, s.dash.length, ...s.dash]); },
    shadow(c, s) { to(c).put(SHADOW, 7, ...s.shadow.v, s.shadowBlur, s.shadowOffsetX, s.shadowOffsetY); },
    type(c, s) {
        to(c).put(TYPE, 5, CHOICES.textAlign.indexOf(s.textAlign), CHOICES.textBaseline.indexOf(s.textBaseline), s.direction === "rtl" ? 1 : 0,
                  parseFloat(s.letterSpacing), parseFloat(s.wordSpacing));
    },
    smooth(c, s) { to(c).put(SMOOTH, 1, s.imageSmoothingEnabled ? 1 + CHOICES.imageSmoothingQuality.indexOf(s.imageSmoothingQuality) : 0); },
    alpha(c, s) { to(c).put(ALPHA, 1, s.globalAlpha); },
    blend(c, s) { to(c).put(BLEND, 1, BLENDS.indexOf(s.globalCompositeOperation)); },
};
function place(c, m) { c.s.m = m; to(c).put(MATRIX, 6, ...m); }
function size(c, w, h) {
    c.s = fresh();
    c.saved = [];
    c.tape.n = 0;                          // whatever was to be drawn is gone
    c.tape.texts = [];
    to(c).put(SIZE, 3, w, h, c.opaque);
}
function draw(c, op, which, rule) {
    patternReady(c, op === STROKE ? 1 : 0);
    ink(c, op === STROKE ? 1 : 0);
    const p = other(c, which);
    to(c).put(op, op === STROKE ? 1 : 2, p, p ? evenOdd(rule) : evenOdd(which));
}
function box(c, op, x, y, w, h) {
    if (!((x = +x) * 0 + (y = +y) * 0 + (w = +w) * 0 + (h = +h) * 0 === 0)) return;
    if (op !== CLEAR_RECT) { patternReady(c, op === STROKE_RECT ? 1 : 0); ink(c, op === STROKE_RECT ? 1 : 0); }
    to(c).put(op, 4, x, y, w, h);
}
function write(c, stroke, text, x, y, most) {
    if (!finite(x = +x, y = +y) || (most !== undefined && !((most = +most) > 0 && finite(most)))) return;
    patternReady(c, stroke);
    ink(c, stroke);
    const t = to(c);
    t.put(TEXT, 4, stroke, x, y, most ?? -1);
    t.text(text);
}
function hit(c, args, stroke) {
    const p = args[0] instanceof Path2D ? args.shift() : null, [x, y, rule] = args;
    if (!finite(+x, +y)) return false;
    const n = other(c, p);
    flush(c);
    return host(HIT, c.node, n, stroke ? 2 : evenOdd(rule), `${+x} ${+y}`) === 1;
}
class CanvasRenderingContext2D {
    constructor(canvas, options) {
        if (!(core in canvas)) throw new TypeError("Illegal constructor");
        Object.defineProperties(this, {
            canvas: {value: canvas, enumerable: true},
            [core]: {value: {node: canvas[id], canvas, tape: new Tape(), opaque: options?.alpha === false ? 1 : 0, s: null, saved: []}},
        });
        size(this[core], canvas.width, canvas.height);
    }
    [list]() { return to(this[core]); }
    getContextAttributes() { return {alpha: !this[core].opaque, colorSpace: "srgb", desynchronized: false, willReadFrequently: false}; }
    isContextLost() { return false; }
    reset() { size(this[core], this.canvas.width, this.canvas.height); }
    save() { const c = this[core]; if (c.saved.length < MAX_SAVES) { c.saved.push({...c.s}); to(c).put(SAVE); } }
    restore() { const c = this[core]; if (c.saved.length) { c.s = c.saved.pop(); to(c).put(RESTORE); } }

    getTransform() {
        const [a, b, c, d, e, f] = this[core].s.m;
        return {a, b, c, d, e, f, m11: a, m12: b, m21: c, m22: d, m41: e, m42: f, is2D: true, isIdentity: a === 1 && !b && !c && d === 1 && !e && !f};
    }
    setTransform(a, b, c, d, e, f) {
        const m = arguments.length < 2 ? matrixOf(a) : [+a, +b, +c, +d, +e, +f];
        if (finite(...m)) place(this[core], m);
    }
    resetTransform() { place(this[core], [1, 0, 0, 1, 0, 0]); }
    transform(...n) { n = n.map(Number); if (n.length >= 6 && finite(...n)) place(this[core], times(this[core].s.m, n)); }
    translate(x, y) { this.transform(1, 0, 0, 1, x, y); }
    scale(x, y) { this.transform(x, 0, 0, y, 0, 0); }
    rotate(r) { const s = Math.sin(r), c = Math.cos(r); this.transform(c, s, -s, c, 0, 0); }

    beginPath() { to(this[core]).put(BEGIN); }
    fill(a, b) { draw(this[core], FILL, a, b); }
    stroke(a) { draw(this[core], STROKE, a); }
    clip(a, b) { const c = this[core], p = other(c, a); to(c).put(CLIP, 2, p, p ? evenOdd(b) : evenOdd(a)); }
    isPointInPath(...a) { return hit(this[core], a, false); }
    isPointInStroke(...a) { return hit(this[core], a, true); }
    fillRect(x, y, w, h) { box(this[core], FILL_RECT, x, y, w, h); }
    strokeRect(x, y, w, h) { box(this[core], STROKE_RECT, x, y, w, h); }
    clearRect(x, y, w, h) { box(this[core], CLEAR_RECT, x, y, w, h); }
    setLineDash(v) {
        v = Array.from(v, Number);
        if (!v.every(x => x >= 0 && x < Infinity)) return;
        const c = this[core];
        c.s.dash = v.length % 2 ? [...v, ...v] : v;
        send.dash(c, c.s);
    }
    getLineDash() { return [...this[core].s.dash]; }

    createLinearGradient(...v) { return gradient(0, v, v => [v[0], v[1], 0, v[2], v[3], 0], 4); }
    createRadialGradient(...v) {
        if (v[2] < 0 || v[5] < 0) refuse("A radius is negative", "IndexSizeError");
        return gradient(1, v, v => v, 6);
    }
    createConicGradient(...v) { return gradient(2, v, v => [v[1], v[2], v[0], 0, 0, 0], 3); }
    createPattern(v, how) {
        const repeat = {"": 3, null: 3, repeat: 3, "repeat-x": 1, "repeat-y": 2, "no-repeat": 0}[how];
        if (repeat === undefined) refuse("Not a way to repeat a picture", "SyntaxError");
        const s = source(v);
        return s && new CanvasPattern(s.node, repeat, s.from);
    }

    fillText(s, x, y, most) { write(this[core], 0, s, x, y, most); }
    strokeText(s, x, y, most) { write(this[core], 1, s, x, y, most); }
    measureText(s) {
        const c = this[core];
        flush(c);
        const v = (host(MEASURE, c.node, 0, 0, String(s)) || "").split(" ").map(Number);
        const m = {};
        ["width", "actualBoundingBoxLeft", "actualBoundingBoxRight", "actualBoundingBoxAscent", "actualBoundingBoxDescent", "fontBoundingBoxAscent",
         "fontBoundingBoxDescent", "emHeightAscent", "emHeightDescent", "alphabeticBaseline"].forEach((k, i) => { m[k] = v[i] || 0; });
        return m;
    }

    drawImage(v, ...a) {
        const s = source(v), c = this[core];
        if (![2, 4, 8].includes(a.length)) throw new TypeError("2, 4 or 8 numbers");
        a = a.map(Number);
        if (!s || s.blank || !finite(...a)) return;
        if (s.from && s.from !== c) flush(s.from);
        const at = a.length === 2 ? [0, 0, s.w, s.h, a[0], a[1], s.w, s.h] : a.length === 4 ? [0, 0, s.w, s.h, ...a] : a;
        if (s.from?.finish) [0, 1, 2, 3].forEach(i => { at[i] *= i & 1 ? s.from.th / s.h : s.from.tw / s.w; });   // WebGL draws smaller
        to(c).all([IMAGE, s.node, ...at]);
        if (s.from === c) flush(c);
    }
    createImageData(w, h) { return w instanceof ImageData ? new ImageData(w.width, w.height) : new ImageData(Math.abs(w), Math.abs(h)); }
    getImageData(x, y, w, h) {
        const c = this[core];
        [x, y, w, h] = [x, y, w, h].map(v => Math.trunc(v));
        if (!w || !h || !finite(x, y, w, h)) refuse("Not a part of a canvas", "IndexSizeError");
        if (w < 0) { x += w; w = -w; }
        if (h < 0) { y += h; h = -h; }
        flush(c);
        const bytes = native(6, null, PIXELS, c.node, 0, 0, `${x} ${y} ${w} ${h}`);
        if (typeof bytes !== "object" || !bytes) refuse("The canvas has a picture of another site, or this is too much", "SecurityError");
        return new ImageData(new Uint8ClampedArray(bytes), w, h);
    }
    putImageData(d, x, y, dx = 0, dy = 0, dw = d.width, dh = d.height) {
        if (!(d instanceof ImageData)) throw new TypeError("not ImageData");
        const c = this[core];
        [x, y, dx, dy, dw, dh] = [x, y, dx, dy, dw, dh].map(v => Math.trunc(v));
        if (dw < 0) { dx += dw; dw = -dw; }
        if (dh < 0) { dy += dh; dh = -dh; }
        const x1 = Math.min(dx + dw, d.width), y1 = Math.min(dy + dh, d.height);
        dx = Math.max(dx, 0);
        dy = Math.max(dy, 0);
        if (!finite(x, y) || !(x1 > dx && y1 > dy)) return;
        flush(c);
        native(6, d.data, PUT, c.node, 0, 0, `${d.width} ${d.height} ${dx} ${dy} ${x1 - dx} ${y1 - dy} ${x} ${y}`);
    }
    drawFocusIfNeeded() {}
}
Object.assign(CanvasRenderingContext2D.prototype, paths);
function gradient(kind, v, order, n) {
    v = v.slice(0, n).map(Number);
    if (v.length < n || !finite(...v)) throw new TypeError("Not numbers");
    return new CanvasGradient(kind, ...order(v));
}
{
    const property = (name, get, set) => Object.defineProperty(CanvasRenderingContext2D.prototype, name, {configurable: true, enumerable: true, get, set});
    // name: how a value is read (undefined: not one, the old one stays), and what tells the renderer.
    const simple = (name, read, tell) => property(name, function () { return this[core].s[name]; }, function (v) {
        const c = this[core];
        if ((v = read(v, c)) === undefined || v === c.s[name]) return;
        c.s[name] = v;
        tell(c, c.s);
    });
    const choice = name => v => CHOICES[name].includes(v = String(v)) ? v : undefined;
    const number = ok => v => finite(v = +v) && ok(v) ? v : undefined;
    const any = () => true, positive = v => v > 0;
    for (const [i, name] of [[0, "fill"], [1, "stroke"]])
        property(name + "Style", function () { const v = this[core].s[name]; return v[own] ? v : v.text; }, function (v) {
            const c = this[core];
            if (!(v instanceof CanvasGradient || v instanceof CanvasPattern)) v = colour(String(v), c.canvas);
            if (v) c.s[name] = v;
        });
    simple("globalAlpha", number(v => v >= 0 && v <= 1), send.alpha);
    simple("globalCompositeOperation", choice("globalCompositeOperation"), send.blend);
    simple("lineWidth", number(positive), send.line);
    simple("miterLimit", number(positive), send.line);
    simple("lineCap", choice("lineCap"), send.line);
    simple("lineJoin", choice("lineJoin"), send.line);
    simple("lineDashOffset", number(any), send.dash);
    simple("shadowBlur", number(v => v >= 0), send.shadow);
    simple("shadowOffsetX", number(any), send.shadow);
    simple("shadowOffsetY", number(any), send.shadow);
    property("shadowColor", function () { return this[core].s.shadow.text; }, function (v) {
        const c = this[core], k = colour(String(v), c.canvas);
        if (k) { c.s.shadow = k; send.shadow(c, c.s); }
    });
    simple("imageSmoothingEnabled", Boolean, send.smooth);
    simple("imageSmoothingQuality", choice("imageSmoothingQuality"), send.smooth);
    simple("font", v => remembered(fonts, String(v), s => host(FONT, 0, 0, 0, s)) || undefined, (c, s) => { const t = to(c); t.put(TYPEFACE); t.text(s.font); });
    for (const name of ["textAlign", "textBaseline", "direction"]) simple(name, choice(name), send.type);
    for (const name of ["letterSpacing", "wordSpacing"]) simple(name, v => /^\s*-?[\d.]+px\s*$/.test(v) ? `${parseFloat(v)}px` : undefined, send.type);
    // Kept, without a meaning here.
    for (const [name, value] of [["filter", "none"], ["fontKerning", "auto"], ["fontStretch", "normal"], ["fontVariantCaps", "normal"], ["textRendering", "auto"], ["lang", "inherit"]])
        property(name, () => value, () => {});
}

// ---- <canvas> and <img> ----
const side = (e, name, usual) => { const v = /^\s*\+?(\d+)/.exec(e.getAttribute(name) ?? ""); return v && +v[1] <= 0x7fffffff ? +v[1] : usual; };
const asked = new Set(), tell = console.info;             // for the log: what the page wants, once each
function canvasElement(C) {
    Object.defineProperty(C.prototype, core, {value: true});
    for (const [name, usual] of [["width", 300], ["height", 150]])
        Object.defineProperty(C.prototype, name, {configurable: true, enumerable: true, get() { return side(this, name, usual); },
            set(v) { this.setAttribute(name, (v = Math.trunc(+v) || 0) < 0 || v > 0x7fffffff ? usual : v); }});
    C.prototype.getContext = function (kind, options) {
        kind = String(kind);
        const three = kind === "webgl2" || kind === "webgl" || kind === "experimental-webgl";
        if (kind !== "2d" && !asked.has(kind)) { asked.add(kind); tell(three ? "canvas: " + kind : `canvas: ${kind.slice(0, 40)} is not there`); }
        if (!three && kind !== "2d") return null;
        const as = kind === "webgl2" ? withGl().Context2 : three ? withGl().Context : CanvasRenderingContext2D;
        if (!this[own]) {
            if (three && !gl.ready()) return null;
            Object.defineProperty(this, own, {value: new as(this, options)});
        }
        return this[own] instanceof as && (!three || this[own][core].es === (kind === "webgl2")) ? this[own] : null;
    };
    const png = e => {
        if (e[own]) flush(e[own][core]);
        const bytes = e.width && e.height ? native(6, null, PIXELS, e[id], 1) : null;
        if (typeof bytes === "number") refuse("The canvas has a picture of another site", "SecurityError");
        return bytes && new Uint8Array(bytes);
    };
    C.prototype.toDataURL = function () { const b = png(this); return b ? "data:image/png;base64," + b.toBase64() : "data:,"; };
    C.prototype.toBlob = function (done) { const b = png(this); setTimeout(() => done(b && new Blob([b], {type: "image/png"})), 0); };
}
function imageElement(C) {
    const size = (name, k) => Object.defineProperty(C.prototype, name, {configurable: true, enumerable: true, get() { return load(this)[k]; }});
    size("naturalWidth", "w");
    size("naturalHeight", "h");
    for (const [name, k] of [["width", "w"], ["height", "h"]])
        Object.defineProperty(C.prototype, name, {configurable: true, enumerable: true, set(v) { this.setAttribute(name, Math.trunc(v) || 0); },
            get() { return side(this, name, pictures.get(this)?.[k] ?? 0); }});
    Object.defineProperty(C.prototype, "complete", {configurable: true, get() { return !this.src || !loading.has(this); }});
    C.prototype.decode = async function () { if (!load(this).w) refuse("The picture cannot be read", "EncodingError"); };
}
// The straight RGBA of what a texture can be made from: {w, h, bytes}, or null while a picture is not there.
let desk = null;
function pixelsOf(v) {
    if (v instanceof ImageData) return {w: v.width, h: v.height, bytes: v.data};
    const s = source(v);
    if (!s) return null;
    if (!desk) desk = document.createElement("canvas");
    desk.width = s.w; desk.height = s.h;
    const c = desk.getContext("2d");
    c.drawImage(v, 0, 0);
    try { return {w: s.w, h: s.h, bytes: c.getImageData(0, 0, s.w, s.h).data}; } finally { desk.width = 0; }
}
// WebGL has hundreds of constants and most pages never ask for it: it is made for the first context, or when one of
// its classes is looked for.
let gl = null;
const glNames = new Map();                 // the getters that stand for them until then
function withGl() {
    if (gl) return gl;
    const made = new Map();
    gl = webgl({host, native, id, core, define(name, C) { made.set(name, C); }, pixelsOf,
        // The canvas gets a picture of w x h.
        board(node, w, h, opaque) { native(6, new Uint8Array(new Float32Array([SIZE, w, h, opaque ? 1 : 0]).buffer), PAINT, node, 0, 0, ""); }});
    for (const [name, get] of glNames)     // unless the page has put something else there
        if (Object.getOwnPropertyDescriptor(globalThis, name)?.get === get) define(name, made.get(name));
    for (const [name, C] of made) glNames.set(name, C);
    return gl;
}
for (const name of ("WebGLRenderingContext WebGL2RenderingContext WebGLSampler WebGLTransformFeedback WebGLVertexArrayObject WebGLSync WebGLBuffer WebGLTexture WebGLFramebuffer WebGLRenderbuffer WebGLProgram WebGLShader WebGLUniformLocation " +
                    "WebGLActiveInfo WebGLShaderPrecisionFormat WebGLVertexArrayObjectOES").split(" ")) {
    const get = () => { withGl(); return glNames.get(name); };
    glNames.set(name, get);
    Object.defineProperty(globalThis, name, {configurable: true, get, set(v) { define(name, v); }});
}
const loading = new Set();
for (const C of [CanvasRenderingContext2D, CanvasGradient, CanvasPattern, Path2D, ImageData]) define(C.name, C);
return {
    flushAll, canvasElement, imageElement, has: e => pictures.get(e)?.url === e.src,
    // An attribute of `e` has been set or removed.
    changed(e, name) {
        if (e.localName === "canvas") { if (e[own] && (name === "width" || name === "height")) { if (e[own][core].finish) e[own][core].resize(); else size(e[own][core], e.width, e.height); } }
        else if (e.localName === "img" && name === "src") { loading.add(e); wanted(e); }
    },
    arrived(e) { loading.delete(e); },
};
})
