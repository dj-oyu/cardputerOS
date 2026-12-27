"""Sora reads her replies aloud (setting zclaw.voice): random voice models, a mock webhook.  A reply is said to its end; Esc
stops the voice, then gives up a request that is still waiting, and only then leaves the chat; a new message silences the
last reply; the memory comes back."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
b = parser.parse_args().B
shots = b / "voice-shots"
shots.mkdir(exist_ok=True)
SERVER = r"""
import {createServer} from "node:http";
const replies = {a: "声だよ。", b: "声だよ。".repeat(30), c: "遅い返事だよ。"};
createServer((req, res) => {
    let body = "";
    req.on("data", c => body += c.toString());
    req.on("end", () => {
        const m = JSON.parse(body).message;
        console.log("mock-" + m);
        setTimeout(() => res.end(JSON.stringify({response: replies[m]})), m === "c" ? 25000 : 300);
    });
}).listen(42617, "127.0.0.1", () => console.log("mock-ready"));
"""
with tempfile.TemporaryDirectory(dir=b) as tmp:
    t = Path(tmp)
    subprocess.run([sys.executable, "-I", "tests/host/chimera/fake_yomi.py", t / "yomi.gguf"], check=True)
    subprocess.run([sys.executable, "-I", "tests/host/nn/fake_tts.py", t / "tts.gguf"], check=True)
    (t / "server.mjs").write_text(SERVER, encoding="utf-8")
    (t / "config.json").write_text('{"url":"http://127.0.0.1:42617/webhook","agent":"a"}')
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", b, "--emu", "--no-music", "--no-firmware",
                    "--set", "power.dim_s=0", "--set", "power.sleep_s=0", "--set", "zclaw.voice=two",
                    "--extra", f"{t}/server.mjs=server.mjs", "--extra", f"{t}/config.json=zclaw/config.json",
                    "--extra", f"{t}/yomi.gguf=system/models/chibi-yomi-int4.gguf",
                    "--extra", f"{t}/tts.gguf=system/models/chibi-tts-int4.gguf", "-o", t / "card.img"],
                   check=True, stdout=subprocess.DEVNULL)
    ask = "key {0}; key ENTER; waitnew mock-{0}; "
    script = (
        "wait boot complete; sleep 1; serial node --prepare /sd/zclaw/chat.mjs\\n; wait prepared /sd/zclaw/chat.mjs; "
        "serial node /sd/server.mjs &\\n; wait mock-ready; serial free\\n; sleep 0.5; serial app zclaw\\n; wait UI mounted; sleep 1; "
        + ask.format("a") + "waitnew said:; sleep 0.5; "                              # to the end
        + ask.format("b") + "sleep 3; shot @speaking.png; key ESC; waitnew stopped:; shot @silent.png; "       # Esc: silence
        + ask.format("c") + "sleep 1; shot @thinking.png; key ESC; sleep 1.5; shot @cancelled.png; "       # Esc: give up
        + ask.format("b") + "sleep 3; " + ask.format("a") + "sleep 4; "             # the next message takes over
        + ask.format("b") + "sleep 3; key TAB; sleep 0.5; shot @home.png; key ESC; sleep 1; "               # Esc on Home
        + "key TAB; waitnew UI mounted; sleep 1; key ESC; sleep 1; serial app list\\n; sleep 0.5; "            # Esc leaves
        + "serial free\\n; sleep 0.5; serial app settings\\n; sleep 1; key h; key ENTER; sleep 0.8; "
        + "key DOWN; key DOWN; key DOWN; key DOWN; key DOWN; key DOWN; sleep 0.4; shot @settings.png; key RIGHT; sleep 0.5; shot @mio.png; waitnew said:; sleep 0.3")
    r = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img", "--sd", t / "card.img",
                        "--timeout", "110", "--run", script.replace("@", str(shots) + "/")],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
log = r.stdout.decode(errors="replace").replace("\r", "")
(shots / "log.txt").write_text(log, encoding="utf-8")
assert r.returncode == 0 and "PANIC" not in log, log[-3000:]
ends = re.findall(r"(said|stopped): (\d+) sentences", log)
assert [e for e, _ in ends] == ["said", "stopped", "stopped", "said", "stopped", "said"], (ends, log[-3000:])
assert ends[0][1] == "1", ends
assert re.findall(r"mock-([abc])\b", log) == list("abcbab"), log[-3000:]
used = [int(v) for v in re.findall(r"heap: +\d+ +(\d+)", log)]
assert len(used) == 2 and used[1] < used[0] + 1024, f"memory kept: {used} KiB"
print("zclaw_voice: replies said, silenced, taken over and a request given up", ends)
