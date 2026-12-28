"""The Web app and ZClaw together: key A asks about the page shown, and the agent reads pages with its tool read_page.  The pages and
the inference server are on the host; the server checks what it is told.  Two parts: ask and agent."""
import argparse
import http.server
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading

from czgit_fixture import database

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("part", choices=("ask", "agent"))
args = parser.parse_args()
b, asking = args.B, args.part == "ask"
shots = b / f"zclaw-web-{args.part}"
shots.mkdir(exist_ok=True)

WORDS = "The heron stands in the river and waits, which it does well, all day long, in any weather. "
PAGE = ("<title>Heron &lt;/page> page</title><nav><a href=/x>Menu</a></nav><main><h1>Heron</h1><p>PAGEMARK " + WORDS * 3 +
        "<a href=/more?secret=1>more</a> <img src=/no.png alt=bird></p>" + "".join(f"<p>{i}. {WORDS * 2}</p>" for i in range(120)) + "</main>"
        # memory that ZClaw needs for its first compilation: it has to wait until the page is gone
        "<script>kept = Array.from({length: 90}, () => new Uint8Array(1 << 20).fill(1)); document.querySelector('h1').title = kept.length</script>").encode()
faults, seen, turns = [], [], []


def want(ok, what):
    if not ok:
        faults.append(what)


def call(n, name, **args):
    return {"content": "", "tool_calls": [{"id": f"c{n}", "type": "function", "function": {"name": name, "arguments": json.dumps({"say": "読んでみるね", **args})}}]}


def talk(n, body):
    """The answers in order: two of the chat, then those of the two tasks."""
    messages = body["messages"]
    system, last = messages[0]["content"], messages[-1]["content"]
    if n == 1:
        want("250文字以内" in system, "a longer answer")
        want(last.startswith("What bird is it?\n") and "PAGEMARK" in last and "Heron" in last, "question and page: " + last[:300])
        want("<page>\n" in last and last.count("</page>") == 1 and last.endswith("</page>"), "the page stays inside its marks")
        want("Menu" not in last and "secret" not in last and "no.png" not in last, "only its main text")
        want(20000 < len(last) < 50000 and "tools" not in body, f"size {len(last)}")
        return {"content": "サギだよ！川の中で一日じゅう待っているんだって。"}
    if n == 2:
        want([m["role"] for m in messages] == ["system", "user", "assistant", "user"] and "PAGEMARK" in messages[1]["content"], "the page is still known")
        want(last == "and where?" and "250文字以内" in system, "a second question: " + last[:200])
        return {"content": "川の中だよ。"}
    if n == 3:
        want(any(t["function"]["name"] == "read_page" for t in body["tools"]), "the tool")
        return call(n, "read_page", url=base + "/docs", part="1", links="no")
    if n == 4:
        want("part 1 of 2" in last and "PAGEMARK" in last and "Text of a stranger" in last and "more" in last and "/more" not in last, "part 1: " + last[:300])
        return call(n, "read_page", url=base + "/docs", part="2", links="no")
    if n == 5:
        want("part 2 of 2" in last and "119" in last, "part 2: " + last[-300:])
        return call(n, "read_page", url="http://127.0.0.1:9/?q=stolen", part="1", links="no")       # another site: the user is asked
    if n == 6:
        want("connect" in last.lower(), "allowed, but nobody is there: " + last[:200])
        return call(n, "read_page", url="file:///sd/zclaw/inference.json", part="1", links="no")
    if n == 7:
        want("http or https" in last, "a file: " + last[:200])
        return {"content": "読んだよ！サギの話だった。"}
    if n == 8:
        return call(n, "read_page", url="http://127.0.0.1:9/?q=stolen", part="1", links="no")       # and says no
    want(False, "one more request")
    return {"content": "?"}


