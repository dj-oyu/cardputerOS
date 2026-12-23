"""examples/zclaw/gl.mjs against a webhook inside the guest: the agent's first
answer does not compile, the second draws nothing, the third is right."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
b = parser.parse_args().B
SERVER = r"""
import {createServer} from "node:http";
const good = "void draw(float t) {\n  glClear(GL_COLOR_BUFFER_BIT);\n  glBegin(GL_TRIANGLES);\n" +
    "  glVertex2f(-1, -1); glVertex2f(1, -1); glVertex2f(0, 1);\n  glEnd();\n}\n";
const answers = ["void draw(float t) {\n  glVertx();\n}\n", "void draw(float t) { }\n", "Here:\n```c\n" + good + "```\n", good];
const wants = ["Task: one triangle", "unknown function 'glVertx'", "picture is empty", "Change this sketch:"];
let calls = 0;
const server = createServer((req, res) => {
    let body = "";
    req.on("data", chunk => body += chunk.toString());
    req.on("end", () => {
        const {message} = JSON.parse(body);
        if (req.method !== "POST" || req.url !== "/webhook?agent=test" || !message.includes(wants[calls]) ||
            !message.includes("void glRotatef(float degrees")) throw Error("request " + calls);
        res.end(JSON.stringify({response: answers[calls++]}));
        console.log("answered", calls);
        if (calls === answers.length) server.close();
    });
});
server.listen(42617, "127.0.0.1", () => console.log("mock-ready"));
"""
UNIT = r"""
const ok = (v, what) => { if (!v) throw Error(what); };
const r = tglRun("void draw(float t) { printf(\"%.2f あ\\n\", t); }", {frames: 2, shot: "/sd/js.png"});
ok(r.ok && r.frames === 2 && r.output === "0.00 あ\n0.03 あ\n" && r.shot === "/sd/js.png", JSON.stringify(r));
ok(tglRun("int x", {frames: 0}).error.line === 1, "error");
ok(tglApi().includes("GL_TRIANGLES"), "api");
let threw = 0;
try { tglRun("", {get frames() { throw Error("x"); }}); } catch { threw++; }
try { tglRun(Symbol()); } catch { threw++; }
ok(threw === 2, "exceptions");
console.log("unit-ok");
"""
with tempfile.TemporaryDirectory(dir=b) as tmp:
    t = Path(tmp)
    card = t / "test.img"
    (t / "config.json").write_text('{"url":"http://127.0.0.1:42617/webhook","agent":"test"}')
    (t / "server.mjs").write_text(SERVER)
    (t / "unit.mjs").write_text(UNIT, encoding="utf-8")
    extra = [f"{t}/server.mjs=server.mjs", f"{t}/unit.mjs=unit.mjs", f"{t}/config.json=zclaw/config.json",
             "examples/zclaw/gl.mjs=zclaw/gl.mjs", "lib/node/sd=tools/node"]
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware", "-B", b, "-o", card]
                   + [a for e in extra for a in ("--extra", e)], check=True, stdout=subprocess.DEVNULL)
    r = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img", "--sd", card, "--timeout", "50",
                        "--run", "; ".join([
                            "wait boot complete; sleep 1", r"serial node /sd/unit.mjs\n; sleep 1.5",
                            r"serial node /sd/server.mjs &\n; sleep 1.5",
                            r"serial node /sd/zclaw/gl.mjs /sd/gl/tri.c one triangle\n; wait F5 run; sleep 0.5",
                            r"serial node /sd/zclaw/gl.mjs /sd/gl/tri.c make it red\n; sleep 3"])],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = r.stdout.decode(errors="replace").replace("\r", "")
    assert r.returncode == 0 and "unit-ok" in log, log[-4000:]
    assert "Created /sd/gl/tri.c: 1 triangles" in log and "Created /sd/gl/tri-2.c" in log, log[-4000:]
    source = subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::gl/tri.c"])
    assert source.startswith(b"void draw") and b"```" not in source, source
    print("zclaw_tinygl: compile error and empty picture repaired, both files saved")
