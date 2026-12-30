// WebGL, checked from inside: what is drawn is read back. Then a cube turns, with a picture from canvas 2D on its sides.
let good = 0, bad = 0;
const is = (what, got, wanted) => {
    if (JSON.stringify(got) === JSON.stringify(wanted)) good++;
    else { bad++; console.error(`${what}: ${JSON.stringify(got)}, not ${JSON.stringify(wanted)}`); }
};
const near = (what, got, wanted, by = 9) => is(`${what} (${got})`, got.length === wanted.length && got.every((v, i) => Math.abs(v - wanted[i]) <= by), true);
const at = (gl, x, y) => { const b = new Uint8Array(4); gl.readPixels(x, y, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, b); return [...b]; };
const RED = [255, 0, 0, 255], GREEN = [0, 255, 0, 255], BLUE = [0, 0, 255, 255], BLACK = [0, 0, 0, 255], WHITE = [255, 255, 255, 255], NONE = [0, 0, 0, 0];
const make = (w = 64, h = 64, options) => { const e = document.createElement("canvas"); e.width = w; e.height = h; return e.getContext("webgl", options); };
function program(gl, vertex, fragment) {
    const p = gl.createProgram();
    for (const [type, text] of [[gl.VERTEX_SHADER, vertex], [gl.FRAGMENT_SHADER, fragment]]) {
        const s = gl.createShader(type);
        gl.shaderSource(s, text);
        gl.compileShader(s);
        if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error("shader: " + gl.getShaderInfoLog(s));
        gl.attachShader(p, s);
        gl.deleteShader(s);
    }
    gl.linkProgram(p);
    if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error("program: " + gl.getProgramInfoLog(p));
    return p;
}
const FLAT = ["attribute vec2 pos; uniform float z; void main() { gl_Position = vec4(pos, z, 1.0); }", "precision mediump float; uniform vec4 ink; void main() { gl_FragColor = ink; }"];
const TEXTURED = ["attribute vec2 pos; varying vec2 uv; void main() { uv = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }",
                  "precision mediump float; varying vec2 uv; uniform sampler2D map; void main() { gl_FragColor = texture2D(map, uv); }"];
// The whole canvas as two triangles, in attribute 0.
function sheet(gl, values = [-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1]) {
    const b = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, b);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(values), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    return b;
}

