"""The on-device ZClaw agent writes a TinyGL sketch: a compile error, an empty
picture, a shader, then the right one, against an inference server inside the
guest. Every edit of a sketch is run at once.

The mock checks what the agent hears: error lines, the text picture and, with
"images", the PNG itself. QEMU has no V3D, so the picture is a wireframe."""
import argparse
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
import tempfile

from czgit_fixture import database

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--no-images", action="store_true", help="a model that takes text only")
args = parser.parse_args()
b = args.B
shots = b / ("sketch-text-shots" if args.no_images else "sketch-shots")
shots.mkdir(exist_ok=True)
SERVER = r"""
import {createServer} from "node:http";
import {writeFileSync} from "node:fs";
const images = IMAGES;
const bad = "void draw(float t)\n{\n    glClear(GL_COLOR_BUFFER_BIT);\n    glVertx3f(0, 0, 0);\n}\n";
const good = "    glBegin(GL_TRIANGLES);\n    glColor3f(1, 0.2, 0.2);\n" +
    "    glVertex2f(-0.9, -0.9); glVertex2f(0.9, -0.9); glVertex2f(0, 0.9);\n    glEnd();\n";
const shader = "    tglShader(tglFragmentShader(R\"(\nvoid main() { gl_FragColor = vec4(y); })\"), 0, 0);\n}\n";
const edit = (find, replace) => ["edit_file", {find, path: "ring.c", replace}];
const say = (ok, what) => { if (!ok) { writeFileSync("/tmp/loop", "MOCK FAULT " + what); throw Error(what); } };
// [tool, arguments, check of the result]
const steps = [
    ["gl_api", {words: ""}, r => r.includes("void glRotatef(float") && r.includes("int tglFragmentShader(")],
    ["gl_api", {words: "vertex3f"}, r => r.includes("glVertex3f") && !r.includes("glRotatef")],
    [...edit("", bad), r => r.startsWith("saved ring.c\nFAIL line 4, column 5: unknown function 'glVertx3f' Did you mean glVertex3f") && r.includes("line 4 of the file: glVertx3f(0, 0, 0);")],
    [...edit("    glClear(GL_COLOR_BUFFER_BIT);\n    glVertx3f(1, 0, 0);\n", ""), r => /find is not in the file.*The file has:/s.test(r) && r.includes("glClear")],
    null,                                           // an early report must not be accepted
    [...edit("    glVertx3f(0, 0, 0);\n", ""), r => r.startsWith("saved ring.c\nFAIL it runs, but the picture is one colour")],
    [...edit("}\n", shader), r => r.includes("FAIL line 5, column 35: shader: y is not declared\nline 5 of the file: void main()")],
    [...edit(shader, good + "}\n"), r => r.startsWith("saved ring.c\nPASS")],
    ["run_sketch", {path: "ring.c"}, r => r.startsWith("PASS\n30 frames, 1 triangles") && /^165 [.RrWw]{40} TOP edge\n155 /.test(r.split("dark:\n")[1]) && /[RrWw]/.test(r.split("dark:\n")[1])],
    ["run_sketch", {path: "../ring.c"}, r => r.includes("Use a JS, JSX, TS, TSX or C file")],
    ["list_files", {}, r => r === '["ring.c"]'],
    ["git", {command: "add ring.c"}, r => !/Error/.test(r)],
    ["show_diff", {}, r => r.includes("ring.c")],
    ["run_sketch", {path: "ring.c"}, r => r.startsWith("PASS")],        // a second time without a change: that is enough
];
let at = 0;
const server = createServer((req, res) => {
    const parts = [];
    req.on("data", c => parts.push(c));
    req.on("end", () => {
        const {messages, tools} = JSON.parse(Buffer.concat(parts).toString());
        if (at === steps.length) say(!tools && messages.at(-1).content.startsWith("作業はここまで"), "the last answer is without tools");
        else say(tools.every(t => t.function.parameters.required[0] === "say"), "say");
        if (tools) say(["gl_api", "run_sketch"].every(n => tools.some(t => t.function.name === n)), "tools");
        const pictures = messages.filter(m => Array.isArray(m.content));
        const last = messages.filter(m => m.role === "tool").at(-1)?.content;
        const before = steps[at - 1];
        if (before) say(before[2](last), "step " + at + ": " + last);
        else if (at) say(messages.at(-1).content.startsWith("ring.c の FAIL を直す、最後の返答"), "early report");
        // The empty picture is shown too, and only the newest one is kept.
        say(pictures.length === (images && at > 5 ? 1 : 0), "pictures " + pictures.length + " at " + at);
        if (images && (at === 6 || at === 9)) {
            const url = pictures[0].content[1].image_url.url, png = Buffer.from(url.split(",")[1], "base64");
            say(url.startsWith("data:image/png;base64,") && png.length === 164283, "png " + png.length);
            writeFileSync("/sd/seen" + at + ".png", png);
        }
        const step = steps[at++];
        const message = step ? {content: "", tool_calls: [{id: "c" + at, type: "function",
            function: {name: step[0], arguments: JSON.stringify(at === 4 ? {say: "三角形を試し描きするね！うまく出るかな、どきどき", ...step[1]} : step[1])}}]} :
            {content: at > steps.length ? "できたよ！赤い三角形を画面いっぱいに描いたんだ。綴りの間違いを直して、空っぽだった絵にも形を足したよ。F5で見てみてね！" : "できました。"};
        // The narrated run_sketch is over: hold the next answer while its line is on screen.
        setTimeout(() => res.end(JSON.stringify({choices: [{message}], usage: {total_tokens: 10}})), at === 5 ? 12000 : 0);
        if (at > steps.length) { writeFileSync("/tmp/loop", "sketch-loop-ok"); server.close(); }
    });
});
server.listen(42617, "127.0.0.1");
"""
with tempfile.TemporaryDirectory(dir=b) as tmp:
    t = Path(tmp)
    card = t / "test.img"
    images = "false" if args.no_images else "true"
    (t / "server.mjs").write_text(SERVER.replace("IMAGES", images), encoding="utf-8")
    (t / "inference.json").write_text('{"url":"http://127.0.0.1:42617/v1/chat/completions","model":"mock"'
                                      + ("" if args.no_images else ',"images":true') + "}")
    # node -e is no agent: the bindings are there for every script.
    (t / "unit.mjs").write_text(r"""
const ok = (v, what) => { if (!v) throw Error(what); };
const r = tglRun("void draw(float t) { printf(\"%.2f あ\\n\", t); }", {frames: 2, shot: "/sd/js.png"});
ok(r.ok && r.frames === 2 && r.output === "0.00 あ\n0.03 あ\n" && r.shot === "/sd/js.png", JSON.stringify(r));
ok(tglRun("int x", {frames: 0}).error.line === 1, "error");
ok(tglRun("void draw(float t) { }", {frames: NaN}).ok, "NaN frames");
ok(tglApi().includes("GL_TRIANGLES"), "api");
let threw = 0;
try { tglRun("", {get frames() { throw Error("x"); }}); } catch { threw++; }
try { tglRun(Symbol()); } catch { threw++; }
ok(threw === 2, "exceptions");
const day = new Date(Date.UTC(2026, 11, 24, 15, 30));      // the card is set to JST
ok(day.getTimezoneOffset() === -540 && day.getHours() === 0 && day.getDate() === 25 && day.toISOString().startsWith("2026-12-24T15:30"), "time zone " + day);
console.log("unit-ok");
""", encoding="utf-8")
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", b, "--emu", "--no-music", "--no-firmware",
                    "--set", "power.dim_s=0", "--set", "power.sleep_s=0", "-o", card] + [a for e in (f"{t}/server.mjs=server.mjs", f"{t}/unit.mjs=unit.mjs",
                                               f"{t}/inference.json=zclaw/inference.json",
                                               "lib/node/sd=tools/node") for a in ("--extra", e)],
                   check=True, stdout=subprocess.DEVNULL)
    r = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img", "--sd", card, "--timeout", "110",
                        "--run", "; ".join([
                            r"wait boot complete; sleep 1; serial node /sd/unit.mjs\n; wait unit-ok; sleep 0.5",
                            r"serial czgit init\n; sleep 1; serial czgit checkout main radio\n; sleep 1",
                            # Compile first: tsgo takes about 10 s a file here. A background job prints nothing.
                            r"serial node --prepare /sd/server.mjs\n; wait prepared /sd/server.mjs; sleep 0.3",
                            r"serial node --prepare /sd/zclaw/agent.mjs\n; wait prepared /sd/zclaw/agent.mjs; sleep 0.3",
                            r"serial node /sd/server.mjs &\n; sleep 1.5; key TAB; wait UI mounted; sleep 1",
                            r"key w+ctrl; sleep 0.4; type radio\n; sleep 0.4; key TAB+shift; sleep 0.3; key TAB+shift; sleep 0.4",
                            r"type red triangle\n; sleep 4.5; shot @live.png; sleep 2.6; shot @live2.png; key ESC; sleep 1.5; shot @home.png; key TAB",
                            r"wait zclaw agent DONE; sleep 1; shot @reply.png; key F5; wait running /wt/radio/ring.c; sleep 1; shot @play.png; key ESC; sleep 1; shot @played.png; key ENTER; waitnew running /wt/radio/ring.c; sleep 0.5; key ESC; sleep 1; serial cat /tmp/loop\n; sleep 0.5",
                            "key o+ctrl; sleep 1.5; shot @editor.png; key F5; sleep 1.5; shot @preview.png",
                            r"key ESC; sleep 0.5; key ESC; sleep 1; key ESC; sleep 1.2; shot @top.png; serial lcd\n; sleep 3; shot @scroll.png; serial lcd\n; sleep 0.3",
                            r"key PAGEUP; sleep 0.3; key PAGEUP; sleep 0.3; shot @manual.png; serial czgit fsck\n; sleep 1",
                        ]).replace("@", str(shots) + "/")], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = r.stdout.decode(errors="replace").replace("\r", "")
    (shots / "log.txt").write_text(log, encoding="utf-8")
    assert r.returncode == 0 and "sketch-loop-ok" in log and "result=完了" in log and "fsck: OK" in log, log[-5000:]
    assert "MOCK FAULT" not in log and "PANIC" not in log, log[-5000:]
    # A long reply scrolls on Home and sends the text only: a whole panel per frame would be 450,000 pixels.
    before, after = [int(n) for n in re.findall(r"rects \d+  pixels (\d+)", log)]
    assert 15000 < after - before < 120000, after - before
    print("Home scroll:", after - before, "pixels in 3 s")
    db = sqlite3.connect(":memory:")
    db.deserialize(database(f"{card}@@1048576"))
    where = "FROM {} JOIN blobs USING(hash) WHERE tree='radio' AND path='ring.c'"
    source, = db.execute("SELECT data " + where.format("working")).fetchone()
    assert b"glColor3f(1, 0.2, 0.2)" in source and b"glVertx3f" not in source, source
    history = sqlite3.connect(":memory:")
    history.deserialize(database(f"{card}@@1048576", "zclaw/history.db"))
    said = history.execute("SELECT body FROM events WHERE kind=1 AND label='ソラ' ORDER BY id").fetchall()
    assert ("三角形を試し描きするね！うまく出るかな、どきどき",) in said, said
    assert not history.execute("SELECT 1 FROM events WHERE kind IN (2,4,5) AND body LIKE '%試し描き%'").fetchall()
    names = ["sketch.png"] if args.no_images else ["sketch.png", "seen9.png"]
    for name in names:
        inside = "::zclaw/" + name if name == "sketch.png" else "::" + name
        (shots / name).write_bytes(subprocess.check_output(["mtype", "-i", f"{card}@@1048576", inside]))
    if not args.no_images:
        assert (shots / "seen9.png").read_bytes() == (shots / "sketch.png").read_bytes()
    print("zclaw_sketch: compile error and empty picture repaired by the agent,", "text only" if args.no_images else "PNG seen")
