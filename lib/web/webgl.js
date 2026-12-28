// WebGL 1 of a canvas, a part of canvas.js. What a script calls becomes a list of commands (numbers) for each context;
// gl.c checks them and calls the kernel's WebGL C API (docs/modules/webgl.md) when the list is long, when a script asks
// for something, and at the end of its turn. What that API cannot do yet is ordered in docs/TINYGL_API_CANDIDATES.md.
(tools => {
"use strict";
const {host, native, id, core, define, pixelsOf, board} = tools;
const NEW = 113, RUN = 114, DATA = 115, ASK = 116, READ = 117, SHOW = 118;
const LONG = 8192, MAX_W = 320, MAX_H = 170;            // the largest target of the C API
const INVALID_ENUM = 0x500, INVALID_VALUE = 0x501, INVALID_OPERATION = 0x502;
// As in gl.c.
const [ACTIVE, ATTACH, BUFFER, FRAMEBUFFER, RENDERBUFFER, TEXTURE, BLEND_COLOR, BLEND_EQUATION, BLEND_FUNC, CLEAR, CLEAR_COLOR, CLEAR_DEPTH, CLEAR_STENCIL,
       COLOR_MASK, COMPILE, CULL, DELETE, DEPTH_FUNC, DEPTH_MASK, DEPTH_RANGE, DETACH, CAP, ARRAY, DRAW, ELEMENTS, FB_RENDERBUFFER, FB_TEXTURE,
       FRONT, MIPMAP, LINE, LINK, STORE, OFFSET, STORAGE, SCISSOR, STENCIL_FUNC, STENCIL_MASK, STENCIL_OP, PARAMETER, UNIFORM, USE, VALIDATE,
       ATTRIB, POINTER, VIEWPORT] = Array.from({length: 45}, (_, i) => i);
// How many numbers follow each; after those of UNIFORM, its values.
const COUNT = [1, 2, 2, 2, 2, 2, 4, 2, 4, 1, 4, 1, 1, 4, 1, 1, 2, 1, 1, 2, 2, 2, 2, 3, 4, 4, 5, 1, 1, 1, 1, 2, 2, 4, 4, 4, 2, 4, 3, 3, 1, 1, 5, 6, 4];
const [ERROR, CREATE, SHADER, SOURCE, SHADER_IV, PROGRAM_IV, SHADER_LOG, PROGRAM_LOG, UNIFORM_AT, ATTRIB_AT, BIND_ATTRIB, ACTIVE_UNIFORM, ACTIVE_ATTRIB,
       STATUS, INTEGERS, FLOATS, ENABLED, LOST] = Array.from({length: 18}, (_, i) => i);

// ---- objects ----
class WebGLObject { constructor(c, name) { Object.defineProperty(this, core, {value: {c, name, gone: false, bound: false}}); } }
class WebGLBuffer extends WebGLObject {}
class WebGLTexture extends WebGLObject {}
class WebGLFramebuffer extends WebGLObject {}
class WebGLRenderbuffer extends WebGLObject {}
class WebGLProgram extends WebGLObject {}
class WebGLShader extends WebGLObject {}
const KINDS = [["Buffer", WebGLBuffer], ["Texture", WebGLTexture], ["Framebuffer", WebGLFramebuffer], ["Renderbuffer", WebGLRenderbuffer], ["Program", WebGLProgram], ["Shader", WebGLShader]];
class WebGLUniformLocation { constructor(c, at) { Object.defineProperty(this, core, {value: {c, at}}); } }
class WebGLActiveInfo { constructor(size, type, name) { Object.assign(this, {size, type, name}); } }
class WebGLShaderPrecisionFormat { constructor(a, b, precision) { Object.assign(this, {rangeMin: a, rangeMax: b, precision}); } }

// ---- the list ----
const all = new Set();
const waiting = new Set();
function begin(c) {
    // Late, so that a script can still give the canvas its size.
    if (c.at !== undefined) return c.at >= 0;
    const w = Math.max(1, c.canvas.width), h = Math.max(1, c.canvas.height), k = Math.min(1, MAX_W / w, MAX_H / h);
    c.tw = Math.max(1, Math.round(w * k / 8)) * 8;       // as gl.c wants it
    c.th = Math.max(1, Math.round(h * k));
    c.at = host(NEW, c.tw, c.th, c.keep ? 1 : 0, `${w} ${h}`);
    if (c.at < 0) { console.error("WebGL: no context"); return false; }
    all.add(c);
    board(c.node, c.tw, c.th);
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
    if (c.n + 17 > c.i.length) run(c);
    waiting.add(c);
    return c.n;
}
function put(c, op, a, b, d, e, f, g) {
    let n = room(c);
    const i = c.i;
    i[n] = op; i[++n] = a; i[++n] = b; i[++n] = d; i[++n] = e; i[++n] = f; i[++n] = g;
    c.n += COUNT[op] + 1;
}
function finish(c) {
    waiting.delete(c);
    run(c);
    if (c.at >= 0) native(6, null, SHOW, c.at, c.node, 0, "");
}
function resize(c) {
    if (!(c.at >= 0)) return;
    run(c);
    native(6, null, SHOW, c.at, c.node, 1, `${c.canvas.width} ${c.canvas.height}`);
}
function ask(c, what, a = 0, s = "", more = 0) { run(c); return begin(c) ? host(ASK, c.at, what, a, s, String(more)) : null; }
function send(c, kind, bytes, ...numbers) { run(c); if (begin(c)) native(6, bytes, DATA, c.at, kind, bytes ? 1 : 0, numbers.join(" ")); }
const wrong = (c, error) => { c.error ||= error; };
const missing = new Set();
function lacks(c, name, order) {
    if (!missing.has(name)) { missing.add(name); console.warn(`WebGL: ${name} is not there yet (${order})`); }
    wrong(c, INVALID_OPERATION);
}
// The name of an object that a script passes: 0 for none, -1 if it is not one for `c`.
function nameOf(c, o, C) {
    if (o === null || o === undefined) return 0;
    if (!(o instanceof C)) throw new TypeError(`Not a ${C.name}`);
    if (o[core].c === c && !o[core].gone) return o[core].name;
    wrong(c, INVALID_OPERATION);
    return -1;
}
const bytesOf = v => v instanceof ArrayBuffer ? new Uint8Array(v) : ArrayBuffer.isView(v) ? new Uint8Array(v.buffer, v.byteOffset, v.byteLength) : null;

// ---- the context ----
class WebGLRenderingContext {
    constructor(canvas, o) {
        if (!canvas || !(core in canvas)) throw new TypeError("Illegal constructor");
        const i = new Int32Array(LONG), c = {canvas, node: canvas[id], at: undefined, tw: 0, th: 0, keep: !!o?.preserveDrawingBuffer, i, f: new Float32Array(i.buffer), n: 0,
            error: 0, lost: false, unit: 0, textures: [], array: null, element: null, framebuffer: null, renderbuffer: null, program: null,
            store: {0x0CF5: 4, 0x0D05: 4, 0x9240: false, 0x9241: false, 0x9243: 0x9244}, attribs: Array.from({length: 8}, () => ({buffer: null}))};
        c.finish = () => finish(c);
        c.resize = () => resize(c);
        Object.defineProperties(this, {canvas: {value: canvas, enumerable: true}, [core]: {value: c}});
    }
    get drawingBufferWidth() { return this.canvas.width; }
    get drawingBufferHeight() { return this.canvas.height; }
    getContextAttributes() {
        return {alpha: false, antialias: false, depth: true, stencil: true, premultipliedAlpha: true, preserveDrawingBuffer: this[core].keep,
                powerPreference: "default", failIfMajorPerformanceCaveat: false, desynchronized: false};
    }
    isContextLost() { const c = this[core]; return c.at < 0 || (c.at >= 0 && ask(c, LOST) === 1); }
    getError() { const c = this[core], e = c.error; c.error = 0; return e || ask(c, ERROR) || 0; }
    getSupportedExtensions() { return ["OES_element_index_uint"]; }
    getExtension(name) { return /^OES_element_index_uint$/i.test(name) ? {} : null; }
    flush() {}
    finish() { run(this[core]); }

    // ---- buffers ----
    bindBuffer(target, b) {
        const c = this[core], n = nameOf(c, b, WebGLBuffer);
        if (n < 0) return;
        if (target === 0x8892) c.array = b ?? null; else if (target === 0x8893) c.element = b ?? null; else return wrong(c, INVALID_ENUM);
        if (b) b[core].bound = true;
        put(c, BUFFER, target, n);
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
        const c = this[core], a = c.attribs[index];
        if (offset < 0 || offset > 0x7fffffff || !a) return wrong(c, INVALID_VALUE);
        const bytes = {0x1400: 1, 0x1401: 1, 0x1402: 2, 0x1403: 2, 0x1406: 4}[type];
        if (!bytes) return wrong(c, INVALID_ENUM);
        if (stride % bytes || offset % bytes || (!c.array && offset)) return wrong(c, INVALID_OPERATION);
        a.buffer = c.array;
        if (c.array) put(c, POINTER, index, size, type, normalized ? 1 : 0, stride, offset);
    }
    enableVertexAttribArray(i) { put(this[core], ARRAY, i, 1); }
    disableVertexAttribArray(i) { put(this[core], ARRAY, i, 0); }
    vertexAttrib4f(i, x, y, z, w) {
        const c = this[core], n = room(c);
        c.i[n] = ATTRIB; c.i[n + 1] = i; c.f[n + 2] = x; c.f[n + 3] = y; c.f[n + 4] = z; c.f[n + 5] = w;
        c.n += 6;
    }
    drawArrays(mode, first, count) { put(this[core], DRAW, mode, first, count); }
    drawElements(mode, count, type, offset) {
        const c = this[core];
        if (offset < 0) return wrong(c, INVALID_VALUE);
        put(c, ELEMENTS, mode, count, type, offset);
    }

    // ---- shaders ----
    createShader(type) {
        const c = this[core], n = ask(c, SHADER, type);
        if (!n) return null;
        const s = new WebGLShader(c, n);
        Object.assign(s[core], {type, source: ""});
        return s;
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
        if (a > 0 && b > 0) put(c, op, a, b);
    }
    bindAttribLocation(p, i, name) {
        const c = this[core], n = nameOf(c, p, WebGLProgram);
        if (n > 0) ask(c, BIND_ATTRIB, n, String(name), i | 0);
    }
    useProgram(p) {
        const c = this[core], n = nameOf(c, p, WebGLProgram);
        if (n < 0) return;
        c.program = p ?? null;
        put(c, USE, n);
    }
    getProgramParameter(p, what) {
        const c = this[core], n = nameOf(c, p, WebGLProgram);
        if (n <= 0) return null;
        const v = ask(c, PROGRAM_IV, n, "", what);
        return [0x8B82, 0x8B83, 0x8B80].includes(what) ? v === 1 : [0x8B85, 0x8B86, 0x8B89].includes(what) ? v : null;
    }
    getProgramInfoLog(p) { const c = this[core], n = nameOf(c, p, WebGLProgram); return n > 0 ? ask(c, PROGRAM_LOG, n) || "" : null; }
    getAttribLocation(p, name) { const c = this[core], n = nameOf(c, p, WebGLProgram); return n > 0 ? ask(c, ATTRIB_AT, n, String(name)) ?? -1 : -1; }
    getUniformLocation(p, name) {
        const c = this[core], n = nameOf(c, p, WebGLProgram), at = n > 0 ? ask(c, UNIFORM_AT, n, String(name)) ?? -1 : -1;
        return at < 0 ? null : new WebGLUniformLocation(c, at);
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
        if (!(unit >= 0x84C0 && unit < 0x84C4)) return wrong(c, INVALID_ENUM);
        c.unit = unit - 0x84C0;
        put(c, ACTIVE, unit);
    }
    bindTexture(target, t) {
        const c = this[core], n = nameOf(c, t, WebGLTexture);
        if (n < 0) return;
        if (target !== 0x0DE1) return target === 0x8513 ? lacks(c, "TEXTURE_CUBE_MAP", "C5") : wrong(c, INVALID_ENUM);
        c.textures[c.unit] = t ?? null;
        if (t) t[core].bound = true;
        put(c, TEXTURE, target, n);
    }
    texParameteri(target, name, v) { put(this[core], PARAMETER, target, name, v); }
    pixelStorei(name, v) {
        const c = this[core];
        if (!(name in c.store)) return wrong(c, INVALID_ENUM);
        if (name === 0x0CF5 || name === 0x0D05) { if (![1, 2, 4, 8].includes(v)) return wrong(c, INVALID_VALUE); c.store[name] = v; }
        else c.store[name] = name === 0x9243 ? v : !!v;
        if (name !== 0x0D05 && name !== 0x9243) put(c, STORE, name, v);
    }
    texImage2D(target, level, internal, ...a) {
        const c = this[core];
        if (a.length < 4) {
            const [format, type, from] = a;
            if (internal !== format) return wrong(c, INVALID_OPERATION);
            return this.#picture(2, target, level, 0, 0, format, type, from);
        }
        const [w, h, border, format, type, v] = a;
        if (border) return wrong(c, INVALID_VALUE);
        if (internal !== format) return wrong(c, INVALID_OPERATION);
        if (v !== null && v !== undefined && !ArrayBuffer.isView(v)) throw new TypeError("Not bytes");
        send(c, 2, v ? bytesOf(v) : null, target | 0, level | 0, 0, 0, w | 0, h | 0, format | 0, type | 0);
    }
    texSubImage2D(target, level, x, y, ...a) {
        if (a.length < 4) return this.#picture(3, target, level, x, y, ...a);
        const [w, h, format, type, v] = a;
        if (!ArrayBuffer.isView(v)) return wrong(this[core], INVALID_VALUE);
        send(this[core], 3, bytesOf(v), target | 0, level | 0, x | 0, y | 0, w | 0, h | 0, format | 0, type | 0);
    }
    // Of an <img>, a canvas or ImageData. It is stored with 8 bits a channel, whatever `type` says.
    #picture(kind, target, level, x, y, format, type, from) {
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
        if (align !== 1) put(c, STORE, 0x0CF5, 1);
        send(c, kind, bytesOf(bytes), target | 0, level | 0, x | 0, y | 0, p.w, p.h, format, 0x1401);
        if (align !== 1) put(c, STORE, 0x0CF5, align);
    }
    bindFramebuffer(target, b) {
        const c = this[core], n = nameOf(c, b, WebGLFramebuffer);
        if (n < 0) return;
        if (target !== 0x8D40) return wrong(c, INVALID_ENUM);
        c.framebuffer = b ?? null;
        if (b) b[core].bound = true;
        put(c, FRAMEBUFFER, target, n);
    }
    bindRenderbuffer(target, b) {
        const c = this[core], n = nameOf(c, b, WebGLRenderbuffer);
        if (n < 0) return;
        if (target !== 0x8D41) return wrong(c, INVALID_ENUM);
        c.renderbuffer = b ?? null;
        if (b) b[core].bound = true;
        put(c, RENDERBUFFER, target, n);
    }
    renderbufferStorage(target, format, w, h) {
        if (format === 0x84F9) return lacks(this[core], "DEPTH_STENCIL", "C4");
        put(this[core], STORAGE, target, format, w, h);
    }
    framebufferRenderbuffer(target, at, kind, b) {
        const c = this[core], n = nameOf(c, b, WebGLRenderbuffer);
        if (at === 0x821A) return lacks(c, "DEPTH_STENCIL", "C4");
        if (n >= 0) put(c, FB_RENDERBUFFER, target, at, kind, n);
    }
    framebufferTexture2D(target, at, kind, t, level) {
        const c = this[core], n = nameOf(c, t, WebGLTexture);
        if (n >= 0) put(c, FB_TEXTURE, target, at, kind, n, level);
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
    blendEquation(m) { put(this[core], BLEND_EQUATION, m, m); }
    blendFunc(s, d) { put(this[core], BLEND_FUNC, s, d, s, d); }
    enable(cap) { put(this[core], CAP, cap, 1); }
    disable(cap) { put(this[core], CAP, cap, 0); }
    isEnabled(cap) { return ask(this[core], ENABLED, cap) === 1; }
    stencilFunc(f, r, m) { put(this[core], STENCIL_FUNC, 0x408, f, r, m); }
    stencilMask(m) { put(this[core], STENCIL_MASK, 0x408, m); }
    stencilOp(a, b, d) { put(this[core], STENCIL_OP, 0x408, a, b, d); }
    getParameter(name) {
        const c = this[core], fixed = FIXED[name];
        if (fixed !== undefined) return Array.isArray(fixed) ? new (name === 0x0D3A ? Int32Array : name === 0x86A3 ? Uint32Array : Float32Array)(fixed) : fixed;
        if (name in c.store) return c.store[name];
        switch (name) {
        case 0x8894: return c.array;
        case 0x8895: return c.element;
        case 0x8069: return c.textures[c.unit] ?? null;
        case 0x8514: return null;
        case 0x8CA6: return c.framebuffer;
        case 0x8CA7: return c.renderbuffer;
        case 0x8B8D: return c.program;
        case 0x84E0: return 0x84C0 + c.unit;
        }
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
    ["colorMask", COLOR_MASK], ["cullFace", CULL], ["depthFunc", DEPTH_FUNC], ["depthMask", DEPTH_MASK], ["frontFace", FRONT], ["generateMipmap", MIPMAP],
    ["scissor", SCISSOR], ["stencilFuncSeparate", STENCIL_FUNC], ["stencilMaskSeparate", STENCIL_MASK], ["stencilOpSeparate", STENCIL_OP], ["viewport", VIEWPORT]])
    method(name, function (a, b, d, e) { put(this[core], op, a, b, d, e); });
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
        if (n > 0) put(c, op, n);
    });
