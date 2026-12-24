"""userapps/tour sends a canned request to Sora on a fresh card: the worktree is made, ZClaw opens while the
agent is still being compiled (one compiler for both), she draws, and Enter plays the sketch."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
b = parser.parse_args().B
shots = b / "tour-shots"
shots.mkdir(exist_ok=True)
SERVER = r"""
import {createServer} from "node:http";
const source = "int s;\nvoid setup(void)\n{\n    s = tglFragmentShader(R\"(\nvoid mainImage(out vec4 c, in vec2 at)\n{\n    c = vec4(at / iResolution.xy, 0.5, 1.0);\n}\n)\");\n}\nvoid draw(float t) { tglShader(s, 0, 0); }\n";
let at = 0;
createServer((req, res) => {
    const parts = [];
    req.on("data", c => parts.push(c));
    req.on("end", () => {
        const {messages, tools} = JSON.parse(Buffer.concat(parts).toString());
        if (JSON.stringify(messages).includes("鼓動するハート")) console.log("mock-asked");
        const edit = {name: "edit_file", arguments: JSON.stringify({say: "描いてみるね！", find: "", path: "heart.c", replace: source})};
        const message = tools && at++ === 0 ? {content: "", tool_calls: [{id: "c1", type: "function", function: edit}]} : {content: "できたよ！"};
        res.end(JSON.stringify({choices: [{message}], usage: {total_tokens: 10}}));
    });
}).listen(42617, "127.0.0.1", () => console.log("mock-up"));
"""
with tempfile.TemporaryDirectory(dir=b) as tmp:
    t = Path(tmp)
    card = t / "test.img"
    (t / "server.mjs").write_text(SERVER, encoding="utf-8")
    (t / "inference.json").write_text('{"url":"http://127.0.0.1:42617/v1/chat/completions","model":"mock"}')
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", b, "--emu", "--no-music", "--no-firmware",
                    "--set", "power.dim_s=0", "--set", "power.sleep_s=0", "--extra", f"{t}/server.mjs=server.mjs",
                    "--extra", f"{t}/inference.json=zclaw/inference.json", "--extra", "lib/node/sd=tools/node", "-o", card],
                   check=True, stdout=subprocess.DEVNULL)
    r = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img", "--sd", card, "--timeout", "110", "--run", "; ".join([
        r"wait boot complete; sleep 1; serial node /sd/server.mjs &\n; sleep 15; serial app tour\n; sleep 1.2; shot @list.png",
        r"key DOWN; key DOWN; key DOWN; key ENTER; sleep 0.5; shot @menu.png; key ENTER; wait zclaw agent DONE; wait UI mounted; sleep 3; shot @reply.png",
        r"key ENTER; wait tgl: running /wt/tour/heart.c; sleep 1.5; shot @play.png; key ESC; sleep 1; key HOME; sleep 1; shot @home.png",
    ]).replace("@", str(shots) + "/")], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = r.stdout.decode(errors="replace").replace("\r", "")
    (shots / "log.txt").write_text(log, encoding="utf-8")
    assert r.returncode == 0 and "result=完了" in log and "PANIC" not in log and "busy" not in log, log[-4000:]
    print("zclaw_tour: a canned request on a fresh card, drawn and played")
