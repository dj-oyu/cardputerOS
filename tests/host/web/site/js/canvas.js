// Canvas 2D, checked from inside: what is drawn is read back.  The first two canvases are for the eye.
let good = 0, bad = 0;
const is = (what, got, wanted) => {
    if (JSON.stringify(got) === JSON.stringify(wanted)) good++;
    else { bad++; console.error(`${what}: ${JSON.stringify(got)}, not ${JSON.stringify(wanted)}`); }
};
const throws = (what, act, name) => { let e = null; try { act(); } catch (x) { e = x; } is(what, e?.name, name); };
const near = (what, got, wanted, by = 3) => is(`${what} (${got})`, got.length === wanted.length && got.every((v, i) => Math.abs(v - wanted[i]) <= by), true);
const make = (w = 20, h = 20, options) => {
    const e = document.createElement("canvas");
    e.width = w; e.height = h;
    return e.getContext("2d", options);
};
const at = (c, x, y) => [...c.getImageData(x, y, 1, 1).data];
const RED = [255, 0, 0, 255], BLUE = [0, 0, 255, 255], NONE = [0, 0, 0, 0], BLACK = [0, 0, 0, 255];

function shapes() {
    const c = document.getElementById("a").getContext("2d");
    const sky = c.createLinearGradient(0, 0, 0, 110);
    sky.addColorStop(0, "#036");
    sky.addColorStop(1, "#9cf");
    c.fillStyle = sky;
    c.fillRect(0, 0, 150, 110);
    const sun = c.createRadialGradient(110, 30, 2, 110, 30, 22);
    sun.addColorStop(0, "white"); sun.addColorStop(0.5, "gold"); sun.addColorStop(1, "rgba(255, 200, 0, 0)");
    c.fillStyle = sun;
    c.beginPath(); c.arc(110, 30, 22, 0, 7); c.fill();
    c.save();
    c.shadowColor = "rgba(0, 0, 0, .6)"; c.shadowBlur = 6; c.shadowOffsetX = c.shadowOffsetY = 3;
    c.fillStyle = "tomato";
    c.beginPath(); c.roundRect(12, 60, 60, 34, 8); c.fill();
    c.restore();
    c.save();
    c.translate(105, 80); c.rotate(Math.PI / 6);
    c.lineWidth = 3; c.strokeStyle = "white"; c.setLineDash([6, 4]);
    c.strokeRect(-20, -12, 40, 24);
    c.restore();
    c.fillStyle = "white"; c.font = "bold 14px sans-serif"; c.fillText("Canvas", 16, 82);
    c.strokeStyle = "yellow"; c.lineWidth = 2; c.lineJoin = "round";
    c.stroke(new Path2D("M 8 40 Q 20 10 32 40 T 56 40 L 70 20 z"));
}
function blends() {
    const c = document.getElementById("b").getContext("2d"), tile = make(8, 8);
    tile.fillStyle = "#ddd"; tile.fillRect(0, 0, 8, 8);
    tile.fillStyle = "#aaa"; tile.fillRect(0, 0, 4, 4); tile.fillRect(4, 4, 4, 4);
    c.fillStyle = c.createPattern(tile.canvas, "repeat");
    c.fillRect(0, 0, 150, 110);
    ["source-over", "multiply", "xor", "destination-out"].forEach((how, i) => {
        c.globalCompositeOperation = "source-over"; c.fillStyle = "#e33"; c.fillRect(6 + i * 36, 8, 20, 20);
        c.globalCompositeOperation = how; c.fillStyle = "rgba(30, 60, 230, .7)"; c.fillRect(16 + i * 36, 18, 20, 20);
    });
    c.globalCompositeOperation = "source-over";
    c.save();
    c.beginPath(); c.arc(30, 78, 22, 0, 7); c.clip();
    c.drawImage(document.getElementById("a"), 5, 50, 60, 60);
    c.restore();
    c.imageSmoothingEnabled = false;
    c.drawImage(tile.canvas, 60, 58, 40, 40);
    c.fillStyle = "navy"; c.textAlign = "right"; c.textBaseline = "top"; c.fillText("right", 146, 60);
    c.font = "italic 16px serif"; c.strokeStyle = "crimson"; c.strokeText("Ab", 146, 76);
}