KINDS.forEach(([name, C], kind) => {
    if (kind < 5) method("create" + name, function () { const c = this[core], n = ask(c, CREATE, kind); return n > 0 ? new C(c, n) : null; });
    method("delete" + name, function (o) {
        const c = this[core];
        if (!o || o[core].gone) return;
        const n = nameOf(c, o, C);
        if (n <= 0) return;
        o[core].gone = true;
        put(c, DELETE, kind, n);
        for (const k of ["array", "element", "framebuffer", "renderbuffer"]) if (c[k] === o) c[k] = null;
        c.textures = c.textures.map(t => t === o ? null : t);
    });
    method("is" + name, function (o) { return o instanceof C && o[core].c === this[core] && !o[core].gone && (o[core].bound || kind > 3); });
});
// Uniforms: kind as in gl.c (1 to 4 floats, 5 an integer, 9 and 16 a matrix).
function uniform(c, l, kind, v) {
    if (l === null || l === undefined) return;
    if (!(l instanceof WebGLUniformLocation)) throw new TypeError("Not a WebGLUniformLocation");
    if (l[core].c !== c) return wrong(c, INVALID_OPERATION);
    const each = kind === 5 ? 1 : kind, count = v.length / each;
    if (!v.length || count % 1 || v.length > 2048) return wrong(c, INVALID_VALUE);
    if (c.n + 4 + v.length > LONG) run(c);
    waiting.add(c);
    let n = c.n;
    c.i[n++] = UNIFORM; c.i[n++] = l[core].at; c.i[n++] = kind; c.i[n++] = count;
    (kind === 5 ? c.i : c.f).set(v, n);
    c.n = n + v.length;
}
for (let k = 1; k < 5; k++) {
    method(`uniform${k}f`, function (l, ...v) { while (v.length < k) v.push(NaN); if (v.length > k) v.length = k; uniform(this[core], l, k, v); });
    method(`uniform${k}fv`, function (l, v) { uniform(this[core], l, k, v); });
    if (k > 1) for (const name of [`uniform${k}i`, `uniform${k}iv`]) method(name, function () { lacks(this[core], name, "C1"); });
    method(`vertexAttrib${k}fv`, function (i, v) { this.vertexAttrib4f(i, v[0], k > 1 ? v[1] : 0, k > 2 ? v[2] : 0, k > 3 ? v[3] : 1); });
    if (k < 4) method(`vertexAttrib${k}f`, function (i, x, y, z) { this.vertexAttrib4f(i, x, k > 1 ? y : 0, k > 2 ? z : 0, 1); });
}
method("uniform1i", function (l, v) { uniform(this[core], l, 5, [v | 0]); });
method("uniform1iv", function (l, v) { uniform(this[core], l, 5, v); });
for (const [name, k] of [["uniformMatrix3fv", 9], ["uniformMatrix4fv", 16]])
    method(name, function (l, turned, v) { if (turned) wrong(this[core], INVALID_VALUE); else uniform(this[core], l, k, v); });