function basics() {
    const e = document.createElement("canvas"), gl = e.getContext("webgl");
    is("one context", [e.getContext("experimental-webgl") === gl, e.getContext("2d"), e.getContext("webgl2"), gl.canvas === e, gl instanceof WebGLRenderingContext], [true, null, null, true, true]);
    is("constants", [gl.TRIANGLES, WebGLRenderingContext.FLOAT, gl.TEXTURE3, gl.UNPACK_FLIP_Y_WEBGL], [4, 0x1406, 0x84C3, 0x9240]);
    is("start", [gl.isEnabled(gl.DEPTH_TEST), gl.isEnabled(gl.CULL_FACE), gl.getParameter(gl.DEPTH_FUNC), [...gl.getParameter(gl.VIEWPORT)], gl.getError()],
        [false, false, gl.LESS, [0, 0, 300, 150], 0]);
    near("empty", at(gl, 5, 5), NONE);
    is("asked for", [gl.getContextAttributes().alpha, make(8, 8, {alpha: false}).getContextAttributes().alpha], [true, false]);
    near("empty without alpha", at(make(8, 8, {alpha: false}), 5, 5), BLACK);
    gl.clearColor(1, 0, 0, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    near("clear", at(gl, 299, 149), RED);
    is("outside", at(gl, 300, 0), NONE);
    gl.enable(gl.SCISSOR_TEST);
    gl.scissor(0, 0, 10, 10);
    gl.clearColor(0, 0, 1, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    near("scissor", [...at(gl, 9, 9), ...at(gl, 10, 10)], [...BLUE, ...RED]);
    near("clear color", [...gl.getParameter(gl.COLOR_CLEAR_VALUE)], [0, 0, 1, 1], 0);
    gl.enable(1);
    gl.enable(2);
    is("errors", [gl.getError(), gl.getError()], [gl.INVALID_ENUM, 0]);
    is("not lost", gl.isContextLost(), false);
    e.width = 0;
}

function drawing() {
    const gl = make(), p = program(gl, ...FLAT);
    is("program", [gl.getProgramParameter(p, gl.ACTIVE_UNIFORMS), gl.getProgramParameter(p, gl.ACTIVE_ATTRIBUTES), gl.getAttribLocation(p, "pos"), gl.getAttribLocation(p, "no"),
        gl.getUniformLocation(p, "no"), gl.getActiveAttrib(p, 0)?.name, gl.getActiveAttrib(p, 0)?.type], [2, 1, 0, -1, null, "pos", gl.FLOAT_VEC2]);
    const ink = gl.getUniformLocation(p, "ink"), z = gl.getUniformLocation(p, "z");
    sheet(gl);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    is("no program", gl.getError(), gl.INVALID_OPERATION);
    gl.useProgram(p);
    is("current", [gl.getParameter(gl.CURRENT_PROGRAM) === p, gl.isProgram(p), gl.isProgram(null)], [true, true, false]);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.uniform4f(ink, 0, 1, 0, 1);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    near("triangle", [...at(gl, 60, 4), ...at(gl, 4, 60)], [...GREEN, ...NONE]);
    // depth: what is behind does not show
    gl.enable(gl.DEPTH_TEST);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.uniform1f(z, -0.5); gl.uniform4fv(ink, [1, 0, 0, 1]); gl.drawArrays(gl.TRIANGLES, 0, 6);
    gl.uniform1f(z, 0.5); gl.uniform4fv(ink, new Float32Array(BLUE)); gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("depth", at(gl, 32, 32), RED);
    gl.disable(gl.DEPTH_TEST);
    gl.enable(gl.BLEND);
    gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
    gl.uniform4f(ink, 0, 0, 1, 0.5);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("blend", at(gl, 32, 32), [128, 0, 128, 191]);
    gl.disable(gl.BLEND);
    // indices, half of the canvas by the viewport
    const i = gl.createBuffer();
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, i);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint16Array([9, 9, 9, 0, 1, 2, 0, 2, 5]), gl.STATIC_DRAW);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.viewport(0, 0, 32, 64);
    gl.uniform4f(ink, 1, 1, 1, 1);
    gl.drawElements(gl.TRIANGLES, 6, gl.UNSIGNED_SHORT, 6);
    near("elements", [...at(gl, 30, 40), ...at(gl, 34, 40)], [...WHITE, ...NONE]);
    is("fine so far", gl.getError(), 0);
    gl.disable(gl.BLEND);
    gl.drawElements(gl.TRIANGLES, 3, gl.UNSIGNED_SHORT, -2);
    is("negative index offset", gl.getError(), gl.INVALID_VALUE);
    gl.disable(gl.BLEND);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 1);
    is("unaligned vertex offset", gl.getError(), gl.INVALID_OPERATION);
    gl.disable(gl.BLEND);
    let conversions = 0;
    gl.drawArrays(gl.TRIANGLES, 0, {valueOf() { conversions++; return 3; }});
    is("draw count converted once", conversions, 1);
    is("converted draw", gl.getError(), 0);
    gl.drawElements(gl.TRIANGLES, 9, gl.UNSIGNED_SHORT, 0);
    is("index outside", gl.getError(), gl.INVALID_OPERATION);
    gl.drawElements(gl.TRIANGLES, 3, gl.UNSIGNED_SHORT, 60000);
    is("indices outside", gl.getError(), gl.INVALID_OPERATION);
    gl.drawArrays(gl.TRIANGLES, 0, 0x7ffffffe);
    is("vertices outside", gl.getError(), gl.INVALID_OPERATION);
    gl.disableVertexAttribArray(0);
    gl.drawArrays(gl.LINES, 0, 0x7ffffffe);
    is("too many", gl.getError(), gl.INVALID_OPERATION);
    gl.drawArrays(7, 0, 4);
    is("no such shape", gl.getError(), gl.INVALID_ENUM);
    gl.bufferSubData(gl.ARRAY_BUFFER, 44, new Float32Array(2));
    is("behind the buffer", gl.getError(), gl.INVALID_VALUE);
    const other = make(8, 8);
    other.useProgram(p);
    is("of another context", [other.getError(), other.isProgram(p)], [gl.INVALID_OPERATION, false]);
    gl.deleteBuffer(i);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, i);
    is("deleted", [gl.getError(), gl.isBuffer(i)], [gl.INVALID_OPERATION, false]);
    const s = gl.createShader(gl.FRAGMENT_SHADER);
    gl.shaderSource(s, "void main() { nonsense }");
    gl.compileShader(s);
    is("bad shader", [gl.getShaderParameter(s, gl.COMPILE_STATUS), gl.getShaderInfoLog(s).length > 3], [false, true]);
}