function checks() {
    let c = make();
    is("context", [c instanceof CanvasRenderingContext2D, c.canvas.getContext("2d") === c, c.canvas.getContext("webgl"), document.createElement("canvas").width], [true, true, null, 300]);
    is("nothing yet", at(c, 0, 0), NONE);
    c.fillStyle = "red"; c.fillRect(5, 5, 10, 10);
    is("fillRect", [at(c, 4, 5), at(c, 5, 5), at(c, 14, 14), at(c, 15, 14)], [NONE, RED, RED, NONE]);
    c.fillStyle = "no colour";
    is("fillStyle", [c.fillStyle, (c.fillStyle = "rgb(0 0 255 / 50%)", c.fillStyle), (c.fillStyle = "BLUE", c.fillStyle)], ["#ff0000", "rgba(0, 0, 255, 0.502)", "#0000ff"]);
    c.clearRect(5, 5, 2, 2);
    is("clearRect", [at(c, 6, 6), at(c, 7, 7)], [NONE, RED]);

    c = make();
    c.save(); c.translate(10, 0); c.scale(2, 2); c.fillStyle = "blue"; c.fillRect(0, 0, 2, 2); c.restore(); c.fillRect(0, 0, 2, 2);
    is("save and restore", [at(c, 13, 3), at(c, 14, 3), at(c, 1, 1), c.fillStyle], [BLUE, NONE, BLACK, "#000000"]);
    c.setTransform(1, 2, 3, 4, 5, 6);
    const m = c.getTransform();
    is("getTransform", [m.a, m.b, m.c, m.d, m.e, m.f], [1, 2, 3, 4, 5, 6]);
    c.setTransform(0, 0, 0, 0, 0, 0); c.fillRect(0, 0, 20, 20); c.resetTransform();
    is("a flat transform draws nothing", at(c, 19, 19), NONE);

    c = make();
    c.beginPath(); c.moveTo(0, 0); c.lineTo(20, 0); c.lineTo(0, 20); c.closePath(); c.fillStyle = "red"; c.fill();
    is("path", [at(c, 3, 3), at(c, 18, 18), c.isPointInPath(3, 3), c.isPointInPath(18, 18)], [RED, NONE, true, false]);
    const ring = new Path2D(); ring.rect(0, 0, 20, 20); ring.rect(5, 5, 10, 10);
    c.clearRect(0, 0, 20, 20); c.fill(ring, "evenodd");
    is("even-odd", [at(c, 2, 2), at(c, 10, 10), c.isPointInPath(ring, 10, 10), c.isPointInPath(ring, 10, 10, "evenodd")], [RED, NONE, true, false]);
    is("the path stays", c.isPointInPath(3, 3), true);
    c.lineWidth = 4; c.beginPath(); c.moveTo(0, 10); c.lineTo(20, 10);
    is("isPointInStroke", [c.isPointInStroke(10, 11), c.isPointInStroke(10, 13)], [true, false]);
    const two = new Path2D("M0 0h4v4h-4z"), both = new Path2D(); both.addPath(two); both.addPath(two, {e: 10, f: 10});
    c.clearRect(0, 0, 20, 20); c.fill(both);
    is("addPath, SVG", [at(c, 2, 2), at(c, 12, 12), at(c, 7, 7)], [RED, RED, NONE]);
    throws("a negative radius", () => c.arc(0, 0, -1, 0, 1), "IndexSizeError");
    c.beginPath(); c.moveTo(0, 0); c.arcTo(20, 0, 20, 20, 10); c.lineTo(20, 20); c.lineTo(0, 20); c.clearRect(0, 0, 20, 20); c.fill();
    is("arcTo", [at(c, 19, 0), at(c, 10, 1), at(c, 19, 18)], [NONE, RED, RED]);

    c = make();
    c.beginPath(); c.rect(0, 0, 10, 20); c.save(); c.clip(); c.fillStyle = "blue"; c.fillRect(0, 0, 20, 20); c.restore();
    is("clip", [at(c, 9, 9), at(c, 10, 9)], [BLUE, NONE]);
    c.globalCompositeOperation = "copy"; c.fillStyle = "red"; c.fillRect(15, 15, 5, 5);
    is("copy clears the rest", [at(c, 9, 9), at(c, 16, 16)], [NONE, RED]);
    c.globalCompositeOperation = "destination-over"; c.fillStyle = "blue"; c.fillRect(0, 0, 20, 20);
    is("destination-over", [at(c, 9, 9), at(c, 16, 16)], [BLUE, RED]);
    c.globalCompositeOperation = "none of these";
    is("an unknown operation", c.globalCompositeOperation, "destination-over");

    c = make();
    c.globalAlpha = 0.5; c.fillStyle = "red"; c.fillRect(0, 0, 20, 20);
    near("globalAlpha", at(c, 1, 1), [255, 0, 0, 128]);
    c = make(20, 20, {alpha: false});
    is("without alpha", at(c, 1, 1), BLACK);
    c = make(100, 1);
    const g = c.createLinearGradient(0, 0, 100, 0);
    c.fillStyle = g; g.addColorStop(1, "blue"); g.addColorStop(0, "red"); c.fillRect(0, 0, 100, 1);
    near("gradient", at(c, 50, 0), [127, 0, 128, 255], 4);
    throws("a stop outside", () => g.addColorStop(2, "red"), "IndexSizeError");
    throws("a stop of no colour", () => g.addColorStop(0, "reddish"), "SyntaxError");

    const small = make(2, 2);
    small.fillStyle = "red"; small.fillRect(0, 0, 1, 2); small.fillStyle = "blue"; small.fillRect(1, 0, 1, 2);
    c = make(); c.fillStyle = c.createPattern(small.canvas, "repeat"); c.fillRect(0, 0, 20, 20);
    is("pattern", [at(c, 0, 0), at(c, 1, 0), at(c, 18, 9)], [RED, BLUE, RED]);
    c.imageSmoothingEnabled = false; c.drawImage(small.canvas, 0, 0, 20, 20);
    is("drawImage", [at(c, 9, 5), at(c, 10, 5)], [RED, BLUE]);
    c.drawImage(small.canvas, 1, 0, 1, 1, 0, 0, 10, 10);
    is("a part of it", at(c, 5, 5), BLUE);
    c.drawImage(c.canvas, 0, 0, 10, 10, 10, 10, 10, 10);
    is("a canvas on itself", at(c, 15, 15), BLUE);

    const px = new ImageData(new Uint8ClampedArray([1, 2, 3, 255, 200, 100, 50, 128]), 2, 1);
    c = make(); c.translate(5, 5); c.putImageData(px, -1, 0); c.putImageData(px, 18, 3);
    near("putImageData", [...at(c, 0, 0), ...at(c, 19, 3)], [200, 100, 50, 128, 200, 100, 50, 128], 1);
    c.putImageData(px, 0, 10, 0, 0, 1, 1);
    is("a part of the data", [at(c, 0, 10), at(c, 1, 10)], [[1, 2, 3, 255], NONE]);
    is("outside is empty", [...c.getImageData(-1, 10, 2, 1).data], [0, 0, 0, 0, 1, 2, 3, 255]);

    c.font = "bold  20PX  Arial , sans-serif";
    is("font", [c.font, (c.font = "huge", c.font)], ["bold 20px Arial, sans-serif", "bold 20px Arial, sans-serif"]);
    const wide = c.measureText("WWW").width, thin = c.measureText("i").width;
    is("measureText", [wide > 20, thin > 2, thin < 10, c.measureText("").width], [true, true, true, 0]);
    c = make(60, 30); c.font = "24px sans-serif"; c.fillText("■HH", 0, 24);
    const ink = c.getImageData(0, 0, 60, 30).data.filter((v, i) => i % 4 === 3 && v > 128).length;
    is("fillText", ink > 100, true);

    c.canvas.width = 60;
    is("a new size empties it", [c.getImageData(0, 0, 60, 30).data.some(v => v), c.font], [false, "10px sans-serif"]);
    is("toDataURL", c.canvas.toDataURL().slice(0, 26), "data:image/png;base64,iVBO");
    for (let i = 0; i < 6000; i++) c.save();
    for (let i = 0; i < 6000; i++) c.restore();
    c.fillStyle = "red"; c.fillRect(0, 0, 1e30, 1e30); c.setLineDash([1e-6]); c.lineWidth = 1e9; c.strokeRect(1, 1, 1e9, NaN); c.lineTo(Infinity, 1);
    is("odd numbers", at(c, 1, 1), RED);
    const huge = make(20000, 20000); huge.fillRect(0, 0, 9, 9);
    is("too large: empty", at(huge, 0, 0), NONE);
    throws("a size of nothing", () => c.getImageData(0, 0, 0, 1), "IndexSizeError");
}

