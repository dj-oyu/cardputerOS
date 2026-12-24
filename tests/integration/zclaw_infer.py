"""Settings > Home / ZClaw > Inference servers: a server of one's own and OpenAI are added, a key and a model entered, the
connection tested, and the one in use changed; the file of older versions becomes a server, and 45 of them fit.  Sora
talks over the Responses API and Gemini's sending only what is new, over Anthropic's, and over the webhook."""
import argparse
import json
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
b = parser.parse_args().B
shots = b / "infer-shots"
shots.mkdir(exist_ok=True)
for old in shots.glob("*.png"):
    old.unlink()
SERVER = r"""
import {createServer} from "node:http";
import {appendFileSync} from "node:fs";
const note = s => appendFileSync("/sd/mock.log", "mock-" + s + "\n");
const kept = new Map();
let n = 0;
createServer((req, res) => {
    const parts = [];
    req.on("data", c => parts.push(c));
    req.on("end", () => {
        const send = (code, data) => { res.statusCode = code; res.end(JSON.stringify(data)); };
        if (req.url === "/webhook?agent=a") { note("webhook"); return send(200, {response: "ウェブだよ"}); }
        if (req.url === "/v1/messages") {
            const m = JSON.parse(Buffer.concat(parts).toString());
            note(`messages ${m.messages.map(x => x.role + x.content.length).join()} ${req.headers["anthropic-version"]} ${!!m.system} ${m.max_tokens}`);
            return send(200, {id: "msg_1", stop_reason: "end_turn", content: [{type: "thinking", thinking: "", signature: "x"}, {type: "text", text: "はい！"}], usage: {input_tokens: 9, output_tokens: 1}});
        }
        if (req.url === "/v1beta/interactions") {
            const m = JSON.parse(Buffer.concat(parts).toString());
            note(`interactions ${m.input.length} ${m.previous_interaction_id} ${!!m.system_instruction} ${req.headers["x-goog-api-key"]}`);
            return send(200, {id: "v1_a", status: "completed", steps: [{type: "model_output", content: [{type: "text", text: "はい！"}]}], usage: {total_input_tokens: 9, total_output_tokens: 1}});
        }
        if (req.headers.authorization !== "Bearer sesame") { note("401"); return send(401, {error: {message: "bad key"}}); }
        if (req.url === "/v1/models") return send(200, {data: ["small-1", "large-2", "vision-3"].map(id => ({id}))});
        const body = JSON.parse(Buffer.concat(parts).toString()), last = body.previous_response_id;
        if (body.model !== "large-2") return send(404, {error: {message: "no such model"}});
        if (req.url === "/v1/chat/completions") return send(200, {choices: [{message: {content: "はい"}}], usage: {total_tokens: 3}});
        if (last && !kept.has(last)) return send(404, {error: {message: "gone"}});
        const id = "resp_" + ++n;
        kept.set(id, (kept.get(last) || 0) + body.input.length);
        note(`response new=${body.input.length} all=${kept.get(id)}`);
        send(200, {id, status: "completed", store: true, output: [{type: "message", content: [{type: "output_text", text: "はい！"}]}], usage: {input_tokens: 9, output_tokens: 1, total_tokens: 10}});
    });
}).listen(42617, "127.0.0.1");
"""
PAGE = "serial app settings\\n; sleep 1; key h; key ENTER; sleep 0.8; key UP; key ENTER; sleep 1; "


def press(*names):
    return "".join(f"key {n}; sleep 0.15; " for n in names)


def typed(text):
    return "".join(f"key {c}; " for c in text)


def prepare(*files):
    return "".join(f"serial node --prepare {f}\\n; wait prepared {f}; " for f in files)