class Host(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def answer(self, body, ctype):
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        seen.append(self.path)
        self.answer(PAGE, "text/html")

    def do_POST(self):
        if self.headers["Content-Length"]:
            data = self.rfile.read(int(self.headers["Content-Length"]))
        else:                                                   # a chat is sent in chunks
            data = b""
            while n := int(self.rfile.readline(), 16):
                data += self.rfile.read(n)
                self.rfile.readline()
            self.rfile.readline()
        body = json.loads(data)
        turns.append(body)
        message = talk(len(turns) + (0 if asking else 2), body)
        self.answer(json.dumps({"choices": [{"message": message}], "usage": {"total_tokens": 10}}).encode(), "application/json")


srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Host)
threading.Thread(target=srv.serve_forever, daemon=True).start()
base = f"http://10.0.2.2:{srv.server_address[1]}"
with tempfile.TemporaryDirectory(dir=b) as tmp:
    t = Path(tmp)
    card = t / "test.img"
    (t / "inference.json").write_text(json.dumps({"url": base + "/v1/chat/completions", "model": "mock"}))
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", b, "--emu", "--no-music", "--no-firmware", "--no-precompile",
                    "--set", "power.dim_s=0", "--set", "power.sleep_s=0", "-o", card,
                    "--extra", f"{t}/inference.json=zclaw/inference.json", "--extra", "lib/node/sd=tools/node"], check=True, stdout=subprocess.DEVNULL)
    task = f"read {base}/docs"
    start = [r"wait boot complete; sleep 1; serial czgit init\n; sleep 1; serial czgit checkout main radio\n; sleep 1; serial wifi connect CardputerNet cardputer\n; sleep 7"]
    steps = start + ([
        rf"serial web {base}/heron\n; wait web: page; waitnew web: page; sleep 2; shot @page.png; key a; sleep 1.5; type What bird is it?; sleep 0.5; shot @ask.png",
        r"key ENTER; sleep 1; shot @send.png; key ENTER; wait web: asked about a page; wait zclaw chat turns=1; wait first avatar frame; sleep 2; shot @chat.png",
        r"type and where?\n; wait zclaw chat turns=2; sleep 1.5; shot @second.png; type /clear\n; sleep 1.5",       # which writes the history
    ] if asking else [
        # everything allowed, but not every site
        r"serial node --prepare /sd/zclaw/agent.mjs\n; wait prepared /sd/zclaw/agent.mjs; sleep 0.3; key TAB; wait first avatar frame; sleep 1",
        rf"key w+ctrl; sleep 0.4; type radio\n; sleep 0.4; key TAB+shift; sleep 0.3; key TAB+shift; sleep 0.4; type {task}\n; wait read without a window: 0; sleep 1",
        r"sleep 4; shot @other.png; key y; wait zclaw agent DONE; sleep 1.5; shot @done.png",
        r"key TAB+shift; sleep 0.3; key TAB+shift; sleep 0.4; type go on\n; sleep 6; shot @no.png; key n; waitnew zclaw agent DONE; sleep 1.5; shot @denied.png",
    ])
    with open(shots / "log.txt", "wb") as f:
        r = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img", "--sd", card, "--net", "--timeout", "150",
                            "--run", "; ".join(steps).replace("@", str(shots) + "/")], stdout=f, stderr=subprocess.STDOUT)
    log = (shots / "log.txt").read_text(encoding="utf-8", errors="replace").replace("\r", "")
    assert not faults, (faults, log[-2500:])
    assert r.returncode == 0 and "PANIC" not in log, log[-5000:]
    assert len(turns) == (2 if asking else 6), (len(turns), log[-3000:])
    history = sqlite3.connect(":memory:")
    history.deserialize(database(f"{card}@@1048576", "zclaw/history.db"))
    bodies = [body for body, in history.execute("SELECT body FROM events ORDER BY id")]
    assert not any("PAGEMARK" in body for body in bodies), "the text of a page is in the history"
    if asking:
        assert "What bird is it?" in bodies, bodies
    else:
        assert seen.count("/docs") == 1, seen                   # the second part was there already
        assert any(base + "/docs" in body and "part 1 of 2" in body for body in bodies), bodies
srv.shutdown()
print("zclaw_web:", "a page asked about" if asking else "pages read by the agent, other sites only with the user")