function textures() {
    const gl = make(), p = program(gl, ...TEXTURED), t = gl.createTexture();
    gl.useProgram(p);
    sheet(gl);
    gl.bindTexture(gl.TEXTURE_2D, t);
    for (const k of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.texParameteri(gl.TEXTURE_2D, k, gl.NEAREST);
    for (const k of [gl.TEXTURE_WRAP_S, gl.TEXTURE_WRAP_T]) gl.texParameteri(gl.TEXTURE_2D, k, gl.CLAMP_TO_EDGE);
    const corners = () => { gl.drawArrays(gl.TRIANGLES, 0, 6); return [at(gl, 10, 10), at(gl, 50, 10), at(gl, 10, 50), at(gl, 50, 50)].flat(); };
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 2, 2, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array([RED, GREEN, BLUE, WHITE].flat()));
    near("texture", corners(), [RED, GREEN, BLUE, WHITE].flat());
    gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, true);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 2, 2, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array([RED, GREEN, BLUE, WHITE].flat()));
    near("flipped", corners(), [BLUE, WHITE, RED, GREEN].flat());
    gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.LUMINANCE, 2, 2, 0, gl.LUMINANCE, gl.UNSIGNED_BYTE, new Uint8Array([0, 255, 0, 0, 255, 0]));
    near("grey, rows of 4 bytes", corners(), [BLACK, WHITE, WHITE, BLACK].flat());
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 2, 2, 0, gl.RGBA, gl.UNSIGNED_SHORT_4_4_4_4, new Uint16Array([0xf00f, 0x0f0f, 0x00ff, 0xffff]));
    near("4444", corners(), [RED, GREEN, BLUE, WHITE].flat());
    is("fine so far", gl.getError(), 0);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 2, 2, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(15));
    is("too few bytes", gl.getError(), gl.INVALID_OPERATION);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 5000, 2, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    is("too wide", gl.getError(), gl.INVALID_VALUE);
    // from a canvas: its first row is the first row of the texture
    const from = document.createElement("canvas"), c = from.getContext("2d");
    from.width = from.height = 2;
    c.fillStyle = "red"; c.fillRect(0, 0, 2, 1); c.fillStyle = "blue"; c.fillRect(0, 1, 2, 1);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, from);
    near("canvas", corners(), [RED, RED, BLUE, BLUE].flat());
    gl.texSubImage2D(gl.TEXTURE_2D, 0, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, new ImageData(new Uint8ClampedArray(GREEN), 1, 1));
    near("a part", corners(), [RED, RED, BLUE, GREEN].flat());
    // into a texture and back
    const f = gl.createFramebuffer(), to = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, to);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 16, 16, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    for (const k of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.texParameteri(gl.TEXTURE_2D, k, gl.NEAREST);
    gl.bindFramebuffer(gl.FRAMEBUFFER, f);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, to, 0);
    // a width that the hardware would store beyond the end of the texture: the CPU draws it
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 10, 16, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    is("narrow target", gl.checkFramebufferStatus(gl.FRAMEBUFFER), gl.FRAMEBUFFER_COMPLETE);
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.viewport(0, 0, 10, 16);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("drawn on it", [...at(gl, 1, 1), ...at(gl, 9, 15), ...at(gl, 1, 15)], [RED, GREEN, BLUE].flat());
    gl.bindTexture(gl.TEXTURE_2D, to);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 16, 16, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    is("complete", gl.checkFramebufferStatus(gl.FRAMEBUFFER), gl.FRAMEBUFFER_COMPLETE);
    gl.clearColor(0, 1, 0, 0.5);
    gl.clear(gl.COLOR_BUFFER_BIT);
    near("off the screen", at(gl, 3, 3), [0, 255, 0, 128]);
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.viewport(0, 0, 16, 16);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    near("drawn off the screen", [...at(gl, 12, 2), ...at(gl, 2, 12)], [...RED, 0, 255, 0, 128]);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.viewport(0, 0, 64, 64);
    gl.bindTexture(gl.TEXTURE_2D, to);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    near("back", at(gl, 10, 10), RED);
    near("used", corners().slice(0, 3), [0, 255, 0]);
    is("fine", gl.getError(), 0);
}

