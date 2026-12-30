// WebGL 1 and a subset of WebGL 2 for a canvas, a part of canvas.js. What a script calls becomes a list of commands (numbers) for each context;
// gl.c checks them and calls the kernel's WebGL C API (docs/modules/webgl.md) when the list is long, when a script asks
// for something, and at the end of its turn. State is not kept here if that API can be asked for it.
(tools => {
"use strict";
const {host, native, id, core, define, pixelsOf, board} = tools;
const NEW = 113, RUN = 114, DATA = 115, ASK = 116, READ = 117, SHOW = 118;
const LONG = 8192, FULL = LONG - 17, MAX = 512;                           // the largest target of the C API, each way
const INVALID_ENUM = 0x500, INVALID_VALUE = 0x501, INVALID_OPERATION = 0x502;
// As in gl.c.
const [ACTIVE, ATTACH, BUFFER, FRAMEBUFFER, RENDERBUFFER, TEXTURE, BLEND_COLOR, BLEND_EQUATION, BLEND_FUNC, CLEAR, CLEAR_COLOR, CLEAR_DEPTH, CLEAR_STENCIL,
       COLOR_MASK, COMPILE, CULL, DELETE, DEPTH_FUNC, DEPTH_MASK, DEPTH_RANGE, DETACH, CAP, ARRAY, DRAW, ELEMENTS, FB_RENDERBUFFER, FB_TEXTURE,
       FRONT, MIPMAP, LINE, LINK, STORE, OFFSET, STORAGE, SCISSOR, STENCIL_FUNC, STENCIL_MASK, STENCIL_OP, PARAMETER, UNIFORM, USE, VALIDATE,
       ATTRIB, POINTER, VIEWPORT, ARRAYS, DIVISOR, DRAW_ALL, ELEMENTS_ALL, COPY, COPY_PART, COVERAGE, HINT] = Array.from({length: 53}, (_, i) => i);
// How many numbers follow each; after those of UNIFORM, its values.
const COUNT = [1, 2, 2, 2, 2, 2, 4, 2, 4, 1, 4, 1, 1, 4, 1, 1, 2, 1, 1, 2, 2, 2, 2, 3, 4, 4, 5, 1, 1, 1, 1, 2, 2, 4, 4, 4, 2, 4, 3, 3, 1, 1, 5, 6, 4, 1, 2, 4, 5, 7, 8, 2, 2];
const [ERROR, CREATE, SHADER, SOURCE, SHADER_IV, PROGRAM_IV, SHADER_LOG, PROGRAM_LOG, UNIFORM_AT, ATTRIB_AT, BIND_ATTRIB, ACTIVE_UNIFORM, ACTIVE_ATTRIB,
       STATUS, INTEGERS, FLOATS, ENABLED, LOST, IS, BUFFER_IV, ATTACHMENT, RENDERBUFFER_IV, PARAMETER_IV, VERTEX_IV, VERTEX_NOW, VERTEX_AT, ATTACHED, VALUE] =
       Array.from({length: 28}, (_, i) => i);

// ---- objects ----
class WebGLObject { constructor(c, name) { Object.defineProperty(this, core, {value: {c, name, gone: false, bound: false}}); } }
class WebGLBuffer extends WebGLObject {}
class WebGLTexture extends WebGLObject {}
class WebGLFramebuffer extends WebGLObject {}
class WebGLRenderbuffer extends WebGLObject {}
class WebGLProgram extends WebGLObject {}
class WebGLShader extends WebGLObject {}
class WebGLVertexArrayObjectOES extends WebGLObject {}
class WebGLVertexArrayObject extends WebGLVertexArrayObjectOES {}
class WebGLSampler extends WebGLObject {}
class WebGLTransformFeedback extends WebGLObject {}
const KINDS = [["Buffer", WebGLBuffer], ["Texture", WebGLTexture], ["Framebuffer", WebGLFramebuffer], ["Renderbuffer", WebGLRenderbuffer], ["Program", WebGLProgram], ["Shader", WebGLShader],
    ["VertexArrayOES", WebGLVertexArrayObjectOES], ["Sampler", WebGLSampler], ["TransformFeedback", WebGLTransformFeedback]];
class WebGLUniformLocation { constructor(c, at, program) { Object.defineProperty(this, core, {value: {c, at, program}}); } }
class WebGLActiveInfo { constructor(size, type, name) { Object.assign(this, {size, type, name}); } }
class WebGLShaderPrecisionFormat { constructor(a, b, precision) { Object.assign(this, {rangeMin: a, rangeMax: b, precision}); } }

// ---- the list ----
const all = new Set();
const waiting = new Set();
// The size of the picture for a canvas: the same, unless it is too large.
function measure(c) {
    const w = Math.max(1, c.canvas.width), h = Math.max(1, c.canvas.height), k = Math.min(1, MAX / w, MAX / h);
    return [Math.max(1, Math.round(w * k)), Math.max(1, Math.round(h * k)), w, h];
}
// The canvas takes pictures of this size; drawImage() of canvas.js counts in it.
function show(c, w, h) { c.tw = w; c.th = h; board(c.node, w, h, !c.alpha); }
function begin(c) {
    // Late, so that a script can still give the canvas its size.
    if (c.at !== undefined) return c.at >= 0;
    let [tw, th, w, h] = measure(c);
    const kind = (c.es ? 8 : 0) | (c.keep ? 1 : 0) | (c.alpha ? 2 : 0) | (c.multiplied ? 0 : 4) | (c.antialias ? 16 : 0);
    c.at = host(NEW, tw, th, kind, `${w} ${h}`);
    if (c.at < 0 && tw * th > 90000) {                    // no memory: a quarter of it
        tw = tw + 1 >> 1; th = th + 1 >> 1;
        c.at = host(NEW, tw, th, kind, `${w} ${h}`);
    }
    if (c.at < 0) { console.error("WebGL: no context"); return false; }
    all.add(c);
    show(c, tw, th);
    return true;
}
function run(c) {
    if (!c.n) return;
    const bytes = new Uint8Array(c.i.buffer, 0, c.n * 4);
    c.n = 0;
    if (begin(c)) native(6, bytes, RUN, c.at, 0, 0, "");
}
// Room for a command of up to 16 numbers.
function room(c) {
    if (c.n > FULL) run(c);
    if (!c.n) waiting.add(c);                             // it stays there while the list has something
    return c.n;
}
// By how many numbers follow, and written out: a page makes thousands of these calls for a frame, and in the engine each step counts.
function put1(c, op, a) {
    const n = c.n && c.n <= FULL ? c.n : room(c), i = c.i;
    i[n] = op; i[n + 1] = a;
    c.n = n + 2;
}
function put2(c, op, a, b) {
    const n = c.n && c.n <= FULL ? c.n : room(c), i = c.i;
    i[n] = op; i[n + 1] = a; i[n + 2] = b;
    c.n = n + 3;
}
function put3(c, op, a, b, d) {
    const n = c.n && c.n <= FULL ? c.n : room(c), i = c.i;
    i[n] = op; i[n + 1] = a; i[n + 2] = b; i[n + 3] = d;
    c.n = n + 4;
}
function put4(c, op, a, b, d, e) {
    const n = c.n && c.n <= FULL ? c.n : room(c), i = c.i;
    i[n] = op; i[n + 1] = a; i[n + 2] = b; i[n + 3] = d; i[n + 4] = e;
    c.n = n + 5;
}
function putAll(c, op, ...v) {
    let n = room(c);
    c.i[n] = op;
    for (const x of v) c.i[++n] = x;
    c.n += v.length + 1;
}
function finish(c, snapshot = false) {
    waiting.delete(c);
    run(c);
    if (c.at >= 0) native(6, null, SHOW, c.at, c.node, snapshot ? -1 : 0, "");
}
function resize(c) {
    if (!(c.at >= 0)) return;
    run(c);
    const [tw, th, w, h] = measure(c);
    if (native(6, null, SHOW, c.at, c.node, 1, `${w} ${h} ${tw} ${th}`) === 1) show(c, tw, th);
    waiting.add(c);
}
function ask(c, what, a = 0, s = "", more = 0) { run(c); return begin(c) ? host(ASK, c.at, what, a, s, String(more)) : null; }
function send(c, kind, bytes, ...numbers) { run(c); if (begin(c)) native(6, bytes, DATA, c.at, kind, bytes ? 1 : 0, numbers.join(" ")); }
const wrong = (c, error) => { c.error ||= error; };
// The name of an object that a script passes: 0 for none, -1 if it is not one for `c`.
function nameOf(c, o, C) {
    if (o === null || o === undefined) return 0;
    if (!(o instanceof C)) throw new TypeError(`Not a ${C.name}`);
    const k = o[core];
    if (k.c === c && !k.gone) return k.name;
    wrong(c, INVALID_OPERATION);
    return -1;
}
// The object of a name that the C API says is in use.
const objectOf = (c, kind, name) => name > 0 ? c.named[kind].get(name) ?? null : null;
const bytesOf = v => v instanceof ArrayBuffer ? new Uint8Array(v) : ArrayBuffer.isView(v) ? new Uint8Array(v.buffer, v.byteOffset, v.byteLength) : null;

// ---- the context ----
class WebGLRenderingContext {
    constructor(canvas, o) {
        if (!canvas || !(core in canvas)) throw new TypeError("Illegal constructor");
        const antialias = o?.antialias;
        const i = new Int32Array(LONG), c = {canvas, es: new.target === WebGL2RenderingContext, node: canvas[id], at: undefined, keep: !!o?.preserveDrawingBuffer, alpha: o?.alpha !== false,
            multiplied: o?.premultipliedAlpha !== false, antialias: antialias === undefined || !!antialias,
            i, f: new Float32Array(i.buffer), n: 0,
            error: 0, array: null, named: KINDS.map(() => new Map()), extensions: new Map(),
            store: {0x0CF5: 4, 0x0D05: 4, 0x9240: false, 0x9241: false, 0x9243: 0x9244}};
        c.finish = () => finish(c, true);                 // drawImage or toDataURL can precede more draws
        c.resize = () => resize(c);
        Object.defineProperties(this, {canvas: {value: canvas, enumerable: true}, [core]: {value: c}});
    }
    get drawingBufferWidth() { return this.canvas.width; }
    get drawingBufferHeight() { return this.canvas.height; }
    getContextAttributes() {
        const c = this[core], {alpha, multiplied, keep} = c;
        // Ask about the default target even if the page has a texture bound.
        // Reading attributes alone must not consume one of the lazy context slots.
        const antialias = c.antialias && !keep && (c.at === undefined
            ? host(NEW, 0, 0, 16, "1 1") === 1 : ask(c, ENABLED, 0x809D) === 1);
        return {alpha, antialias, depth: true, stencil: true, premultipliedAlpha: multiplied, preserveDrawingBuffer: keep,
                powerPreference: "default", failIfMajorPerformanceCaveat: false, desynchronized: false};
    }
    isContextLost() { const c = this[core]; return c.at < 0 || (c.at >= 0 && ask(c, LOST) === 1); }
    getError() { const c = this[core], e = c.error; c.error = 0; return e || ask(c, ERROR) || 0; }
    getSupportedExtensions() { const {es} = this[core]; return Object.keys(EXTENSIONS).filter(k => !es || !WITHIN.has(k)); }
    getExtension(name) {
        const c = this[core], key = this.getSupportedExtensions().find(k => k.toLowerCase() === String(name).toLowerCase());
        if (!key) return null;
        if (!c.extensions.has(key)) c.extensions.set(key, EXTENSIONS[key](c));
        return c.extensions.get(key);
    }
    flush() {}
    finish() { run(this[core]); }

    // ---- buffers ----
    bindBuffer(target, b) {
        const c = this[core], n = nameOf(c, b, WebGLBuffer);
        if (n < 0) return;
        if (target === 0x8892) c.array = b ?? null; else if (target !== 0x8893 && !(c.es && (target === 0x8A11 || target === 0x8C8E))) return wrong(c, INVALID_ENUM);
        put2(c, BUFFER, target, n);
    }
    bufferData(target, v, usage) {
        const c = this[core], bytes = bytesOf(v);
        if (v === null) return wrong(c, INVALID_VALUE);
        send(c, 0, bytes, target | 0, usage | 0, bytes ? 0 : Math.trunc(v) || 0);
    }
    bufferSubData(target, at, v) {
        const bytes = bytesOf(v);
        if (!bytes) throw new TypeError("Not bytes");
        if (at < 0) return wrong(this[core], INVALID_VALUE);
        send(this[core], 1, bytes, target | 0, Math.trunc(at) || 0);
    }
    vertexAttribPointer(index, size, type, normalized, stride, offset) {
        const c = this[core];
        if (offset < 0 || offset > 0x7fffffff || !(index >= 0 && index < 8)) return wrong(c, INVALID_VALUE);
        const bytes = type === 0x1406 ? 4 : type === 0x1400 || type === 0x1401 ? 1 : type === 0x1402 || type === 0x1403 ? 2 : 0;
        if (!bytes) return wrong(c, INVALID_ENUM);
        if (stride % bytes || offset % bytes || (!c.array && offset)) return wrong(c, INVALID_OPERATION);
        if (!c.array) return;
        const n = c.n && c.n <= FULL ? c.n : room(c), i = c.i;
        i[n] = POINTER; i[n + 1] = index; i[n + 2] = size; i[n + 3] = type; i[n + 4] = normalized ? 1 : 0; i[n + 5] = stride; i[n + 6] = offset;
        c.n = n + 7;
    }
    enableVertexAttribArray(i) { put2(this[core], ARRAY, i, 1); }
    disableVertexAttribArray(i) { put2(this[core], ARRAY, i, 0); }
    vertexAttrib4f(i, x, y, z, w) {
        const c = this[core], n = room(c);
        c.i[n] = ATTRIB; c.i[n + 1] = i; c.f[n + 2] = x; c.f[n + 3] = y; c.f[n + 4] = z; c.f[n + 5] = w;
        c.n += 6;
    }
    drawArrays(mode, first, count) { put3(this[core], DRAW, mode, first, count); }
    drawElements(mode, count, type, offset) {
        const c = this[core];
        if (offset < 0) return wrong(c, INVALID_VALUE);
        put4(c, ELEMENTS, mode, count, type, offset);
    }

    // ---- shaders ----
    createShader(type) {
        const c = this[core], n = ask(c, SHADER, type);
        if (!n) return null;
        const s = new WebGLShader(c, n);
        s[core].source = "";
        c.named[5].set(n, s);
        return s;
    }
    getShaderSource(s) {                                  // also of one that is deleted, as long as a program has it
        if (s instanceof WebGLShader && s[core].c === this[core] && isObject(this[core], 5, s, true)) return s[core].source;
        return nameOf(this[core], s, WebGLShader), null;
    }
    shaderSource(s, text) {
        const c = this[core], n = nameOf(c, s, WebGLShader);
        if (n > 0) ask(c, SOURCE, n, s[core].source = String(text));
    }
    getShaderParameter(s, what) {
        const c = this[core], n = nameOf(c, s, WebGLShader);
        if (n <= 0) return null;
        const v = ask(c, SHADER_IV, n, "", what);
        return what === 0x8B4F ? v : what === 0x8B81 || what === 0x8B80 ? v === 1 : null;
    }
    getShaderInfoLog(s) { const c = this[core], n = nameOf(c, s, WebGLShader); return n > 0 ? ask(c, SHADER_LOG, n) || "" : null; }
    getShaderPrecisionFormat(stage, kind) {
        if ((stage !== 0x8B30 && stage !== 0x8B31) || !(kind >= 0x8DF0 && kind <= 0x8DF5)) { wrong(this[core], INVALID_ENUM); return null; }
        return kind < 0x8DF3 ? new WebGLShaderPrecisionFormat(127, 127, 23) : new WebGLShaderPrecisionFormat(31, 30, 0);
    }
    attachShader(p, s) { this.#pair(ATTACH, p, s); }
    detachShader(p, s) { this.#pair(DETACH, p, s); }
    #pair(op, p, s) {
        const c = this[core], a = nameOf(c, p, WebGLProgram), b = nameOf(c, s, WebGLShader);
        if (a > 0 && b > 0) put2(c, op, a, b);
    }
    bindAttribLocation(p, i, name) {
        const c = this[core], n = nameOf(c, p, WebGLProgram);
        if (n > 0) ask(c, BIND_ATTRIB, n, String(name), i | 0);
    }
    useProgram(p) {
        const c = this[core], n = nameOf(c, p, WebGLProgram);
        if (n < 0) return;
        put1(c, USE, n);
    }
    getProgramParameter(p, what) {
        const c = this[core], n = nameOf(c, p, WebGLProgram);
        if (n <= 0) return null;
        const v = ask(c, PROGRAM_IV, n, "", what);
        return [0x8B82, 0x8B83, 0x8B80].includes(what) ? v === 1 : ([0x8B85, 0x8B86, 0x8B89].includes(what) || c.es && [0x8A36, 0x8C83, 0x8C7F].includes(what)) ? v : null;
    }
    getProgramInfoLog(p) { const c = this[core], n = nameOf(c, p, WebGLProgram); return n > 0 ? ask(c, PROGRAM_LOG, n) || "" : null; }
    getAttribLocation(p, name) { const c = this[core], n = nameOf(c, p, WebGLProgram); return n > 0 ? ask(c, ATTRIB_AT, n, String(name)) ?? -1 : -1; }
    getUniformLocation(p, name) {
        const c = this[core], n = nameOf(c, p, WebGLProgram), at = n > 0 ? ask(c, UNIFORM_AT, n, String(name)) ?? -1 : -1;
        return at < 0 ? null : new WebGLUniformLocation(c, at, p);
    }
    getUniform(p, l) {
        const c = this[core], n = nameOf(c, p, WebGLProgram);
        if (n <= 0) return null;
        if (!(l instanceof WebGLUniformLocation)) throw new TypeError("Not a WebGLUniformLocation");
        if (l[core].program !== p) { wrong(c, INVALID_OPERATION); return null; }
        const v = ask(c, VALUE, n, "", l[core].at);
        if (!v) return null;
        const [type, ...x] = v.split(" ").map(Number);
        if (type >= 0x8B56 && type <= 0x8B59) return type === 0x8B56 ? x[0] !== 0 : x.map(Boolean);
        return x.length < 2 ? x[0] : type >= 0x8DC6 && type <= 0x8DC8 ? new Uint32Array(x) : type >= 0x8B53 && type <= 0x8B55 ? new Int32Array(x) : new Float32Array(x);
    }
    getAttachedShaders(p) {
        const c = this[core], n = nameOf(c, p, WebGLProgram);
        return n > 0 ? (ask(c, ATTACHED, n) || "").split(" ").filter(Boolean).map(x => objectOf(c, 5, +x)) : null;
    }
    getActiveUniform(p, i) { return this.#active(ACTIVE_UNIFORM, p, i); }
    getActiveAttrib(p, i) { return this.#active(ACTIVE_ATTRIB, p, i); }
    #active(what, p, i) {
        const c = this[core], n = nameOf(c, p, WebGLProgram), v = n > 0 ? ask(c, what, n, "", i | 0) : null;
        if (!v) return null;
        const [size, type, name] = v.split(" ");
        return new WebGLActiveInfo(+size, +type, name);
    }

    // ---- textures and targets ----
    activeTexture(unit) {
        const c = this[core];
        if (!(unit >= 0x84C0 && unit < 0x84C0 + UNITS)) return wrong(c, INVALID_ENUM);
        put1(c, ACTIVE, unit);
    }
    bindTexture(target, t) {
        const c = this[core], n = nameOf(c, t, WebGLTexture);
        if (n < 0) return;
        if (target !== 0x0DE1 && target !== 0x8513 && !(c.es && (target === 0x806F || target === 0x8C1A))) return wrong(c, INVALID_ENUM);
        put2(c, TEXTURE, target, n);
    }
    copyTexImage2D(target, level, format, x, y, w, h, border) {
        if (border) wrong(this[core], INVALID_VALUE); else putAll(this[core], COPY, target, level, format, x, y, w, h);
    }
    copyTexSubImage2D(target, level, tx, ty, x, y, w, h) { putAll(this[core], COPY_PART, target, level, tx, ty, x, y, w, h); }
    getTexParameter(target, name) {
        const result = this.#answer(PARAMETER_IV, target, name);
        return name === 0x912F && result !== null ? !!result : result;
    }
    texParameteri(target, name, v) { put3(this[core], PARAMETER, target, name, v); }
    pixelStorei(name, v) {
        const c = this[core];
        if (!(name in c.store)) return wrong(c, INVALID_ENUM);
        if (name === 0x0CF5 || name === 0x0D05) { if (![1, 2, 4, 8].includes(v)) return wrong(c, INVALID_VALUE); c.store[name] = v; }
        else c.store[name] = name === 0x9243 ? v : !!v;
        if (name !== 0x0D05 && name !== 0x9243) put2(c, STORE, name, v);
    }
    texImage2D(target, level, internal, ...a) {
        const c = this[core];
        if (a.length < 4) {
            const [format, type, from] = a;
            if (internal !== format && !(c.es && sizedFormat(internal) === format)) return wrong(c, INVALID_OPERATION);
            return this.#picture(2, target, level, 0, 0, format, type, from, internal);
        }
        const [w, h, border, format, type, v] = a;
        if (border) return wrong(c, INVALID_VALUE);
        if (internal !== format && !(c.es && sizedFormat(internal) === format)) return wrong(c, INVALID_OPERATION);
        if (v !== null && v !== undefined && !ArrayBuffer.isView(v)) throw new TypeError("Not bytes");
        send(c, 2, v ? bytesOf(v) : null, target | 0, level | 0, 0, 0, w | 0, h | 0, format | 0, type | 0, SRGB.has(internal) ? internal : 0);
    }
    texSubImage2D(target, level, x, y, ...a) {
        if (a.length < 4) return this.#picture(3, target, level, x, y, ...a);
        const [w, h, format, type, v] = a;
        if (!ArrayBuffer.isView(v)) return wrong(this[core], INVALID_VALUE);
        send(this[core], 3, bytesOf(v), target | 0, level | 0, x | 0, y | 0, w | 0, h | 0, format | 0, type | 0);
    }
    // Of an <img>, a canvas or ImageData. It is stored with 8 bits a channel, whatever `type` says.
    #picture(kind, target, level, x, y, format, type, from, internal = 0) {
        const c = this[core], p = pixelsOf(from);
        if (!p) return;
        let {bytes} = p;
        const n = p.w * p.h;
        if (format !== 0x1908 && format !== 0x1907) {
            const pair = format === 0x190A, one = new Uint8Array(pair ? n * 2 : n);
            if (!pair && format !== 0x1909 && format !== 0x1906) return wrong(c, INVALID_ENUM);
            for (let i = 0; i < n; i++) if (pair) { one[2 * i] = bytes[4 * i]; one[2 * i + 1] = bytes[4 * i + 3]; } else one[i] = bytes[4 * i + (format === 0x1906 ? 3 : 0)];
            bytes = one;
        } else if (format === 0x1907) {
            const rgb = new Uint8Array(n * 3);
            for (let i = 0, j = 0; j < rgb.length; i += 4) { rgb[j++] = bytes[i]; rgb[j++] = bytes[i + 1]; rgb[j++] = bytes[i + 2]; }
            bytes = rgb;
        }
        const align = c.store[0x0CF5];
        if (align !== 1) put2(c, STORE, 0x0CF5, 1);
        send(c, kind, bytesOf(bytes), target | 0, level | 0, x | 0, y | 0, p.w, p.h, format, 0x1401, ...(kind === 2 ? [SRGB.has(internal) ? internal : 0] : []));
        if (align !== 1) put2(c, STORE, 0x0CF5, align);
    }
    bindFramebuffer(target, b) {
        const c = this[core], n = nameOf(c, b, WebGLFramebuffer);
        if (n < 0) return;
        if (target !== 0x8D40 && !(c.es && (target === 0x8CA8 || target === 0x8CA9))) return wrong(c, INVALID_ENUM);
        put2(c, FRAMEBUFFER, target, n);
    }
    bindRenderbuffer(target, b) {
        const c = this[core], n = nameOf(c, b, WebGLRenderbuffer);
        if (n < 0) return;
        if (target !== 0x8D41) return wrong(c, INVALID_ENUM);
        put2(c, RENDERBUFFER, target, n);
    }
    renderbufferStorage(target, format, w, h) {
        put4(this[core], STORAGE, target, format, w, h);
    }
    framebufferRenderbuffer(target, at, kind, b) {
        const c = this[core], n = nameOf(c, b, WebGLRenderbuffer);
        if (n >= 0) put4(c, FB_RENDERBUFFER, target, at, kind, n);
    }
    framebufferTexture2D(target, at, kind, t, level) {
        const c = this[core], n = nameOf(c, t, WebGLTexture);
        if (n >= 0) putAll(c, FB_TEXTURE, target, at, kind, n, level);
    }
    getRenderbufferParameter(target, name) {
        const v = this.#answer(RENDERBUFFER_IV, target, name);
        return name !== 0x8D44 ? v : v === 0x8058 ? 0x8056 : v === 0x88F0 ? 0x84F9 : v;       // as WebGL 1 calls them
    }
    getFramebufferAttachmentParameter(target, at, name) {
        const v = this.#answer(ATTACHMENT, target, `${at | 0} ${name | 0}`);
        return name !== 0x8CD1 || !v ? v : objectOf(this[core], this.#answer(ATTACHMENT, target, `${at | 0} ${0x8CD0}`) === 0x1702 ? 1 : 3, v);
    }
    checkFramebufferStatus(target) { return ask(this[core], STATUS, target) || 0; }
    readPixels(x, y, w, h, format, type, into) {
        const c = this[core];
        if (!ArrayBuffer.isView(into) || w < 0 || h < 0) return wrong(c, INVALID_VALUE);
        if (format !== 0x1908 || type !== 0x1401) return wrong(c, INVALID_OPERATION);
        if (into.byteLength < w * h * 4) return wrong(c, INVALID_OPERATION);
        run(c);
        const got = begin(c) ? native(6, null, READ, c.at, 0, 0, `${x | 0} ${y | 0} ${w | 0} ${h | 0}`) : null;
        if (got && typeof got === "object") bytesOf(into).set(new Uint8Array(got));
    }

    // ---- state ----
    // One number, or null if it is not to be had: the error stays for getError().
    #answer(what, target, name) {
        const c = this[core], e = c.error || ask(c, ERROR) || 0, v = ask(c, what, target | 0, "", name), after = ask(c, ERROR) || 0;
        c.error = e || after;
        return after ? null : v;
    }
    getBufferParameter(target, name) { return this.#answer(BUFFER_IV, target, name); }
    getVertexAttrib(i, name) {
        if (name === 0x8626) return i >= 0 && i < 8 ? new Float32Array(ask(this[core], VERTEX_NOW, i).split(" ")) : (wrong(this[core], INVALID_VALUE), null);
        const v = this.#answer(VERTEX_IV, i, name);
        return v === null ? v : name === 0x889F ? objectOf(this[core], 0, v) : name === 0x8622 || name === 0x886A ? v !== 0 : v;
    }
    getVertexAttribOffset(i, name) { return this.#answer(VERTEX_AT, i, name) ?? 0; }
    blendEquation(m) { put2(this[core], BLEND_EQUATION, m, m); }
    blendFunc(s, d) { put4(this[core], BLEND_FUNC, s, d, s, d); }
    enable(cap) { put2(this[core], CAP, cap, 1); }
    disable(cap) { put2(this[core], CAP, cap, 0); }
    isEnabled(cap) { return ask(this[core], ENABLED, cap) === 1; }
    stencilFunc(f, r, m) { put4(this[core], STENCIL_FUNC, 0x408, f, r, m); }
    stencilMask(m) { put2(this[core], STENCIL_MASK, 0x408, m); }
    stencilOp(a, b, d) { put4(this[core], STENCIL_OP, 0x408, a, b, d); }
    getParameter(name) {
        const c = this[core], fixed = FIXED[name];
        if (fixed !== undefined) return Array.isArray(fixed) ? new (name === 0x0D3A ? Int32Array : name === 0x86A3 ? Uint32Array : Float32Array)(fixed) : fixed;
        if (name in c.store) return c.store[name];
        switch (name) {
        case 0x0D52: case 0x0D53: case 0x0D54: return c.alpha ? 8 : name === 0x0D53 ? 6 : 5;
        }
        const of = BOUND[name];
        if (of !== undefined) return objectOf(c, of, +(ask(c, INTEGERS, name) || "0").split(" ")[0]);
        if (CAPS.has(name)) return this.isEnabled(name);
        const kind = STATE[name];
        if (!kind) { wrong(c, INVALID_ENUM); return null; }
        const v = (ask(c, kind[0] === "f" ? FLOATS : INTEGERS, name) || "0 0 0 0").split(" ").map(Number);
        return kind === "i" || kind === "f" ? v[0] : kind === "u" ? v[0] >>> 0 : kind === "b" ? v[0] !== 0 : kind === "b4" ? v.map(Boolean)
            : kind === "i4" ? new Int32Array(v) : new Float32Array(v.slice(0, +kind[1]));
    }
}
const proto = WebGLRenderingContext.prototype;
const method = (name, value) => Object.defineProperty(proto, name, {value, writable: true, configurable: true});

// Calls with nothing but numbers: integers, then floats.
for (const [name, op] of [["blendEquationSeparate", BLEND_EQUATION], ["blendFuncSeparate", BLEND_FUNC], ["clear", CLEAR], ["clearStencil", CLEAR_STENCIL],
    ["colorMask", COLOR_MASK], ["cullFace", CULL], ["depthFunc", DEPTH_FUNC], ["depthMask", DEPTH_MASK], ["frontFace", FRONT], ["generateMipmap", MIPMAP], ["hint", HINT],
    ["scissor", SCISSOR], ["stencilFuncSeparate", STENCIL_FUNC], ["stencilMaskSeparate", STENCIL_MASK], ["stencilOpSeparate", STENCIL_OP], ["viewport", VIEWPORT]])
    method(name, COUNT[op] === 1 ? function (a) { put1(this[core], op, a); } : COUNT[op] === 2 ? function (a, b) { put2(this[core], op, a, b); } :
        COUNT[op] === 3 ? function (a, b, d) { put3(this[core], op, a, b, d); } : function (a, b, d, e) { put4(this[core], op, a, b, d, e); });
for (const [name, op] of [["blendColor", BLEND_COLOR], ["clearColor", CLEAR_COLOR], ["clearDepth", CLEAR_DEPTH], ["depthRange", DEPTH_RANGE], ["lineWidth", LINE],
    ["polygonOffset", OFFSET]])
    method(name, function (a, b, d, e) {
        const c = this[core], at = room(c), f = c.f;
        c.i[at] = op; f[at + 1] = a; f[at + 2] = b; f[at + 3] = d; f[at + 4] = e;
        c.n += COUNT[op] + 1;
    });
for (const [name, op] of [["compileShader", COMPILE], ["linkProgram", LINK], ["validateProgram", VALIDATE]])
    method(name, function (o) {
        const c = this[core], n = nameOf(c, o, op === COMPILE ? WebGLShader : WebGLProgram);
        if (n > 0) put1(c, op, n);
    });
const makeObject = (c, kind) => {
    const n = ask(c, CREATE, kind);
    if (!(n > 0)) return null;
    const o = kind === 6 && c.es ? new WebGLVertexArrayObject(c, n) : new KINDS[kind][1](c, n);
    c.named[kind].set(n, o);
    return o;
};
const deleteObject = (c, kind, o) => {
    if (!o || o[core]?.gone) return;
    const n = nameOf(c, o, KINDS[kind][1]);
    if (n <= 0) return;
    o[core].gone = true;                                  // it keeps its name while it is in use
    put2(c, DELETE, kind, n);
    if (c.array === o) c.array = null;
};
const isObject = (c, kind, o, gone) => o instanceof KINDS[kind][1] && o[core].c === c && (gone || !o[core].gone) && ask(c, IS, kind, "", o[core].name) === 1;
KINDS.forEach(([name], kind) => {
    if (kind > 5) return;
    if (kind < 5) method("create" + name, function () { return makeObject(this[core], kind); });
    method("delete" + name, function (o) { deleteObject(this[core], kind, o); });
    method("is" + name, function (o) { return isObject(this[core], kind, o); });
});
// What WebGL 2 has without asking.
const WITHIN = new Set(["ANGLE_instanced_arrays", "EXT_blend_minmax", "OES_standard_derivatives", "OES_texture_float", "OES_texture_half_float", "OES_texture_half_float_linear",
    "OES_element_index_uint", "OES_vertex_array_object"]);
const EXTENSIONS = {
    ANGLE_instanced_arrays: c => ({
        VERTEX_ATTRIB_ARRAY_DIVISOR_ANGLE: 0x88FE,
        drawArraysInstancedANGLE(mode, first, count, n) { put4(c, DRAW_ALL, mode, first, count, n); },
        drawElementsInstancedANGLE(mode, count, type, offset, n) { if (offset < 0) wrong(c, INVALID_VALUE); else putAll(c, ELEMENTS_ALL, mode, count, type, offset, n); },
        vertexAttribDivisorANGLE(i, n) { put2(c, DIVISOR, i, n); },
    }),
    WEBGL_debug_renderer_info: () => ({UNMASKED_VENDOR_WEBGL: 0x9245, UNMASKED_RENDERER_WEBGL: 0x9246}),
    EXT_blend_minmax: () => ({MIN_EXT: 0x8007, MAX_EXT: 0x8008}),
    OES_standard_derivatives: () => ({FRAGMENT_SHADER_DERIVATIVE_HINT_OES: 0x8B8B}),
    OES_texture_float: () => ({}),
    OES_texture_float_linear: () => ({}),
    OES_texture_half_float: () => ({HALF_FLOAT_OES: 0x8D61}),
    OES_texture_half_float_linear: () => ({}),
    OES_element_index_uint: () => ({}),
    OES_vertex_array_object: c => ({
        VERTEX_ARRAY_BINDING_OES: 0x85B5,
        createVertexArrayOES: () => makeObject(c, 6),
        deleteVertexArrayOES(o) { deleteObject(c, 6, o); },
        isVertexArrayOES: o => isObject(c, 6, o),
        bindVertexArrayOES(o) { const n = nameOf(c, o, WebGLVertexArrayObjectOES); if (n >= 0) put1(c, ARRAYS, n); },
    }),
};
// Uniforms: kind as in gl.c (1 to 4 floats, 5 to 8 for 1 to 4 integers, 9, 10 and 16 a matrix of 3, 2 and 4 rows).
// Where a uniform is, or -1.  Only what this file made has a [core] with `c` and `at` in it.
function placeOf(c, l) {
    if (l) { const k = l[core]; if (k && k.c === c && k.at >= 0) return k.at; }
    if (l === null || l === undefined) return -1;
    if (!(l instanceof WebGLUniformLocation)) throw new TypeError("Not a WebGLUniformLocation");
    const k = l[core];
    if (k.c === c) return k.at;
    wrong(c, INVALID_OPERATION);
    return -1;
}
// How many numbers a value of each kind has, as numbers_of() in gl.c.
const EACH = [0, 1, 2, 3, 4, 1, 2, 3, 4, 9, 4, 1, 2, 3, 4, 0, 16];
function uniform(c, l, kind, v) {
    const at = placeOf(c, l);
    if (at < 0) return;
    const each = EACH[kind], size = v.length | 0;        // of a typed array it is no small integer in the engine, and c.n would not be one either
    let count = 1;
    if (size !== each) {
        count = size / each;
        if (!size || !Number.isInteger(count) || size > 2048) return wrong(c, INVALID_VALUE);
    }
    if (c.n + 4 + size > LONG) run(c);
    if (!c.n) waiting.add(c);
    const n = c.n, i = c.i;
    i[n] = UNIFORM; i[n + 1] = at; i[n + 2] = kind; i[n + 3] = count;
    const to = kind > 4 && kind < 9 || kind > 10 && kind < 15 ? i : c.f;
    if (size === 3) { to[n + 4] = v[0]; to[n + 5] = v[1]; to[n + 6] = v[2]; } else to.set(v, n + 4);
    c.n = n + 4 + size;
}
for (let k = 1; k < 5; k++) {
    method(`uniform${k}fv`, function (l, v) { uniform(this[core], l, k, v); });
    method(`uniform${k}iv`, function (l, v) { uniform(this[core], l, 4 + k, v); });
    method(`vertexAttrib${k}fv`, function (i, v) { this.vertexAttrib4f(i, v[0], k > 1 ? v[1] : 0, k > 2 ? v[2] : 0, k > 3 ? v[3] : 1); });
    if (k < 4) method(`vertexAttrib${k}f`, function (i, x, y, z) { this.vertexAttrib4f(i, x, k > 1 ? y : 0, k > 2 ? z : 0, 1); });
}
// The values one by one; what is missing becomes NaN or 0 in the list.
for (const [letter, first] of [["f", 0], ["i", 4]]) {
    const list = letter === "f" ? c => c.f : c => c.i;
    const head = (c, at, k) => {
        const n = c.n && c.n <= FULL ? c.n : room(c), i = c.i;
        i[n] = UNIFORM; i[n + 1] = at; i[n + 2] = first + k; i[n + 3] = 1;
        c.n = n + 4 + k;
        return n + 4;
    };
    method("uniform1" + letter, function (l, x) { const c = this[core], at = placeOf(c, l); if (at >= 0) { const n = head(c, at, 1); list(c)[n] = x; } });
    method("uniform2" + letter, function (l, x, y) { const c = this[core], at = placeOf(c, l); if (at >= 0) { const n = head(c, at, 2), v = list(c); v[n] = x; v[n + 1] = y; } });
    method("uniform3" + letter, function (l, x, y, z) { const c = this[core], at = placeOf(c, l); if (at >= 0) { const n = head(c, at, 3), v = list(c); v[n] = x; v[n + 1] = y; v[n + 2] = z; } });
    method("uniform4" + letter, function (l, x, y, z, w) {
        const c = this[core], at = placeOf(c, l);
        if (at >= 0) { const n = head(c, at, 4), v = list(c); v[n] = x; v[n + 1] = y; v[n + 2] = z; v[n + 3] = w; }
    });
}
for (const [name, k] of [["uniformMatrix2fv", 10], ["uniformMatrix3fv", 9], ["uniformMatrix4fv", 16]])
    method(name, function (l, turned, v) { if (turned) wrong(this[core], INVALID_VALUE); else uniform(this[core], l, k, v); });
// A frame of three.js has thousands of these calls: the usual ones do not run a script (lib/oxide/page_gl.rs).
for (const [name, length, form, kind] of [...[1, 2, 3, 4].flatMap(k => [[`uniform${k}fv`, 2, 0, k], [`uniform${k}f`, 1 + k, 2, k], [`uniform${k}i`, 1 + k, 3, 4 + k]]),
    ["uniformMatrix2fv", 3, 1, 10], ["uniformMatrix3fv", 3, 1, 9], ["uniformMatrix4fv", 3, 1, 16]])
    method(name, native(7, proto[name], core, name, length, form, UNIFORM, kind, EACH[kind]));
// The regular draw calls write integers to the same list. The methods above
// still handle conversions, JS-side errors and starting or flushing a list.
for (const [name, op] of [["drawArrays", DRAW], ["drawElements", ELEMENTS]])
    method(name, native(7, proto[name], core, name, COUNT[op], 4, op, 0, COUNT[op]));
method("texParameterf", function (target, name, v) { this.texParameteri(target, name, v); });
method("sampleCoverage", function (v, invert) {
    const c = this[core], n = room(c);
    c.i[n] = COVERAGE; c.f[n + 1] = v; c.i[n + 2] = invert ? 1 : 0;
    c.n += 3;
});
for (const name of ["compressedTexImage2D", "compressedTexSubImage2D"]) method(name, function () { wrong(this[core], INVALID_ENUM); });

const CONSTANTS = `DEPTH_BUFFER_BIT 100 STENCIL_BUFFER_BIT 400 COLOR_BUFFER_BIT 4000 POINTS 0 LINES 1 LINE_LOOP 2 LINE_STRIP 3 TRIANGLES 4 TRIANGLE_STRIP 5 TRIANGLE_FAN 6
ZERO 0 ONE 1 SRC_COLOR 300 ONE_MINUS_SRC_COLOR 301 SRC_ALPHA 302 ONE_MINUS_SRC_ALPHA 303 DST_ALPHA 304 ONE_MINUS_DST_ALPHA 305 DST_COLOR 306 ONE_MINUS_DST_COLOR 307
SRC_ALPHA_SATURATE 308 FUNC_ADD 8006 BLEND_EQUATION 8009 BLEND_EQUATION_RGB 8009 BLEND_EQUATION_ALPHA 883D FUNC_SUBTRACT 800A FUNC_REVERSE_SUBTRACT 800B BLEND_DST_RGB 80C8
BLEND_SRC_RGB 80C9 BLEND_DST_ALPHA 80CA BLEND_SRC_ALPHA 80CB CONSTANT_COLOR 8001 ONE_MINUS_CONSTANT_COLOR 8002 CONSTANT_ALPHA 8003 ONE_MINUS_CONSTANT_ALPHA 8004 BLEND_COLOR 8005
ARRAY_BUFFER 8892 ELEMENT_ARRAY_BUFFER 8893 ARRAY_BUFFER_BINDING 8894 ELEMENT_ARRAY_BUFFER_BINDING 8895 STREAM_DRAW 88E0 STATIC_DRAW 88E4 DYNAMIC_DRAW 88E8 BUFFER_SIZE 8764
BUFFER_USAGE 8765 CURRENT_VERTEX_ATTRIB 8626 FRONT 404 BACK 405 FRONT_AND_BACK 408 TEXTURE_2D DE1 CULL_FACE B44 BLEND BE2 DITHER BD0 STENCIL_TEST B90 DEPTH_TEST B71
SCISSOR_TEST C11 POLYGON_OFFSET_FILL 8037 SAMPLE_ALPHA_TO_COVERAGE 809E SAMPLE_COVERAGE 80A0 NO_ERROR 0 INVALID_ENUM 500 INVALID_VALUE 501 INVALID_OPERATION 502 OUT_OF_MEMORY 505
CW 900 CCW 901 LINE_WIDTH B21 ALIASED_POINT_SIZE_RANGE 846D ALIASED_LINE_WIDTH_RANGE 846E CULL_FACE_MODE B45 FRONT_FACE B46 DEPTH_RANGE B70 DEPTH_WRITEMASK B72 DEPTH_CLEAR_VALUE B73
DEPTH_FUNC B74 STENCIL_CLEAR_VALUE B91 STENCIL_FUNC B92 STENCIL_FAIL B94 STENCIL_PASS_DEPTH_FAIL B95 STENCIL_PASS_DEPTH_PASS B96 STENCIL_REF B97 STENCIL_VALUE_MASK B93
STENCIL_WRITEMASK B98 STENCIL_BACK_FUNC 8800 STENCIL_BACK_FAIL 8801 STENCIL_BACK_PASS_DEPTH_FAIL 8802 STENCIL_BACK_PASS_DEPTH_PASS 8803 STENCIL_BACK_REF 8CA3 STENCIL_BACK_VALUE_MASK 8CA4
STENCIL_BACK_WRITEMASK 8CA5 VIEWPORT BA2 SCISSOR_BOX C10 COLOR_CLEAR_VALUE C22 COLOR_WRITEMASK C23 UNPACK_ALIGNMENT CF5 PACK_ALIGNMENT D05 MAX_TEXTURE_SIZE D33 MAX_VIEWPORT_DIMS D3A
SUBPIXEL_BITS D50 RED_BITS D52 GREEN_BITS D53 BLUE_BITS D54 ALPHA_BITS D55 DEPTH_BITS D56 STENCIL_BITS D57 POLYGON_OFFSET_UNITS 2A00 POLYGON_OFFSET_FACTOR 8038 TEXTURE_BINDING_2D 8069
SAMPLE_BUFFERS 80A8 SAMPLES 80A9 SAMPLE_COVERAGE_VALUE 80AA SAMPLE_COVERAGE_INVERT 80AB COMPRESSED_TEXTURE_FORMATS 86A3 DONT_CARE 1100 FASTEST 1101 NICEST 1102 GENERATE_MIPMAP_HINT 8192
BYTE 1400 UNSIGNED_BYTE 1401 SHORT 1402 UNSIGNED_SHORT 1403 INT 1404 UNSIGNED_INT 1405 FLOAT 1406 DEPTH_COMPONENT 1902 ALPHA 1906 RGB 1907 RGBA 1908 LUMINANCE 1909 LUMINANCE_ALPHA 190A
UNSIGNED_SHORT_4_4_4_4 8033 UNSIGNED_SHORT_5_5_5_1 8034 UNSIGNED_SHORT_5_6_5 8363 FRAGMENT_SHADER 8B30 VERTEX_SHADER 8B31 MAX_VERTEX_ATTRIBS 8869 MAX_VERTEX_UNIFORM_VECTORS 8DFB
MAX_VARYING_VECTORS 8DFC MAX_COMBINED_TEXTURE_IMAGE_UNITS 8B4D MAX_VERTEX_TEXTURE_IMAGE_UNITS 8B4C MAX_TEXTURE_IMAGE_UNITS 8872 MAX_FRAGMENT_UNIFORM_VECTORS 8DFD SHADER_TYPE 8B4F
DELETE_STATUS 8B80 LINK_STATUS 8B82 VALIDATE_STATUS 8B83 ATTACHED_SHADERS 8B85 ACTIVE_UNIFORMS 8B86 ACTIVE_ATTRIBUTES 8B89 SHADING_LANGUAGE_VERSION 8B8C CURRENT_PROGRAM 8B8D NEVER 200
LESS 201 EQUAL 202 LEQUAL 203 GREATER 204 NOTEQUAL 205 GEQUAL 206 ALWAYS 207 KEEP 1E00 REPLACE 1E01 INCR 1E02 DECR 1E03 INVERT 150A INCR_WRAP 8507 DECR_WRAP 8508 VENDOR 1F00
RENDERER 1F01 VERSION 1F02 NEAREST 2600 LINEAR 2601 NEAREST_MIPMAP_NEAREST 2700 LINEAR_MIPMAP_NEAREST 2701 NEAREST_MIPMAP_LINEAR 2702 LINEAR_MIPMAP_LINEAR 2703 TEXTURE_MAG_FILTER 2800
TEXTURE_MIN_FILTER 2801 TEXTURE_WRAP_S 2802 TEXTURE_WRAP_T 2803 TEXTURE 1702 TEXTURE_CUBE_MAP 8513 TEXTURE_BINDING_CUBE_MAP 8514 TEXTURE_CUBE_MAP_POSITIVE_X 8515
TEXTURE_CUBE_MAP_NEGATIVE_X 8516 TEXTURE_CUBE_MAP_POSITIVE_Y 8517 TEXTURE_CUBE_MAP_NEGATIVE_Y 8518 TEXTURE_CUBE_MAP_POSITIVE_Z 8519 TEXTURE_CUBE_MAP_NEGATIVE_Z 851A
MAX_CUBE_MAP_TEXTURE_SIZE 851C ACTIVE_TEXTURE 84E0 REPEAT 2901 CLAMP_TO_EDGE 812F MIRRORED_REPEAT 8370 FLOAT_VEC2 8B50 FLOAT_VEC3 8B51 FLOAT_VEC4 8B52 INT_VEC2 8B53 INT_VEC3 8B54
INT_VEC4 8B55 BOOL 8B56 BOOL_VEC2 8B57 BOOL_VEC3 8B58 BOOL_VEC4 8B59 FLOAT_MAT2 8B5A FLOAT_MAT3 8B5B FLOAT_MAT4 8B5C SAMPLER_2D 8B5E SAMPLER_CUBE 8B60 VERTEX_ATTRIB_ARRAY_ENABLED 8622
VERTEX_ATTRIB_ARRAY_SIZE 8623 VERTEX_ATTRIB_ARRAY_STRIDE 8624 VERTEX_ATTRIB_ARRAY_TYPE 8625 VERTEX_ATTRIB_ARRAY_NORMALIZED 886A VERTEX_ATTRIB_ARRAY_POINTER 8645
VERTEX_ATTRIB_ARRAY_BUFFER_BINDING 889F IMPLEMENTATION_COLOR_READ_TYPE 8B9A IMPLEMENTATION_COLOR_READ_FORMAT 8B9B COMPILE_STATUS 8B81 LOW_FLOAT 8DF0 MEDIUM_FLOAT 8DF1 HIGH_FLOAT 8DF2
LOW_INT 8DF3 MEDIUM_INT 8DF4 HIGH_INT 8DF5 FRAMEBUFFER 8D40 RENDERBUFFER 8D41 RGBA4 8056 RGB5_A1 8057 RGB565 8D62 DEPTH_COMPONENT16 81A5 STENCIL_INDEX8 8D48 DEPTH_STENCIL 84F9
RENDERBUFFER_WIDTH 8D42 RENDERBUFFER_HEIGHT 8D43 RENDERBUFFER_INTERNAL_FORMAT 8D44 RENDERBUFFER_RED_SIZE 8D50 RENDERBUFFER_GREEN_SIZE 8D51 RENDERBUFFER_BLUE_SIZE 8D52
RENDERBUFFER_ALPHA_SIZE 8D53 RENDERBUFFER_DEPTH_SIZE 8D54 RENDERBUFFER_STENCIL_SIZE 8D55 FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE 8CD0 FRAMEBUFFER_ATTACHMENT_OBJECT_NAME 8CD1
FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL 8CD2 FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE 8CD3 COLOR_ATTACHMENT0 8CE0 DEPTH_ATTACHMENT 8D00 STENCIL_ATTACHMENT 8D20
DEPTH_STENCIL_ATTACHMENT 821A NONE 0 FRAMEBUFFER_COMPLETE 8CD5 FRAMEBUFFER_INCOMPLETE_ATTACHMENT 8CD6 FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT 8CD7 FRAMEBUFFER_INCOMPLETE_DIMENSIONS 8CD9
FRAMEBUFFER_UNSUPPORTED 8CDD FRAMEBUFFER_BINDING 8CA6 RENDERBUFFER_BINDING 8CA7 MAX_RENDERBUFFER_SIZE 84E8 INVALID_FRAMEBUFFER_OPERATION 506 UNPACK_FLIP_Y_WEBGL 9240
UNPACK_PREMULTIPLY_ALPHA_WEBGL 9241 CONTEXT_LOST_WEBGL 9242 UNPACK_COLORSPACE_CONVERSION_WEBGL 9243 BROWSER_DEFAULT_WEBGL 9244`.split(/\s+/);
for (let i = 0; i < CONSTANTS.length; i += 2)
    for (const o of [WebGLRenderingContext, proto]) Object.defineProperty(o, CONSTANTS[i], {value: parseInt(CONSTANTS[i + 1], 16), enumerable: true});
for (let i = 0; i < 32; i++) for (const o of [WebGLRenderingContext, proto]) Object.defineProperty(o, "TEXTURE" + i, {value: 0x84C0 + i, enumerable: true});
const UNITS = 8;                                         // of textures
// What needs no question. The rest is in STATE, with what it is; BOUND: the kind of object that is bound.
const FIXED = {0x1F00: "CardputerOS", 0x1F01: "TinyGL", 0x9245: "CardputerOS", 0x9246: "TinyGL", 0x1F02: "WebGL 1.0 (CardputerOS, partial)", 0x8B8C: "WebGL GLSL ES 1.0 (partial)",
    0x0D3A: [MAX, MAX], 0x8DFB: 128, 0x8DFC: 8, 0x8DFD: 16, 0x8872: UNITS, 0x8B4D: UNITS, 0x8B4C: 0, 0x846E: [1, 1],
    0x86A3: [], 0x0D50: 4, 0x8B9A: 0x1401, 0x8B9B: 0x1908, 0x0BD0: false};
const BOUND = {0x8894: 0, 0x8895: 0, 0x8069: 1, 0x8514: 1, 0x8CA6: 2, 0x8CA7: 3, 0x8B8D: 4, 0x85B5: 6};
const CAPS = new Set([0x0B44, 0x0BE2, 0x0B90, 0x0B71, 0x0C11, 0x8037, 0x809E, 0x80A0]);
const STATE = {0x8009: "i", 0x883D: "i", 0x80C8: "i", 0x80C9: "i", 0x80CA: "i", 0x80CB: "i", 0x8005: "f4", 0x0B21: "f", 0x0B45: "i", 0x0B46: "i", 0x0B70: "f2", 0x0B72: "b",
    0x0B73: "f", 0x0B74: "i", 0x0B91: "i", 0x0B92: "i", 0x0B94: "i", 0x0B95: "i", 0x0B96: "i", 0x0B97: "i", 0x0B93: "u", 0x0B98: "u", 0x8800: "i", 0x8801: "i", 0x8802: "i",
    0x8803: "i", 0x8CA3: "i", 0x8CA4: "u", 0x8CA5: "u", 0x0BA2: "i4", 0x0C10: "i4", 0x0C22: "f4", 0x0C23: "b4", 0x2A00: "f", 0x8038: "f",
    0x0D33: "i", 0x851C: "i", 0x84E8: "i", 0x8869: "i", 0x84E0: "i", 0x846D: "f2", 0x0D55: "i", 0x0D56: "i", 0x0D57: "i", 0x80A8: "i", 0x80A9: "i", 0x80AA: "f", 0x80AB: "b", 0x8192: "i"};
// WebGL 2 calls that exchange state with C flush the same command list
// as the WebGL 1 queries. Keep these operation numbers in step with gl.c.
const [ES_STORAGE2, ES_STORAGE3, ES_DRAWS, ES_READ_BUFFER, ES_BIND_SAMPLER, ES_SAMPLER_I, ES_SAMPLER_F, ES_SAMPLER_GET, ES_BASE, ES_RANGE, ES_INDEXED, ES_BLOCK_AT, ES_BLOCK_BIND, ES_BLOCK_NAME, ES_BLOCK_PARAM, ES_UNIFORM_INDEX, ES_UNIFORM_PARAM, ES_TF_BIND, ES_TF_VARYINGS, ES_TF_START, ES_TF_PAUSE, ES_TF_RESUME, ES_TF_END, ES_TF_GET, ES_BLIT] =
    Array.from({length: 25}, (_, i) => i);
function es(c, op, args = [], text = "") {
    if (!c.es) throw new TypeError("WebGL 2 context required");
    if (!args.every(x => Number.isInteger(x) && x >= -2147483648 && x <= 2147483647))
        return wrong(c, INVALID_VALUE);
    return ask(c, 28, op, text, args.join(" "));
}
const SRGB = new Set([0x8C41, 0x8C43]);              // decoded when it is sampled
function sizedFormat(f) {
    if ([0x8229,0x822D,0x822E].includes(f)) return 0x1903;
    if ([0x822B,0x822F,0x8230].includes(f)) return 0x8227;
    if ([0x8051,0x881B,0x8815,0x8D62,0x8C41].includes(f)) return 0x1907;
    if ([0x8058,0x881A,0x8814,0x8C43].includes(f)) return 0x1908;
    return f;
}
function subset(c, v, first = 0, length = 0) {
    if (!Number.isInteger(first) || !Number.isInteger(length) || first < 0 || length < 0 ||
        first > v.length || length > v.length-first) return wrong(c, INVALID_VALUE);
    return first || length ? (v.subarray || v.slice).call(v, first, length ? first+length : undefined) : v;
}
function volume(c, sub, args, v, offset) {
    if (!args.every(x => Number.isInteger(x) && x >= 0 && x <= 2147483647))
        return wrong(c, INVALID_VALUE);
    if (v == null) {
        if (sub || offset) return wrong(c, INVALID_VALUE);
        return send(c, 4, null, ...args);
    }
    if (!ArrayBuffer.isView(v) || !v.BYTES_PER_ELEMENT) throw new TypeError("Expected a typed array");
    const view = subset(c,v,offset);
    if (!view) return;
    const [,,,,,,w,h,d,f,t] = args;
    const channels = {0x1903:1,0x8227:2,0x1907:3,0x1908:4}[f];
    const width = {0x1401:1,0x140B:2,0x1406:4}[t];
    if (width && channels) {
        const row = w*channels*width, align = c.store[0x0CF5];
        const stride = Math.ceil(row/align)*align;
        if (v.BYTES_PER_ELEMENT !== width || (w && h && d && view.byteLength < (h*d-1)*stride+row))
            return wrong(c, INVALID_OPERATION);
    }
    send(c, sub ? 5 : 4, bytesOf(view), ...args);
}
// Rows with a distance of their own, or a part of a larger picture: packed for texImage2D and texSubImage2D.
function packed(c, v, w, h, format, type) {
    const s = c.store, long = s[0x0CF2] || 0, down = s[0x0CF3] || 0, right = s[0x0CF4] || 0;
    if (!long && !down && !right) return v;
    const channels = {0x1903: 1, 0x1906: 1, 0x1909: 1, 0x8227: 2, 0x190A: 2, 0x1907: 3, 0x1908: 4}[format];
    const px = {0x1401: channels, 0x140B: channels * 2, 0x1406: channels * 4, 0x8363: 2, 0x8033: 2, 0x8034: 2}[type];
    if (!px) return wrong(c, INVALID_ENUM);
    const align = s[0x0CF5], up = n => Math.ceil(n / align) * align, from = up((long || w) * px), to = up(w * px), all = bytesOf(v), own = new Uint8Array(to * h);
    if (w && h && (down + h - 1) * from + (right + w) * px > all.length) return wrong(c, INVALID_OPERATION);
    for (let y = 0; y < h; y++) { const at = (down + y) * from + right * px; own.set(all.subarray(at, at + w * px), y * to); }
    return own;
}
class WebGLSync extends WebGLObject {}
const esBound = {0x8CAA: 2, 0x806A: 1, 0x8C1D: 1, 0x8919: 7, 0x8A28: 0, 0x8C8F: 0, 0x8E25: 8};
const esLimits = new Set([0x8073,0x88FF,0x8824,0x8CDF,0x8825,0x8826,0x8827,0x8828,0x0C02,
    0x8A2B,0x8A2D,0x8A2E,0x8A2F,0x8A30,0x8A34,0x8C8B,0x8C80,0x8C8A,0x8E24,0x8E23]);
class WebGL2RenderingContext extends WebGLRenderingContext {
    getParameter(p) {
        const c = this[core];
        if (p === 0x8D57) return 0;                        // MAX_SAMPLES: the C API has no renderbuffers with samples
        if (p >= 0x0CF2 && p <= 0x0CF4) return c.store[p] || 0;
        if (p === 0x9247) return 0;
        if (p === 0x1F02) return "WebGL 2.0 (CardputerOS, partial)";
        if (p === 0x8B8C) return "WebGL GLSL ES 3.00 (partial)";
        if (p === 0x8DFB || p === 0x8DFD) return +(ask(c,INTEGERS,p) || "0").split(" ")[0];
        if (p === 0x8C89) return this.isEnabled(p);
        if (esBound[p] !== undefined || esLimits.has(p)) {
            const v = +(ask(c,INTEGERS,p) || "0").split(" ")[0];
            return esBound[p] !== undefined ? objectOf(c,esBound[p],v) : p === 0x8E24 || p === 0x8E23 ? !!v : v;
        }
        return super.getParameter(p);
    }
    pixelStorei(name, v) {
        if (name < 0x0CF2 || name > 0x0CF4) return super.pixelStorei(name, v);
        if (v < 0) wrong(this[core], INVALID_VALUE); else this[core].store[name] = v | 0;
    }
    // Also with sizes before a picture, and with the place of the first number.
    texImage2D(target, level, internal, ...a) {
        if (a.length < 6) return super.texImage2D(target, level, internal, ...a);
        const c = this[core], [w, h, border, format, type, v, first] = a;
        if (border) return wrong(c, INVALID_VALUE);
        if (v && !ArrayBuffer.isView(v)) return super.texImage2D(target, level, internal, format, type, v);
        const part = v && subset(c, v, first), rows = part && packed(c, part, w, h, format, type);
        if (!v || rows) super.texImage2D(target, level, internal, w, h, 0, format, type, rows || null);
    }
    texSubImage2D(target, level, x, y, ...a) {
        if (a.length < 5) return super.texSubImage2D(target, level, x, y, ...a);
        const c = this[core], [w, h, format, type, v, first] = a;
        if (v && !ArrayBuffer.isView(v)) return super.texSubImage2D(target, level, x, y, format, type, v);
        const part = v ? subset(c, v, first) : wrong(c, INVALID_VALUE), rows = part && packed(c, part, w, h, format, type);
        if (rows) super.texSubImage2D(target, level, x, y, w, h, format, type, rows);
    }
    blitFramebuffer(...a) { es(this[core], ES_BLIT, a.slice(0, 10).map(Math.trunc)); }
    invalidateFramebuffer() {}                             // it is a hint
    invalidateSubFramebuffer() {}
    renderbufferStorageMultisample(target, samples, format, w, h) {
        if (samples > 0) wrong(this[core], INVALID_OPERATION); else this.renderbufferStorage(target, format, w, h);
    }
    drawRangeElements(mode, low, high, count, type, offset) {
        if (high < low) wrong(this[core], INVALID_VALUE); else this.drawElements(mode, count, type, offset);
    }
    // Everything asked for so far is done when a turn ends, or when something is asked.
    fenceSync(condition, flags) {
        const c = this[core];
        if (condition !== 0x9117 || flags) return wrong(c, condition !== 0x9117 ? INVALID_ENUM : INVALID_VALUE), null;
        run(c);
        return new WebGLSync(c, 1);
    }
    isSync(o) { return o instanceof WebGLSync && o[core].c === this[core] && !o[core].gone; }
    deleteSync(o) { if (nameOf(this[core], o, WebGLSync) > 0) o[core].gone = true; }
    clientWaitSync(o) { return nameOf(this[core], o, WebGLSync) > 0 ? 0x911A : 0x911D; }
    waitSync(o) { nameOf(this[core], o, WebGLSync); }
    getSyncParameter(o, what) {
        if (nameOf(this[core], o, WebGLSync) <= 0) return null;
        return {0x9112: 0x9116, 0x9113: 0x9117, 0x9114: 0x9119, 0x9115: 0}[what] ?? (wrong(this[core], INVALID_ENUM), null);
    }
    createVertexArray() { return makeObject(this[core],6); }
    bindVertexArray(o) {
        const c = this[core], id = nameOf(c,o,WebGLVertexArrayObject);
        if (id >= 0) put1(c,ARRAYS,id);
    }
    deleteVertexArray(o) { deleteObject(this[core],6,o); }
    isVertexArray(o) { return isObject(this[core],6,o); }
    vertexAttribDivisor(i,n) { put2(this[core],DIVISOR,i,n); }
    drawArraysInstanced(mode,first,count,n) { put4(this[core],DRAW_ALL,mode,first,count,n); }
    drawElementsInstanced(mode,count,type,offset,n) {
        if (offset < 0 || offset > 2147483647) return wrong(this[core], INVALID_VALUE);
        putAll(this[core],ELEMENTS_ALL,mode,count,type,offset,n);
    }
    bufferData(target,v,usage,first,length) {
        if (first === undefined) return super.bufferData(target,v,usage);
        const view = subset(this[core],v,first,length);
        if (view) super.bufferData(target,view,usage);
    }
    bufferSubData(target,at,v,first,length) {
        if (first === undefined) return super.bufferSubData(target,at,v);
        const view = subset(this[core],v,first,length);
        if (view) super.bufferSubData(target,at,view);
    }
    getBufferSubData(target,offset,v,first,length) {
        const c = this[core];
        if (!ArrayBuffer.isView(v) || !v.BYTES_PER_ELEMENT) throw new TypeError("Expected a typed array");
        if (!Number.isInteger(offset) || offset < 0 || offset > 2147483647) return wrong(c, INVALID_VALUE);
        const view = subset(c,v,first,length);
        if (!view || !view.byteLength) return;
        run(c);
        if (!begin(c)) return;
        const data = native(6,null,READ,c.at,1,0,`${target|0} ${offset} ${view.byteLength}`);
        if (data && data.byteLength === view.byteLength) bytesOf(view).set(new Uint8Array(data));
    }
    bindBufferBase(target,index,o) {
        const c = this[core], id = nameOf(c,o,WebGLBuffer);
        if (id >= 0) es(c,ES_BASE,[target,index,id]);
    }
    bindBufferRange(target,index,o,start,size) {
        const c = this[core], id = nameOf(c,o,WebGLBuffer);
        if (id >= 0) es(c,ES_RANGE,[target,index,id,start,size]);
    }
    getIndexedParameter(target,index) {
        const c = this[core], x = es(c,ES_INDEXED,[target,index]);
        return target === 0x8A28 || target === 0x8C8F ? objectOf(c,0,x) : x;
    }
    getUniformBlockIndex(p,name) {
        const c = this[core], id = nameOf(c,p,WebGLProgram);
        return id > 0 ? es(c,ES_BLOCK_AT,[id],String(name)) >>> 0 : 0xffffffff;
    }
    uniformBlockBinding(p,index,binding) {
        const c = this[core], id = nameOf(c,p,WebGLProgram);
        if (id > 0) es(c,ES_BLOCK_BIND,[id,index,binding]);
    }
    getActiveUniformBlockName(p,index) {
        const c = this[core], id = nameOf(c,p,WebGLProgram);
        return id > 0 ? es(c,ES_BLOCK_NAME,[id,index]) : null;
    }
    getActiveUniformBlockParameter(p,index,what) {
        const c = this[core], id = nameOf(c,p,WebGLProgram);
        if (id <= 0) return null;
        const v = es(c,ES_BLOCK_PARAM,[id,index,what]);
        if (what === 0x8A43) return new Uint32Array(v ? v.split(" ") : []);
        return what === 0x8A44 || what === 0x8A46 ? !!v : v;
    }
    getUniformIndices(p,names) {
        const c = this[core], id = nameOf(c,p,WebGLProgram);
        return id > 0 ? Array.from(names,name => es(c,ES_UNIFORM_INDEX,[id],String(name)) >>> 0) : null;
    }
    getActiveUniforms(p,indices,what) {
        const c = this[core], id = nameOf(c,p,WebGLProgram);
        if (id <= 0) return null;
        return Array.from(indices,i => {
            const v = es(c,ES_UNIFORM_PARAM,[id,i,what]);
            return what === 0x8A3E ? !!v : v;
        });
    }
    texStorage2D(target,levels,f,w,h) { es(this[core],ES_STORAGE2,[target,levels,f,w,h]); }
    texStorage3D(target,levels,f,w,h,d) { es(this[core],ES_STORAGE3,[target,levels,f,w,h,d]); }
    texImage3D(target,l,internal,w,h,d,border,f,t,v,offset) {
        if (border) return wrong(this[core],INVALID_VALUE);
        volume(this[core],false,[target,l,internal,0,0,0,w,h,d,f,t],v,offset);
    }
    texSubImage3D(target,l,x,y,z,w,h,d,f,t,v,offset) {
        volume(this[core],true,[target,l,0,x,y,z,w,h,d,f,t],v,offset);
    }
    drawBuffers(buffers) {
        const a = Array.from(buffers);
        if (a.length > 4) return wrong(this[core],INVALID_VALUE);
        es(this[core],ES_DRAWS,[a.length,a[0]??0,a[1]??0,a[2]??0,a[3]??0]);
    }
    readBuffer(mode) { es(this[core],ES_READ_BUFFER,[mode]); }
    createSampler() { return makeObject(this[core],7); }
    deleteSampler(o) { deleteObject(this[core],7,o); }
    isSampler(o) { return isObject(this[core],7,o); }
    bindSampler(unit,o) {
        const c = this[core], id = nameOf(c,o,WebGLSampler);
        if (id >= 0) es(c,ES_BIND_SAMPLER,[unit,id]);
    }
    samplerParameteri(o,p,x) {
        const c = this[core], id = nameOf(c,o,WebGLSampler);
        if (id > 0) es(c,ES_SAMPLER_I,[id,p,x]);
    }
    samplerParameterf(o,p,x) {
        const c = this[core], id = nameOf(c,o,WebGLSampler);
        if (id > 0) es(c,ES_SAMPLER_F,[id,p,new Int32Array(new Float32Array([x]).buffer)[0]]);
    }
    getSamplerParameter(o,p) {
        const c = this[core], id = nameOf(c,o,WebGLSampler);
        return id > 0 ? +es(c,ES_SAMPLER_GET,[id,p]) : null;
    }
    createTransformFeedback() { return makeObject(this[core],8); }
    deleteTransformFeedback(o) { deleteObject(this[core],8,o); }
    isTransformFeedback(o) { return isObject(this[core],8,o); }
    bindTransformFeedback(target,o) {
        const c = this[core], id = nameOf(c,o,WebGLTransformFeedback);
        if (id >= 0) es(c,ES_TF_BIND,[target,id]);
    }
    transformFeedbackVaryings(p,names,mode) {
        const c = this[core], id = nameOf(c,p,WebGLProgram), list = Array.from(names,String);
        if (list.length > 8 || list.some(s => !s.length || /[\n\0]/.test(s))) return wrong(c,INVALID_VALUE);
        if (id > 0) es(c,ES_TF_VARYINGS,[id,list.length,mode],list.join("\n"));
    }
    getTransformFeedbackVarying(p,index) {
        const c = this[core], id = nameOf(c,p,WebGLProgram);
        const answer = id > 0 ? es(c,ES_TF_GET,[id,index]) : null;
        if (!answer) return null;
        const [size,type,name] = answer.split(" ");
        return new WebGLActiveInfo(+size,+type,name);
    }
    beginTransformFeedback(mode) { es(this[core],ES_TF_START,[mode]); }
    endTransformFeedback() { es(this[core],ES_TF_END); }
    pauseTransformFeedback() { es(this[core],ES_TF_PAUSE); }
    resumeTransformFeedback() { es(this[core],ES_TF_RESUME); }
}
for (let k = 1; k <= 4; ++k) {
    const proto2 = WebGL2RenderingContext.prototype;
    proto2[`uniform${k}ui`] = function (l,...v) {
        while (v.length < k) v.push(0);
        uniform(this[core],l,10+k,v.slice(0,k));
    };
    for (const [suffix,kind] of [["uiv",10+k],["iv",4+k],["fv",k]]) {
        proto2[`uniform${k}${suffix}`] = function (l,v,first,length) {
            const values = subset(this[core],v,first,length);
            if (values) uniform(this[core],l,kind,values);
        };
    }
}
const ES_CONSTANTS = `TEXTURE_3D 806F TEXTURE_2D_ARRAY 8C1A TEXTURE_BINDING_3D 806A TEXTURE_BINDING_2D_ARRAY 8C1D MAX_3D_TEXTURE_SIZE 8073
MAX_ARRAY_TEXTURE_LAYERS 88FF TEXTURE_WRAP_R 8072 RGB8 8051 TEXTURE_IMMUTABLE_FORMAT 912F TEXTURE_IMMUTABLE_LEVELS 82DF
SAMPLER_BINDING 8919 SAMPLER_3D 8B5F SAMPLER_2D_ARRAY 8DC1 DRAW_BUFFER0 8825 DRAW_BUFFER1 8826 DRAW_BUFFER2 8827 DRAW_BUFFER3
8828 COLOR_ATTACHMENT1 8CE1 COLOR_ATTACHMENT2 8CE2 COLOR_ATTACHMENT3 8CE3 READ_BUFFER 0C02 MAX_DRAW_BUFFERS 8824
MAX_COLOR_ATTACHMENTS 8CDF UNIFORM_BUFFER 8A11 UNIFORM_BUFFER_START 8A29 UNIFORM_BUFFER_SIZE 8A2A
TRANSFORM_FEEDBACK_BUFFER_START 8C84 TRANSFORM_FEEDBACK_BUFFER_SIZE 8C85 TRANSFORM_FEEDBACK_VARYING_MAX_LENGTH 8C76
MAX_VERTEX_UNIFORM_BLOCKS 8A2B MAX_FRAGMENT_UNIFORM_BLOCKS 8A2D MAX_COMBINED_UNIFORM_BLOCKS 8A2E MAX_UNIFORM_BLOCK_SIZE 8A30
TRANSFORM_FEEDBACK_VARYINGS 8C83 TRANSFORM_FEEDBACK_BUFFER_MODE 8C7F UNIFORM_BUFFER_BINDING 8A28 MAX_UNIFORM_BUFFER_BINDINGS
8A2F UNIFORM_BUFFER_OFFSET_ALIGNMENT 8A34 UNIFORM_TYPE 8A37 UNIFORM_SIZE 8A38 UNIFORM_NAME_LENGTH 8A39 UNIFORM_BLOCK_INDEX 8A3A
UNIFORM_OFFSET 8A3B UNIFORM_ARRAY_STRIDE 8A3C UNIFORM_MATRIX_STRIDE 8A3D UNIFORM_IS_ROW_MAJOR 8A3E UNIFORM_BLOCK_BINDING 8A3F
UNIFORM_BLOCK_DATA_SIZE 8A40 UNIFORM_BLOCK_NAME_LENGTH 8A41 UNIFORM_BLOCK_ACTIVE_UNIFORMS 8A42
UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES 8A43 UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER 8A44
UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER 8A46 ACTIVE_UNIFORM_BLOCK_MAX_NAME_LENGTH 8A35 ACTIVE_UNIFORM_BLOCKS 8A36
INVALID_INDEX ffffffff UNSIGNED_INT_VEC2 8DC6 UNSIGNED_INT_VEC3 8DC7 UNSIGNED_INT_VEC4 8DC8 RASTERIZER_DISCARD 8C89
TRANSFORM_FEEDBACK 8E22 TRANSFORM_FEEDBACK_BINDING 8E25 TRANSFORM_FEEDBACK_ACTIVE 8E24 TRANSFORM_FEEDBACK_PAUSED 8E23
TRANSFORM_FEEDBACK_BUFFER 8C8E TRANSFORM_FEEDBACK_BUFFER_BINDING 8C8F MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS 8C8B
MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS 8C80 MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS 8C8A INTERLEAVED_ATTRIBS 8C8C
SEPARATE_ATTRIBS 8C8D RED 1903 RG 8227 R8 8229 RG8 822B R16F 822D R32F 822E RG16F 822F RG32F 8230 TEXTURE_MIN_LOD 813A
TEXTURE_MAX_LOD 813B TEXTURE_BASE_LEVEL 813C TEXTURE_MAX_LEVEL 813D TEXTURE_COMPARE_MODE 884C TEXTURE_COMPARE_FUNC 884D
COMPARE_REF_TO_TEXTURE 884E SRGB8 8C41 SRGB8_ALPHA8 8C43 RGBA8 8058 HALF_FLOAT 140B RGB16F 881B RGBA16F 881A RGB32F 8815 RGBA32F 8814 VERTEX_ARRAY_BINDING
85B5 VERTEX_ATTRIB_ARRAY_DIVISOR 88FE MIN 8007 MAX 8008 FRAGMENT_SHADER_DERIVATIVE_HINT 8B8B
READ_FRAMEBUFFER 8CA8 DRAW_FRAMEBUFFER 8CA9 DRAW_FRAMEBUFFER_BINDING 8CA6 READ_FRAMEBUFFER_BINDING 8CAA MAX_SAMPLES 8D57 UNPACK_ROW_LENGTH CF2 UNPACK_SKIP_ROWS CF3 UNPACK_SKIP_PIXELS CF4
DEPTH_COMPONENT24 81A6 DEPTH24_STENCIL8 88F0 COLOR 1800 DEPTH 1801 STENCIL 1802 SYNC_GPU_COMMANDS_COMPLETE 9117 SYNC_FLUSH_COMMANDS_BIT 1 OBJECT_TYPE 9112 SYNC_CONDITION 9113
SYNC_STATUS 9114 SYNC_FLAGS 9115 SYNC_FENCE 9116 UNSIGNALED 9118 SIGNALED 9119 ALREADY_SIGNALED 911A TIMEOUT_EXPIRED 911B CONDITION_SATISFIED 911C WAIT_FAILED 911D
MAX_CLIENT_WAIT_TIMEOUT_WEBGL 9247 STREAM_READ 88E1 STREAM_COPY 88E2 STATIC_READ 88E5 STATIC_COPY 88E6 DYNAMIC_READ 88E9 DYNAMIC_COPY 88EA`.split(/\s+/);
for (let i = 0; i < ES_CONSTANTS.length; i += 2)
    for (const o of [WebGL2RenderingContext,WebGL2RenderingContext.prototype])
        Object.defineProperty(o, ES_CONSTANTS[i], {value: parseInt(ES_CONSTANTS[i+1],16), enumerable:true});
for (const C of [WebGLRenderingContext, WebGL2RenderingContext, WebGLVertexArrayObject, WebGLSync, ...KINDS.map(k => k[1]), WebGLUniformLocation, WebGLActiveInfo, WebGLShaderPrecisionFormat]) define(C.name, C);
return {
    Context: WebGLRenderingContext, Context2: WebGL2RenderingContext,
    // Is there a V3D, and room for one more?
    ready: () => host(NEW, 0, 0, 0, "1 1") >= 0,
    flushAll() { for (const c of [...waiting]) finish(c); },
};
})