START = prepare("/sd/server.mjs") + "serial node /sd/server.mjs &\\n; sleep 1.5; "
ASK = "key {}; key {}; key ENTER; sleep 5; "
with tempfile.TemporaryDirectory(dir=b) as tmp:
    t = Path(tmp)
    card = t / "test.img"
    (t / "server.mjs").write_text(SERVER, encoding="utf-8")
    (t / "inference.json").write_text(json.dumps({"url": "http://127.0.0.1:42617/v1/responses", "model": "large-2",
                                                  "key": "sesame", "privateTest": True}))
    (t / "messages.json").write_text(json.dumps({"name": "M", "url": "http://127.0.0.1:42617/v1/messages", "model": "m"}))
    (t / "gemini.json").write_text(json.dumps({"name": "G", "url": "http://127.0.0.1:42617/v1beta/interactions", "model": "g", "key": "k", "privateTest": True}))
    for name in "messages", "gemini":
        (t / f"use-{name}.json").write_text(json.dumps({"server": name}))
    (t / "config.json").write_text('{"url":"http://127.0.0.1:42617/webhook","agent":"a"}')
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", b, "--emu", "--no-music", "--no-firmware",
                    "--set", "power.dim_s=0", "--set", "power.sleep_s=0", "--extra", f"{t}/server.mjs=server.mjs",
                    "--extra", f"{t}/inference.json=ready.json", "--extra", f"{t}/config.json=hook.json",
                    *(a for n in ("messages", "gemini", "use-messages", "use-gemini") for a in ("--extra", f"{t}/{n}.json={n}.json")),
                    "--extra", "lib/node/sd=tools/node", "-o", card],
                   check=True, stdout=subprocess.DEVNULL)

    def run(name, *steps):  # its own card
        shutil.copyfile(card, t / f"{name}.img")
        r = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img", "--sd", t / f"{name}.img", "--timeout", "110",
                            "--run", ("wait boot complete; sleep 1; " + "".join(steps)).replace("@", str(shots) + "/")],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = r.stdout.decode(errors="replace").replace("\r", "")
        (shots / f"{name}.txt").write_text(log, encoding="utf-8")
        assert r.returncode == 0 and "PANIC" not in log, log[-3000:]
        return log

    with ThreadPoolExecutor() as pool:
        page = pool.submit(
            run, "settings", START, prepare("/sd/zclaw/connect.mjs"), PAGE, "shot @empty.png; key ENTER; sleep 0.5; shot @add.png; ",
            press("DOWN", "DOWN", "DOWN", "DOWN", "ENTER"), "sleep 0.4; ", typed("127.0.0.1:42617"), "shot @typing.png; key ENTER; sleep 0.5; shot @name.png; ",
            "key ENTER; sleep 0.5; key ENTER; sleep 5; shot @refused.png; key ENTER; sleep 0.5; key ESC; sleep 0.7; shot @new.png; ",
            press("DOWN", "DOWN", "DOWN", "DOWN", "DOWN", "ENTER"), "sleep 0.4; ", typed("sesame"), "shot @key.png; key ENTER; sleep 0.7; shot @plain.png; ",
            "key y; sleep 1; key UP; key ENTER; sleep 5; shot @models.png; key DOWN; key ENTER; sleep 1; ",
            "key UP; key ENTER; sleep 0.7; shot @keep.png; key y; sleep 1; ", press("UP", "UP", "UP", "ENTER"), "sleep 2.5; shot @used.png; ",
            press("UP", "UP", "ENTER"), "sleep 6; shot @tested.png; key ENTER; sleep 0.7; shot @page.png; ",
            "serial cat /sd/zclaw/inference.json\\n; sleep 0.5; serial cat /sd/zclaw/servers/127-0-0-1-42617.json\\n; sleep 0.5; ",
            "serial cat /sd/mock.log\\n; sleep 1")
        switch = pool.submit(
            run, "switch", prepare("/sd/zclaw/connect.mjs"), "serial cp /sd/ready.json /sd/zclaw/inference.json\\n; sleep 0.5; ", PAGE,
            press("DOWN", "ENTER"), "sleep 0.4; key ENTER; sleep 0.4; ", typed("abc"),
            "key ENTER; sleep 0.6; shot @openai-keep.png; key y; sleep 6; shot @offline.png; key ENTER; sleep 0.5; ", typed("gpt"),
            "key ENTER; sleep 3; shot @openai.png; key ESC; sleep 0.7; shot @list.png; serial cat /sd/zclaw/inference.json\\n; sleep 0.5; ",
            press("UP", "UP", "ENTER"), "sleep 0.5; key ENTER; sleep 2.5; key ESC; sleep 0.5; key ESC; sleep 0.7; shot @home.png; ",
            "serial cat /sd/zclaw/inference.json\\n; sleep 0.5; serial cat /sd/zclaw/servers/openai.json\\n; sleep 1")
        many = pool.submit(
            run, "many", "serial mkdir /sd/zclaw/servers\\n; ",
            "".join(f"serial cp /sd/messages.json /sd/zclaw/servers/m{i:02}.json\\n; sleep 0.1; " for i in range(45)),
            "serial cp /sd/ready.json /sd/zclaw/inference.json\\n; sleep 0.5; ", PAGE, "sleep 1; shot @many.png; key UP; key UP; sleep 0.3; shot @many-next.png; ",
            "key ENTER; sleep 1.5; shot @many-page.png; ", press("DOWN", "ENTER"), "sleep 0.7; key UP; key ENTER; sleep 0.5; shot @many-delete.png; key y; sleep 1.5; ",
            "serial ls /sd/zclaw/servers\\n; sleep 1; serial cat /sd/zclaw/inference.json\\n; sleep 1")
        chat = pool.submit(
            run, "chat", START, prepare("/sd/zclaw/chat.mjs", "/sd/zclaw/Sora.js"), "serial app zclaw\\n; wait UI mounted; sleep 2; shot @open.png; ",
            ASK.format("a", "a"), "shot @guide.png; ",
            "serial cp /sd/ready.json /sd/zclaw/inference.json\\n; sleep 1; ",
            ASK.format("b", "b"), ASK.format("c", "c"), "shot @talk.png; ",
            "serial rm /sd/zclaw/inference.json\\n; sleep 0.5; serial cp /sd/hook.json /sd/zclaw/config.json\\n; sleep 1; ",
            ASK.format("d", "d"), "shot @hook.png; serial mkdir /sd/zclaw/servers\\n; sleep 0.3; ",
            *(f"serial cp /sd/{n}.json /sd/zclaw/servers/{n}.json\\n; sleep 0.3; serial cp /sd/use-{n}.json /sd/zclaw/inference.json\\n; sleep 0.5; "
              + ASK.format("e", "e") + ASK.format("g", "g") + f"shot @{n}.png; " for n in ("messages", "gemini")),
            "serial cat /sd/mock.log\\n; sleep 1")
        page, switch, chat, many = page.result(), switch.result(), chat.result(), many.result()
    assert '{"server":"127-0-0-1-42617"}' in page
    assert switch.index('{"server":"openai"}') < switch.index('{"server":"127-0-0-1-42617"}')
    assert '{"name":"127.0.0.1:42617","url":"http://127.0.0.1:42617/v1/responses","model":"large-2","key":"sesame","privateTest":true}' in page
    assert '{"name":"OpenAI","url":"https://api.openai.com/v1/responses","model":"gpt","key":"abc","images":true}' in switch
    assert "mock-401\nmock-response new=1 all=1\nmock-response new=1 all=2" in page
    assert page.count("sesame") == 1, "the key is only in the file"
    # The system message and the first question, then the second question alone.
    assert "mock-response new=2 all=2\nmock-response new=1 all=3\nmock-webhook" in chat, chat[-3000:]
    # The chat goes on when the server changes (the webhook is not part of it): all of it once, then what is new.
    def turns(n):
        return "user1,assistant1," * n + "user1"
    assert (f"mock-messages {turns(2)} 2026-10-21 true 16000\nmock-messages {turns(3)} 2026-10-21 true 16000\n"
            "mock-interactions 9 undefined true k\nmock-interactions 1 v1_a true k") in chat, chat[-3000:]
    assert '{"server":"127-0-0-1-42617"}' in many and many.count("127-0-0-1-42617.json") == 1
    left = [i for i in range(45) if f"m{i:02}.json" in many.split("ls /sd/zclaw/servers")[-1]]
    assert len(left) == 44, left
    print("zclaw_infer: servers added, tested, switched, migrated and deleted; the chat over three APIs and the webhook")
