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
    near("empty", at(gl, 5, 5), BLACK);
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
    near("triangle", [...at(gl, 60, 4), ...at(gl, 4, 60)], [...GREEN, ...BLACK]);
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
    near("blend", at(gl, 32, 32), [128, 0, 128, 255]);
    gl.disable(gl.BLEND);
    // indices, half of the canvas by the viewport
    const i = gl.createBuffer();
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, i);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint16Array([9, 9, 9, 0, 1, 2, 0, 2, 5]), gl.STATIC_DRAW);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.viewport(0, 0, 32, 64);
    gl.uniform4f(ink, 1, 1, 1, 1);
    gl.drawElements(gl.TRIANGLES, 6, gl.UNSIGNED_SHORT, 6);
    near("elements", [...at(gl, 30, 40), ...at(gl, 34, 40)], [...WHITE, ...BLACK]);
    is("fine so far", gl.getError(), 0);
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
        // a width that the hardware would store beyond the end of the texture
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 10, 16, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    const narrow = gl.checkFramebufferStatus(gl.FRAMEBUFFER);
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    is("narrow target", [narrow, gl.getError()], [gl.FRAMEBUFFER_UNSUPPORTED, gl.INVALID_FRAMEBUFFER_OPERATION]);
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
    // canvas 2D takes the picture
    const c = document.createElement("canvas").getContext("2d");
    c.drawImage(gl.canvas, 0, 0, 60, 44);
    near("drawn on 2D", [...c.getImageData(58, 20, 1, 1).data, ...c.getImageData(5, 40, 1, 1).data], [255, 204, 0, 255, 0, 102, 153, 255]);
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
for (const f of [basics, drawing, textures, large, cube]) try { f(); } catch (e) { bad++; console.error(f.name, e); }
document.getElementById("out").textContent = `${good} good, ${bad} bad`;
console.log(`webgl: ${good} good, ${bad} bad`);
