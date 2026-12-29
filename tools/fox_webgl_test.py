"""Build a local WebGL 1 test page with a nine-chapter contact sheet.

Run python tools/fox_webgl_test.py and open build/foxport/index.html.
Uses only the local sketch and module. No HTTP server or npm dependencies.
"""
from html import escape
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SKETCH = ROOT / "examples/zclaw/avatar/sketch"
OUTPUT = ROOT / "build/foxport/index.html"

PAGE = """<!doctype html><meta charset="utf-8">
<title>Spring River · WebGL 1</title>
<style>body{font:16px system-ui;background:#162134;color:#fff} canvas{max-width:100%}</style>
<canvas id="sheet" width="912" height="324"></canvas>
<pre id="result">Checking shaders…</pre>
<textarea hidden id="source">SOURCE_TEXT</textarea>
<script type="module">
MODULE_TEXT
const result = document.querySelector("#result");
try {
    const grid=document.querySelector("#sheet").getContext("2d");
    const canvas=document.createElement("canvas");
    canvas.width=304;
    canvas.height=108;
    const gl=canvas.getContext("webgl",{antialias:false,alpha:false});
    const passes=new Set();
    const app=createSpring(gl,document.querySelector("#source").value,{
        seed:2,start:0,onPass(name){ passes.add(name); }
    });
    const frames=[0,167,302,603,845,1122,1189,1190,1191,1200,1225,1226,1264,1303,1320,1375,1388,1410,1480,1566,1717,1800];
    const pixels=new Uint8Array(304*108*4);
    for (const t of frames) {
        app.draw(t);
        gl.readPixels(0,0,304,108,gl.RGBA,gl.UNSIGNED_BYTE,pixels);
        if (gl.getError() || new Set(pixels).size<4) throw Error("Frame "+t);
        const index=samples.indexOf(t);
        if (index>=0) grid.drawImage(canvas,(index%3)*304,Math.floor(index/3)*108);
    }
    if (passes.size!==8) throw Error("Missing pass "+[...passes]);
    app.dispose();
    if (gl.getError()) throw Error("GL error on disposal");
    result.textContent="PASS "+frames.length+" frames · "+[...passes].join(", ");
} catch (error) {
    result.textContent="FAIL "+error;
    throw error;
}
</script>
"""


def main():
    module = (SKETCH / "spring_webgl.js").read_text(encoding="utf8")
    source = (SKETCH / "spring.c").read_text(encoding="utf8")
    OUTPUT.parent.mkdir(exist_ok=True, parents=True)
    OUTPUT.write_text(PAGE.replace("MODULE_TEXT", module).replace("SOURCE_TEXT", escape(source)),
                      encoding="utf8")
    print(OUTPUT.as_uri())


if __name__ == "__main__":
    main()