// Uniforms of every kind, and what they are when asked for.
function uniforms() {
    const gl = make(32, 32), p = program(gl, "attribute vec2 pos; uniform mat2 turn; void main() { gl_Position = vec4(turn * pos, 0.0, 1.0); }",
        "precision mediump float; uniform ivec2 a; uniform ivec3 b; uniform ivec4 c; uniform bool on; uniform vec3 ink[2]; void main() { " +
        "gl_FragColor = on ? vec4(float(a.y) / 10.0, float(b.z) / 10.0, float(c.w) / 10.0, 1.0) : vec4(ink[1], 1.0); }");
    const u = name => gl.getUniformLocation(p, name);
    gl.useProgram(p);
    sheet(gl);
    gl.uniformMatrix2fv(u("turn"), false, [0.5, 0, 0, 1]);
    gl.uniform2i(u("a"), 3, 10); gl.uniform3iv(u("b"), [1, 2, 5]); gl.uniform4i(u("c"), 1, 2, 3, 0); gl.uniform1i(u("on"), 1);
    gl.uniform3fv(u("ink"), [0, 0, 0, 0, 1, 1]);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("integers", [...at(gl, 16, 16), ...at(gl, 2, 16)], [255, 128, 0, 255, ...NONE]);
    gl.uniform1i(u("on"), 0);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("an array", at(gl, 16, 16), [0, 255, 255, 255]);
    is("asked", [[...gl.getUniform(p, u("turn"))], [...gl.getUniform(p, u("a"))], gl.getUniform(p, u("b")).constructor.name, gl.getUniform(p, u("on")), [...gl.getUniform(p, u("ink[1]"))]],
        [[0.5, 0, 0, 1], [3, 10], "Int32Array", false, [0, 1, 1]]);
    const shaders = gl.getAttachedShaders(p);
    is("its shaders", [shaders.length, shaders[0] instanceof WebGLShader, gl.getShaderSource(shaders[0]).startsWith("attribute")], [2, true, true]);
    // Cross a 16-setter boundary. An invalid middle setter must not
    // discard the valid prefix or prevent the final colour change.
    const turnBatch = u("turn"), shade = u("ink[1]"), wrong = u("a");
    gl.uniformMatrix2fv(turnBatch, false, [1, 0, 0, 1]);
    for (let i = 0; i < 17; ++i) gl.uniform3f(shade, 1, 0, 0);
    gl.uniform2f(wrong, 2, 3);
    gl.uniform3f(shade, 0, 1, 0);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    is("uniform batch error", gl.getError(), gl.INVALID_OPERATION);
    near("uniform batch tail", at(gl, 2, 16), [0, 255, 0, 255]);
    gl.uniform2f(u("a"), 1, 2);
    is("another kind", gl.getError(), gl.INVALID_OPERATION);
    gl.uniform3i(u("b"), 1, 2);
    is("fine", gl.getError(), 0);
    // The short way of page_gl.rs is for the usual values and a list that has something in it; the others are to give the same.
    const turn = u("turn"), one = new Float32Array([1, 2, 3, 4, 5, 6, 7, 8]), get = name => [...gl.getUniform(p, u(name))];
    const both = (what, name, f, wanted, error = 0) => { for (const first of [false, true]) {
        gl.uniformMatrix2fv(turn, false, [0, 0, 0, 0]); gl.uniform3iv(u("b"), [0, 0, 0]); gl.uniform3fv(u("ink"), [0, 0, 0, 0, 0, 0]); gl.getError();
        if (first) gl.disable(gl.BLEND);
        f();
        const e = gl.getError();
        is(`${what}, ${first ? "short" : "empty list"}`, [e, get(name)], [error, wanted]);
    } };
    both("a matrix", "turn", () => gl.uniformMatrix2fv(turn, false, new Float32Array([1, 2, 3, 4])), [1, 2, 3, 4]);
    both("a part of an array", "turn", () => gl.uniformMatrix2fv(turn, false, one.subarray(2, 6)), [3, 4, 5, 6]);
    both("doubles", "turn", () => gl.uniformMatrix2fv(turn, false, new Float64Array([1, 2, 3, 4])), [1, 2, 3, 4]);
    both("0 for false", "turn", () => gl.uniformMatrix2fv(turn, 0, new Float32Array([1, 2, 3, 4])), [1, 2, 3, 4]);
    both("turned", "turn", () => gl.uniformMatrix2fv(turn, true, new Float32Array([1, 2, 3, 4])), [0, 0, 0, 0], gl.INVALID_VALUE);
    both("too short", "turn", () => gl.uniformMatrix2fv(turn, false, new Float32Array(3)), [0, 0, 0, 0], gl.INVALID_VALUE);
    both("no place", "turn", () => gl.uniformMatrix2fv(null, false, new Float32Array([1, 2, 3, 4])), [0, 0, 0, 0]);
    both("three", "ink[0]", () => gl.uniform3f(u("ink[0]"), 1, -0.5, 1e30), [1, -0.5, Math.fround(1e30)]);
    both("texts and nothing", "ink[0]", () => gl.uniform3f(u("ink[0]"), "2", true, null), [2, 1, 0]);
    both("integers", "b", () => gl.uniform3i(u("b"), -1, 2147483647, 5), [-1, 2147483647, 5]);
    both("cut to integers", "b", () => gl.uniform3i(u("b"), 1.9, -2.5, true), [1, -2, 1]);
    const other = make(8, 8), q = program(other, ...FLAT);
    other.useProgram(q);
    both("a place of another context", "turn", () => gl.uniform4f(other.getUniformLocation(q, "ink"), 1, 1, 1, 1), [0, 0, 0, 0], gl.INVALID_OPERATION);
    const throws = f => { gl.disable(gl.BLEND); try { f(); return "nothing"; } catch (e) { return e.name; } };
    is("no place at all", [throws(() => gl.uniform1f({}, 1)), throws(() => gl.uniform1f.call({}, turn, 1)), throws(() => gl.uniform1f(1, 1))], ["TypeError", "TypeError", "TypeError"]);
    is("the functions", [gl.uniform3f.name, gl.uniform3f.length, gl.uniformMatrix4fv.name, gl.uniformMatrix4fv.length, gl.uniform1i.length], ["uniform3f", 4, "uniformMatrix4fv", 3, 2]);
    // Many more than the list holds: none is lost at its end.
    for (let i = 0; i < 5000; i++) { gl.uniform3f(u.ink ??= u("ink[0]"), i, i + 1, i + 2); if (i % 997 === 0) is("in a long list", get("ink[0]"), [i, i + 1, i + 2]); }
    is("at its end", [get("ink[0]"), gl.getError()], [[4999, 5000, 5001], 0]);
}