method("uniformMatrix2fv", function () { lacks(this[core], "uniformMatrix2fv", "C1"); });
method("texParameterf", function (target, name, v) { this.texParameteri(target, name, v); });
method("hint", function (target, mode) { if (target !== 0x8192 || !(mode >= 0x1100 && mode <= 0x1102)) wrong(this[core], INVALID_ENUM); });
method("sampleCoverage", function () {});                // there are no samples
for (const name of ["compressedTexImage2D", "compressedTexSubImage2D"]) method(name, function () { wrong(this[core], INVALID_ENUM); });
for (const name of ["copyTexImage2D", "copyTexSubImage2D"]) method(name, function () { lacks(this[core], name, "C6"); });
method("getShaderSource", function (s) { return nameOf(this[core], s, WebGLShader) > 0 ? s[core].source : null; });
for (const name of ["getAttachedShaders", "getBufferParameter", "getFramebufferAttachmentParameter", "getRenderbufferParameter", "getTexParameter", "getUniform",
                    "getVertexAttrib", "getVertexAttribOffset"]) method(name, function () { lacks(this[core], name, "C9"); return null; });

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
const FIXED = {0x1F00: "CardputerOS", 0x1F01: "TinyGL", 0x1F02: "WebGL 1.0 (CardputerOS, partial)", 0x8B8C: "WebGL GLSL ES 1.0 (partial)",
    0x0D33: 1024, 0x851C: 1024, 0x84E8: 512, 0x0D3A: [1024, 1024], 0x8869: 8, 0x8DFB: 128, 0x8DFC: 8, 0x8DFD: 32, 0x8872: 2, 0x8B4D: 4, 0x8B4C: 0, 0x846D: [1, 1], 0x846E: [1, 1],
    0x86A3: [], 0x0D50: 4, 0x0D52: 5, 0x0D53: 6, 0x0D54: 5, 0x0D55: 0, 0x0D56: 24, 0x0D57: 8, 0x80A8: 0, 0x80A9: 0, 0x80AA: 1, 0x80AB: false, 0x8192: 0x1100,
    0x8B9A: 0x1401, 0x8B9B: 0x1908, 0x0BD0: false, 0x809E: false, 0x80A0: false};
