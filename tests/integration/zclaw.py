"""Offline ZClaw webhook, Oxide, zcode, czgitfs and launcher on a private SD."""
import argparse
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from czgit_fixture import database
from czlib import read_png

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
b = parser.parse_args().B
shots = b / "claw-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=b) as tmp:
    t = Path(tmp)
    card = t / "test.img"
    (t / "config.json").write_text('{"url":"http://127.0.0.1:42617/webhook","agent":"test"}')
    (t / "server.mjs").write_text("""
import {createServer} from "node:http";
import {readFileSync} from "node:fs";
let calls = 0;
const server = createServer((req,res) => {
    let body = "";
    req.on("data", chunk => body += chunk.toString());
    req.on("end", () => {
        const msg = JSON.parse(body).message;
        if (req.method !== "POST" || req.url !== "/webhook?agent=test" ||
            !msg.includes("count laps")) throw Error("request");
        const spec = JSON.parse(readFileSync("/sd/zclaw/demo.json","utf8"));
        spec.view = ["Column",{gap:8,padding:8},
            ["Text",{size:10},"LAP COUNTER"],["Text",{},"$value"],
            ["Row",{gap:6},...spec.buttons.map((_,action)=>["Button",{action}])],
            ["Row",{},["Svg",{width:100,height:10},["Circle",{cx:6,cy:5,r:4,fill:"#5be8c1"}]],
                ["Canvas",{width:100,height:10,commands:[["fillStyle","#5be8c1"],["fillRect",0,0,90,6]]}]]];
        if (++calls === 1) spec.buttons[0].code = "globalThis.bad()";
        else if (calls === 2) spec.buttons[0].expect = 42;
        else {
            if (!msg.includes("produced 1")) throw Error("feedback");
            console.log("repair-ok");
        }
        res.end(JSON.stringify({response:JSON.stringify(spec)}));
        if (calls === 3) server.close();
    });
});
server.listen(42617,"127.0.0.1",()=>console.log("mock-ready"));
""")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", b, "-o", card, "--extra", "lib/node/sd=tools/node",
                    "--extra", "examples/zclaw/make.mjs=zclaw/make.mjs",
                    "--extra", "examples/zclaw/inference.mjs=zclaw/inference.mjs",
                    "--extra", "examples/zclaw/demo.json=zclaw/demo.json",
                    "--extra", f"{t}/server.mjs=server.mjs",
                    "--extra", f"{t}/config.json=zclaw/config.json"], check=True)

    def run(steps):
        result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                                 "--sd", card, "--timeout", "150", "--run",
                                 ("wait boot complete; sleep 1; " + "; ".join(steps)).replace("@", str(shots)+"/")],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = result.stdout.decode(errors="replace").replace("\r", "")
        print(log[log.find("boot complete"):])
        result.check_returncode()
        return log

    log = run([
        r"serial czgit init\n; sleep 1; serial czgit checkout main radio\n; sleep 1",
        r"serial node /sd/server.mjs &\n; wait mock-ready; sleep 0.5",
        r"serial zclaw radio Lap count laps\n; wait Created /wt/radio/Lap.js; sleep 1",
        r"serial node /sd/zclaw/make.mjs radio Lap --demo\n; wait Choose a new name; sleep 0.5",
        r"serial cd /wt/radio\n; sleep 0.5; serial czgit status --porcelain=v2\n; sleep 1",
        "shot @source.png",
        "key k+ctrl; sleep 0.5; shot @git.png; key ESC; sleep 0.4; key F5; wait UI mounted; sleep 1; shot @preview.png",
        "key ENTER; sleep 0.5; shot @lap.png; key i; sleep 0.5; key ENTER; sleep 2; key HOME; sleep 1",
        r"serial czgit fsck\n; sleep 1",
    ])
    assert "Created /wt/radio/Lap.js" in log and "Choose a new name" in log
    assert "UI mounted" in log and "App installed" in log and "fsck: OK" in log
    log = run(["key END; sleep 0.5; shot @tile.png; key ENTER; sleep 1; key ENTER; sleep 0.5",
               "key ENTER; sleep 0.5; shot @two.png; key RIGHT; key ENTER; sleep 0.5; shot @one.png",
               "key HOME; sleep 1"])
    assert "UI mounted" in log

    # Compare only the value, excluding focus and the preview's frame.
    def digit(name, x, y):
        _, _, rows = read_png(shots / (name + ".png"))
        return [row[x*3:(x+20)*3] for row in rows[y:y+20]]

    one = digit("lap", 76, 142)
    assert digit("preview", 76, 142) != one
    assert digit("one", 32, 78) == one
    assert digit("two", 32, 78) != one
    db = sqlite3.connect(":memory:")
    db.deserialize(database(f"{card}@@1048576"))
    work = dict(db.execute("SELECT path,data FROM working JOIN blobs USING(hash) WHERE tree='radio'"))
    assert list(work) == ["Lap.js"] and b"oxideStep(code, value)" in work["Lap.js"]
    assert b"globalThis.bad" not in work["Lap.js"]
    assert b"h(Svg" in work["Lap.js"] and b"h(Canvas" in work["Lap.js"]
    assert db.execute("SELECT count(*) FROM staged").fetchone() == (0,)
    print("ZClaw worktree and installed app passed")