// Cube maps, eight textures at once, copies of what is drawn, depth with stencil.
function pictures() {
    const gl = make(32, 32), dot = c => new Uint8Array(c), one = (target, c) => gl.texImage2D(target, 0, gl.RGBA, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, dot(c));
    const sharp = kind => { for (const k of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.texParameteri(kind, k, gl.NEAREST); };
    sheet(gl);
    const sky = program(gl, "attribute vec2 pos; varying vec3 way; uniform vec3 to; void main() { way = to; gl_Position = vec4(pos, 0.0, 1.0); }",
        "precision mediump float; varying vec3 way; uniform samplerCube sky; void main() { gl_FragColor = textureCube(sky, way); }");
    const cubeMap = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_CUBE_MAP, cubeMap);
    [RED, GREEN, BLUE, WHITE, [255, 255, 0, 255], [0, 255, 255, 255]].forEach((c, i) => one(gl.TEXTURE_CUBE_MAP_POSITIVE_X + i, c));
    sharp(gl.TEXTURE_CUBE_MAP);
    gl.useProgram(sky);
    const seen = [];
    for (const way of [[1, 0, 0], [0, 1, 0], [0, 0, -1]]) {
        gl.uniform3fv(gl.getUniformLocation(sky, "to"), way);
        gl.drawArrays(gl.TRIANGLES, 0, 6);
        seen.push(...at(gl, 9, 9));
    }
    near("cube map", seen, [RED, BLUE, [0, 255, 255, 255]].flat());
    is("bound", [gl.getParameter(gl.TEXTURE_BINDING_CUBE_MAP) === cubeMap, gl.getParameter(gl.TEXTURE_BINDING_2D), gl.getTexParameter(gl.TEXTURE_CUBE_MAP, gl.TEXTURE_MAG_FILTER), gl.getError()],
        [true, null, gl.NEAREST, 0]);
    // eight textures, each an eighth of the light
    const names = [...Array(8).keys()], all = program(gl, TEXTURED[0],
        `precision mediump float; varying vec2 uv; ${names.map(i => `uniform sampler2D t${i};`).join(" ")} void main() { gl_FragColor = vec4(0.0, 0.0, 0.0, 1.0)${names.map(i => ` + texture2D(t${i}, uv)`).join("")}; }`);
    gl.useProgram(all);
    is("units", gl.getParameter(gl.MAX_TEXTURE_IMAGE_UNITS), 8);
    for (const i of names) {
        gl.activeTexture(gl.TEXTURE0 + i);
        gl.bindTexture(gl.TEXTURE_2D, gl.createTexture());
        one(gl.TEXTURE_2D, [32, i === 7 ? 200 : 0, i === 0 ? 100 : 0, 0]);
        sharp(gl.TEXTURE_2D);
        gl.uniform1i(gl.getUniformLocation(all, "t" + i), i);
    }
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("eight textures", at(gl, 5, 5), [255, 200, 100, 255]);
    is("fine so far", gl.getError(), 0);
    // a copy of the canvas, and of a part
    gl.activeTexture(gl.TEXTURE0);
    const plain = program(gl, ...TEXTURED), to = gl.createTexture();
    gl.useProgram(plain);
    gl.clearColor(1, 0, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT);
    gl.bindTexture(gl.TEXTURE_2D, to);
    gl.copyTexImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 0, 0, 16, 16, 0);
    sharp(gl.TEXTURE_2D);
    gl.clearColor(0, 0, 1, 1); gl.clear(gl.COLOR_BUFFER_BIT);
    gl.copyTexSubImage2D(gl.TEXTURE_2D, 0, 8, 0, 4, 4, 8, 16);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("copied", [...at(gl, 4, 9), ...at(gl, 28, 9)], [...RED, ...BLUE]);
    gl.copyTexImage2D(gl.TEXTURE_2D, 0, gl.LUMINANCE, 0, 0, 16, 16, 0);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("copied in grey", at(gl, 4, 9), WHITE);
    is("copies are fine", gl.getError(), 0);
    // one renderbuffer for depth and stencil
    const f = gl.createFramebuffer(), rb = gl.createRenderbuffer(), pic = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, pic);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 16, 16, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    gl.bindFramebuffer(gl.FRAMEBUFFER, f);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, pic, 0);
    is("not yet one", gl.isRenderbuffer(rb), false);
    gl.bindRenderbuffer(gl.RENDERBUFFER, rb);
    gl.renderbufferStorage(gl.RENDERBUFFER, gl.DEPTH_STENCIL, 16, 16);
    gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_STENCIL_ATTACHMENT, gl.RENDERBUFFER, rb);
    const size = k => gl.getRenderbufferParameter(gl.RENDERBUFFER, k), part = (at, k) => gl.getFramebufferAttachmentParameter(gl.FRAMEBUFFER, at, k);
    is("depth and stencil", [gl.checkFramebufferStatus(gl.FRAMEBUFFER), gl.isRenderbuffer(rb), size(gl.RENDERBUFFER_WIDTH), size(gl.RENDERBUFFER_INTERNAL_FORMAT), size(gl.RENDERBUFFER_STENCIL_SIZE),
        part(gl.COLOR_ATTACHMENT0, gl.FRAMEBUFFER_ATTACHMENT_OBJECT_NAME) === pic, part(gl.DEPTH_ATTACHMENT, gl.FRAMEBUFFER_ATTACHMENT_OBJECT_NAME) === rb, gl.getParameter(gl.FRAMEBUFFER_BINDING) === f],
        [gl.FRAMEBUFFER_COMPLETE, true, 16, gl.DEPTH_STENCIL, 8, true, true, true]);
    const flat = program(gl, ...FLAT), ink = gl.getUniformLocation(flat, "ink"), z = gl.getUniformLocation(flat, "z");
    gl.useProgram(flat);
    gl.viewport(0, 0, 16, 16);
    gl.clearColor(0, 0, 0, 1);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT | gl.STENCIL_BUFFER_BIT);
    gl.enable(gl.STENCIL_TEST); gl.enable(gl.DEPTH_TEST);
    gl.stencilFunc(gl.ALWAYS, 1, 255); gl.stencilOp(gl.KEEP, gl.KEEP, gl.REPLACE);
    gl.uniform1f(z, 0); gl.uniform4f(ink, 1, 0, 0, 1); gl.drawArrays(gl.TRIANGLES, 0, 3);
    gl.stencilFunc(gl.EQUAL, 0, 255); gl.uniform1f(z, 0.5); gl.uniform4f(ink, 0, 1, 0, 1); gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("masked", [...at(gl, 13, 2), ...at(gl, 2, 13)], [...RED, ...GREEN]);
    is("pictures are fine", gl.getError(), 0);
}