const loaded = (e, src) => new Promise((done, stop) => { e.onload = () => done(e); e.onerror = () => stop(new Error("no picture")); e.src = src; });
async function pictures() {
    const img = await loaded(new Image(), "square.png");
    is("a picture's size", [img.naturalWidth > 0, img.complete], [true, true]);
    let c = make(); c.drawImage(img, 0, 0, 20, 20);
    is("drawn", at(c, 10, 10)[3], 255);
    is("no such file", await loaded(new Image(), "none.png").catch(e => e.message), "no picture");
    const red = make(4, 4); red.fillStyle = "red"; red.fillRect(0, 0, 4, 4);
    const back = await loaded(new Image(), red.canvas.toDataURL());
    c = make(); c.drawImage(back, 0, 0);
    is("a data: address", [back.width, at(c, 1, 1), at(c, 5, 5)], [4, RED, NONE]);
    if (globalThis.elsewhere) {
        const other = await loaded(new Image(), globalThis.elsewhere + "/square.png");
        c = make(); c.drawImage(other, 0, 0);
        throws("another site's picture", () => c.getImageData(0, 0, 1, 1), "SecurityError");
        throws("nor as PNG", () => c.canvas.toDataURL(), "SecurityError");
        const next = make(); next.drawImage(c.canvas, 0, 0);
        throws("nor by way of another canvas", () => next.getImageData(0, 0, 1, 1), "SecurityError");
    }
    const e = document.getElementById("copy");
    e.src = document.getElementById("a").toDataURL();
}
let frame = 0;
function animate() {
    const c = document.getElementById("c").getContext("2d"), t0 = performance.now();
    c.clearRect(0, 0, 150, 60);
    for (let i = 0; i < 40; i++) {
        c.fillStyle = `hsl(${i * 9} 80% 50%)`;
        c.beginPath(); c.arc(8 + (i * 17 + frame * 3) % 140, 30 + 20 * Math.sin((i + frame) / 3), 5, 0, 7); c.fill();
    }
    c.getImageData(0, 0, 1, 1);
    if (++frame < 20) requestAnimationFrame(animate);
    else console.log(`canvas: 20 frames, the last one ${(performance.now() - t0).toFixed(1)} ms`);
}
(async () => {
    try { shapes(); blends(); checks(); await pictures(); } catch (e) { bad++; console.error("stopped", e); }
    document.getElementById("out").textContent = `${good} good, ${bad} bad`;
    console.log(`canvas: ${good} good, ${bad} bad`);
    animate();
})();