const CAPS = new Set([0x0B44, 0x0BE2, 0x0B90, 0x0B71, 0x0C11, 0x8037]);
const STATE = {0x8009: "i", 0x883D: "i", 0x80C8: "i", 0x80C9: "i", 0x80CA: "i", 0x80CB: "i", 0x8005: "f4", 0x0B21: "f", 0x0B45: "i", 0x0B46: "i", 0x0B70: "f2", 0x0B72: "b",
    0x0B73: "f", 0x0B74: "i", 0x0B91: "i", 0x0B92: "i", 0x0B94: "i", 0x0B95: "i", 0x0B96: "i", 0x0B97: "i", 0x0B93: "u", 0x0B98: "u", 0x8800: "i", 0x8801: "i", 0x8802: "i",
    0x8803: "i", 0x8CA3: "i", 0x8CA4: "u", 0x8CA5: "u", 0x0BA2: "i4", 0x0C10: "i4", 0x0C22: "f4", 0x0C23: "b4", 0x2A00: "f", 0x8038: "f"};
for (const C of [WebGLRenderingContext, ...KINDS.map(k => k[1]), WebGLUniformLocation, WebGLActiveInfo, WebGLShaderPrecisionFormat]) define(C.name, C);
return {
    Context: WebGLRenderingContext,
    // Is there a V3D, and room for one more?
    ready: () => host(NEW, 0, 0, 0, "1 1") >= 0,
    flushAll() { for (const c of [...waiting]) finish(c); },
};
})