// Points, many of one shape, sets of attributes, the smaller and the larger, questions about them.
function shapes() {
    const gl = make(64, 64), p = program(gl, "attribute vec2 pos; uniform float size; void main() { gl_Position = vec4(pos, 0.0, 1.0); gl_PointSize = size; }",
        "precision mediump float; void main() { vec2 q = gl_PointCoord - 0.5; if (dot(q, q) > 0.25) discard; gl_FragColor = vec4(gl_PointCoord, 0.0, 1.0); }");
    gl.useProgram(p);
    const b = sheet(gl, [0, 0]);
    gl.uniform1f(gl.getUniformLocation(p, "size"), 32);
    gl.clearColor(0, 0, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT);
    gl.drawArrays(gl.POINTS, 0, 1);
    near("a round point", [...at(gl, 32, 32), ...at(gl, 18, 18), ...at(gl, 44, 32), ...at(gl, 32, 20)], [128, 128, 0, 255, ...BLACK, 224, 128, 0, 255, 128, 224, 0, 255], 14);
    is("sizes", [...gl.getParameter(gl.ALIASED_POINT_SIZE_RANGE)], [1, 64]);
    is("questions", [gl.getBufferParameter(gl.ARRAY_BUFFER, gl.BUFFER_SIZE), gl.getBufferParameter(gl.ARRAY_BUFFER, gl.BUFFER_USAGE), gl.getParameter(gl.ARRAY_BUFFER_BINDING) === b, gl.isBuffer(b),
        gl.getVertexAttrib(0, gl.VERTEX_ATTRIB_ARRAY_ENABLED), gl.getVertexAttrib(0, gl.VERTEX_ATTRIB_ARRAY_SIZE), gl.getVertexAttrib(0, gl.VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) === b,
        [...gl.getVertexAttrib(5, gl.CURRENT_VERTEX_ATTRIB)], gl.getVertexAttribOffset(0, gl.VERTEX_ATTRIB_ARRAY_POINTER)], [8, gl.STATIC_DRAW, true, true, true, 2, true, [0, 0, 0, 1], 0]);
    is("a wrong question", [gl.getBufferParameter(gl.ARRAY_BUFFER, 1), gl.getError(), gl.getError()], [null, gl.INVALID_ENUM, 0]);
    // four of one square, moved and coloured by attributes of their own
    is("extensions", [["ANGLE_instanced_arrays", "WEBGL_debug_renderer_info", "EXT_blend_minmax", "OES_element_index_uint", "OES_vertex_array_object",
        "OES_standard_derivatives", "OES_texture_float", "OES_texture_half_float", "OES_texture_float_linear", "OES_texture_half_float_linear"].every(k => gl.getSupportedExtensions().includes(k) && gl.getExtension(k)), gl.getExtension("no"), gl.getExtension("angle_INSTANCED_arrays") === gl.getExtension("ANGLE_instanced_arrays")], [true, null, true]);
    is("the names of the renderer", gl.getParameter(gl.getExtension("WEBGL_debug_renderer_info").UNMASKED_RENDERER_WEBGL), gl.getParameter(gl.RENDERER));
    const many = gl.getExtension("ANGLE_instanced_arrays"), sets = gl.getExtension("OES_vertex_array_object");
    const q = program(gl, "attribute vec2 pos; attribute vec2 at; attribute vec3 color; varying vec3 c; void main() { c = color; gl_Position = vec4(pos * 0.25 + at, 0.0, 1.0); }",
        "precision mediump float; varying vec3 c; void main() { gl_FragColor = vec4(c, 1.0); }");
    gl.useProgram(q);
    const old = sets.createVertexArrayOES(), set = sets.createVertexArrayOES();
    is("no set yet", [gl.getParameter(sets.VERTEX_ARRAY_BINDING_OES), sets.isVertexArrayOES(set)], [null, false]);
    sets.bindVertexArrayOES(set);
    const attribute = (name, n, values, divisor) => {
        const i = gl.getAttribLocation(q, name);
        gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
        gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(values), gl.STATIC_DRAW);
        gl.enableVertexAttribArray(i);
        gl.vertexAttribPointer(i, n, gl.FLOAT, false, 0, 0);
        many.vertexAttribDivisorANGLE(i, divisor);
    };
    attribute("pos", 2, [-1, -1, 1, -1, 1, 1, -1, 1], 0);
    attribute("at", 2, [-0.5, -0.5, 0.5, -0.5, -0.5, 0.5, 0.5, 0.5], 1);
    attribute("color", 3, [1, 0, 0, 0, 0, 1], 2);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, gl.createBuffer());
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint8Array([0, 1, 2, 0, 2, 3]), gl.STATIC_DRAW);
    sets.bindVertexArrayOES(old);
    is("another set", [gl.getParameter(gl.ELEMENT_ARRAY_BUFFER_BINDING), gl.getVertexAttrib(0, gl.VERTEX_ATTRIB_ARRAY_ENABLED)], [null, false]);
    sets.bindVertexArrayOES(set);
    is("back", [gl.getParameter(gl.ELEMENT_ARRAY_BUFFER_BINDING) instanceof WebGLBuffer, gl.getParameter(sets.VERTEX_ARRAY_BINDING_OES) === set, sets.isVertexArrayOES(set)], [true, true, true]);
    gl.clear(gl.COLOR_BUFFER_BIT);
    many.drawElementsInstancedANGLE(gl.TRIANGLES, 6, gl.UNSIGNED_BYTE, 0, 4);
    near("four squares", [[16, 16], [48, 16], [16, 48], [48, 48], [32, 32]].flatMap(([x, y]) => at(gl, x, y)), [RED, RED, BLUE, BLUE, BLACK].flat());
    gl.clear(gl.COLOR_BUFFER_BIT);
    many.drawArraysInstancedANGLE(gl.TRIANGLE_FAN, 0, 4, 1);
    near("one of them", [...at(gl, 16, 16), ...at(gl, 48, 16)], [...RED, ...BLACK]);
    is("fine", gl.getError(), 0);
    many.drawArraysInstancedANGLE(gl.TRIANGLE_FAN, 0, 4, 400000);
    is("too many", gl.getError(), gl.INVALID_OPERATION);
    many.drawArraysInstancedANGLE(gl.TRIANGLES, 0, 4, 9);
    is("behind an attribute", gl.getError(), gl.INVALID_OPERATION);
    sets.deleteVertexArrayOES(set);
    is("a set less", [sets.isVertexArrayOES(set), gl.getParameter(sets.VERTEX_ARRAY_BINDING_OES)], [false, null]);
    // the larger of two colours
    const flat = program(gl, ...FLAT);
    gl.useProgram(flat);
    sheet(gl);
    gl.clearColor(0.8, 0.2, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT);
    gl.enable(gl.BLEND);
    gl.blendEquation(gl.getExtension("EXT_blend_minmax").MAX_EXT);
    gl.uniform4f(gl.getUniformLocation(flat, "ink"), 0.4, 0.6, 0, 1);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("the larger", at(gl, 9, 9), [204, 153, 0, 255]);
    gl.sampleCoverage(0.5, true); gl.hint(gl.GENERATE_MIPMAP_HINT, gl.NICEST);
    is("kept", [gl.getParameter(gl.SAMPLE_COVERAGE_VALUE), gl.getParameter(gl.SAMPLE_COVERAGE_INVERT), gl.getParameter(gl.GENERATE_MIPMAP_HINT), gl.getError()], [0.5, true, gl.NICEST, 0]);
}

// More vertices than one piece of work has, after an error that nobody asked for: all of them are drawn.
function long() {
    const gl = make(32, 32), p = program(gl, ...FLAT), v = [];
    gl.useProgram(p);
    for (let i = 0; i < 2000; i++) v.push(-1, -1, -0.9, -1, -1, -0.9);
    sheet(gl, [...v, -1, -1, 1, -1, 1, 1]);
    gl.uniform4f(gl.getUniformLocation(p, "ink"), 0, 1, 0, 1);
    gl.enable(0x1234);
    gl.drawArrays(gl.TRIANGLES, 0, 6003);
    near("a long draw", at(gl, 28, 4), GREEN);
    is("the old error", [gl.getError(), gl.getError()], [gl.INVALID_ENUM, 0]);
}

// What of a canvas is transparent lets the page through; another size makes an empty canvas of that size.
function clear() {
    const seen = (gl, x, y) => {
        const c = document.createElement("canvas"), d = c.getContext("2d");
        c.width = c.height = 40;
        d.fillStyle = "#00f"; d.fillRect(0, 0, 40, 40);
        d.drawImage(gl.canvas, 0, 0);
        return [...d.getImageData(x, y, 1, 1).data];
    };
    for (const [name, options, color, wanted] of [["multiplied", {}, [0.5, 0, 0, 0.5], [128, 0, 128, 255]], ["straight", {premultipliedAlpha: false}, [1, 0, 0, 0.5], [128, 0, 128, 255]],
                                                  ["opaque", {alpha: false}, [0.5, 0, 0, 0.5], [128, 0, 0, 255]], ["more than alpha", {}, [1, 0, 0, 0], BLUE]]) {
        const gl = make(20, 20, options);
        gl.clearColor(...color); gl.clear(gl.COLOR_BUFFER_BIT);
        near(name, [...seen(gl, 10, 10), ...seen(gl, 30, 10)], [...wanted, ...BLUE]);
        if (name === "multiplied") {
            gl.canvas.width = 36; gl.canvas.height = 30;
            is("another size", [gl.drawingBufferWidth, ...gl.getParameter(gl.VIEWPORT)], [36, 0, 0, 20, 20]);
            near("empty again", at(gl, 5, 5), NONE);
            gl.clearColor(0, 1, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT);
            near("all of it", [...at(gl, 35, 29), ...seen(gl, 35, 29), ...seen(gl, 38, 29)], [GREEN, GREEN, BLUE].flat());
        }
        gl.canvas.width = 0;
    }
    const gl = document.getElementById("glass").getContext("webgl"), p = program(gl, "attribute vec2 pos; varying vec2 at; void main() { at = pos; gl_Position = vec4(pos, 0.0, 1.0); }",
        "precision mediump float; varying vec2 at; void main() { float a = 1.0 - length(at); if (a < 0.0) a = 0.0; gl_FragColor = vec4(a, a * 0.5, 0.0, a); }");
    gl.useProgram(p);
    sheet(gl);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("glass", [...at(gl, 40, 30), ...at(gl, 0, 0)], [250, 125, 0, 250, ...NONE], 12);
}

// A canvas larger than the target of the C API is drawn smaller; its coordinates stay.
function large() {
    const gl = document.getElementById("big").getContext("webgl", {preserveDrawingBuffer: true}), p = program(gl, ...FLAT);
    is("size", [gl.drawingBufferWidth, gl.drawingBufferHeight, ...gl.getParameter(gl.VIEWPORT)], [600, 440, 0, 0, 600, 440]);
    gl.useProgram(p);
    sheet(gl);
    gl.clearColor(0, 0.4, 0.6, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.viewport(300, 220, 300, 220);
    gl.uniform4f(gl.getUniformLocation(p, "ink"), 1, 0.8, 0, 1);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    near("large", [...at(gl, 590, 230), ...at(gl, 290, 230), ...at(gl, 310, 430)], [255, 204, 0, 255, 0, 102, 153, 255, 0, 102, 153, 255]);
    const t = gl.createTexture(), q = program(gl, ...TEXTURED);
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.copyTexImage2D(gl.TEXTURE_2D, 0, gl.RGB, 580, 220, 16, 16, 0);
    gl.copyTexSubImage2D(gl.TEXTURE_2D, 0, 0, 0, 0, 0, 8, 16);
    for (const k of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.texParameteri(gl.TEXTURE_2D, k, gl.NEAREST);
    gl.useProgram(q);
    gl.viewport(0, 0, 100, 100);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    near("copied from a large one", [...at(gl, 80, 40), ...at(gl, 20, 40)], [255, 204, 0, 255, 0, 102, 153, 255]);
    // canvas 2D takes the picture
    const c = document.createElement("canvas").getContext("2d");
    c.drawImage(gl.canvas, 0, 0, 60, 44);
    near("drawn on 2D", [...c.getImageData(58, 20, 1, 1).data, ...c.getImageData(5, 20, 1, 1).data], [255, 204, 0, 255, 0, 102, 153, 255]);
}

const CUBE = [`attribute vec3 pos; attribute vec2 tex; attribute vec3 normal; uniform mat4 mvp; varying vec2 uv; varying float light;
void main() { uv = tex; light = 0.6 + 0.4 * dot(normal, vec3(0.3, 0.8, 0.5)); gl_Position = mvp * vec4(pos, 1.0); }`,
`precision mediump float; varying vec2 uv; varying float light; uniform sampler2D map;
void main() { gl_FragColor = vec4(texture2D(map, uv).rgb * light, 1.0); }`];
function cube() {
    const gl = document.getElementById("cube").getContext("webgl"), p = program(gl, ...CUBE);
    const v = [];                          // pos, tex, normal: 32 bytes, as the V3D reads them in place
    for (let axis = 0; axis < 3; axis++) for (const side of [-1, 1]) for (const [a, b] of [[0, 0], [1, 0], [1, 1], [0, 0], [1, 1], [0, 1]]) {
        const pos = [0, 0, 0], normal = [0, 0, 0];
        pos[axis] = normal[axis] = side; pos[(axis + 1) % 3] = a * 2 - 1; pos[(axis + 2) % 3] = b * 2 - 1;
        v.push(...pos, a, b, ...normal);
    }
    gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(v), gl.STATIC_DRAW);
    [["pos", 3, 0], ["tex", 2, 12], ["normal", 3, 20]].forEach(([name, n, from]) => {
        const i = gl.getAttribLocation(p, name);
        gl.enableVertexAttribArray(i);
        gl.vertexAttribPointer(i, n, gl.FLOAT, false, 32, from);
    });
    const side = document.createElement("canvas"), c = side.getContext("2d");
    side.width = side.height = 64;
    c.fillStyle = "#246"; c.fillRect(0, 0, 64, 64);
    c.strokeStyle = "gold"; c.lineWidth = 6; c.strokeRect(3, 3, 58, 58);
    c.fillStyle = "tomato"; c.beginPath(); c.arc(32, 32, 16, 0, 7); c.fill();
    gl.bindTexture(gl.TEXTURE_2D, gl.createTexture());
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, side);
    for (const k of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.texParameteri(gl.TEXTURE_2D, k, gl.LINEAR);
    for (const k of [gl.TEXTURE_WRAP_S, gl.TEXTURE_WRAP_T]) gl.texParameteri(gl.TEXTURE_2D, k, gl.CLAMP_TO_EDGE);
    gl.useProgram(p);
    gl.enable(gl.DEPTH_TEST);
    gl.clearColor(0.05, 0.05, 0.12, 1);
    const where = gl.getUniformLocation(p, "mvp"), COUNT = 40;
    let n = 0, js = 0, t0 = 0;
    const turn = now => {
        const t = performance.now(), a = n * 0.09, cy = Math.cos(a), sy = Math.sin(a), cx = Math.cos(0.5), sx = Math.sin(0.5), f = 2.2, k = 150 / 110;
        if (!n) t0 = now;
        // perspective * move back by 5 * tilt * turn, column by column; near 1, far 10
        const rows = [[cy, 0, sy, 0], [sx * sy, cx, -sx * cy, 0], [-cx * sy, sx, cx * cy, -5]];
        const m = new Float32Array(16);
        for (let i = 0; i < 4; i++) {
            m[4 * i] = f / k * rows[0][i]; m[4 * i + 1] = f * rows[1][i];
            m[4 * i + 2] = -11 / 9 * rows[2][i] + (i === 3 ? -20 / 9 : 0); m[4 * i + 3] = -rows[2][i];
        }
        gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
        gl.uniformMatrix4fv(where, false, m);
        gl.drawArrays(gl.TRIANGLES, 0, 36);
        js += performance.now() - t;
        if (++n < COUNT) requestAnimationFrame(turn);
        else {
            const p = at(gl, 75, 55);
            console.log(`cube: ${COUNT} frames, ${((now - t0) / (COUNT - 1)).toFixed(1)} ms each, ${(js / COUNT).toFixed(2)} ms of script, middle ${p}, error ${gl.getError()}`);
        }
    };
    requestAnimationFrame(turn);
}
for (const f of [basics, drawing, textures, uniforms, pictures, shapes, long, clear, large, cube]) try { f(); } catch (e) { bad++; console.error(f.name, e); }
document.getElementById("out").textContent = `${good} good, ${bad} bad`;
console.log(`webgl: ${good} good, ${bad} bad`);
