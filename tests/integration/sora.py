"""ZClaw launcher, SKK, delayed local webhook and editor round trip on a private card."""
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
parser.add_argument("--dictionary", type=Path)
args = parser.parse_args()
b = args.B
shots = b / "sora-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=b) as tmp:
    t = Path(tmp)
    card = t / "private.img"
    dictionary = args.dictionary
    if not dictionary:
        (t / "dic").write_bytes(";; okuri-nasi entries.\nにほんご /日本語/\n".encode("euc_jp"))
        dictionary = t / "test.skk"
        subprocess.run([sys.executable, "apps/zcode/skk_pack.py", t / "dic", dictionary], check=True)
    (t / "config.json").write_text('{"url":"http://127.0.0.1:42617/webhook","agent":"test"}')
    (t / "server.mjs").write_text("""
import {createServer} from "node:http";
import {writeFileSync} from "node:fs";
const server=createServer((req,res)=>{
    let body="";
    req.on("data",chunk=>body+=chunk.toString());
    req.on("end",()=>{
        const message=JSON.parse(body).message;
        if(message==="czgitで選択中のファイルの状態は「未ステージ・未追跡」。next"){
            writeFileSync("/tmp/gitstate","sora-git-ok");
            res.end(JSON.stringify({response:"Ctrl+Kで確認してね。",expression:{key:"wink",seconds:4}}));
            server.close();
            return;
        }
        if(message==="日本語")writeFileSync("/tmp/verified","sora-skk-ok");
        setTimeout(()=>{
            res.end(JSON.stringify({response:"日本語で話そう！",expression:{key:"happy",seconds:6}}));
        },1600);
    });
});
server.listen(42617,"127.0.0.1",()=>console.log("mock-ready"));
""", encoding="utf-8")
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", b, "--emu", "--no-music",
                    "--no-firmware", "--dictionary", dictionary, "-o", card,
                    "--extra", f"{t}/server.mjs=server.mjs",
                    "--extra", f"{t}/config.json=zclaw/config.json"], check=True)
    script = [
        r"wait boot complete; sleep 1; serial czgit init\n; sleep 1; serial czgit checkout main radio\n",
        r"sleep 1; serial node /sd/server.mjs &\n; sleep 1; key DOWN; key DOWN; sleep 0.4; shot @home.png",
        "key TAB; sleep 1.5; key SPACE+ctrl; type Nihongo; sleep 0.3; shot @reading.png",
        "key SPACE; sleep 0.5; shot @candidate.png; key ENTER; sleep 0.3; shot @confirmed.png",
        r"key ENTER; sleep 0.2; key TAB; sleep 0.5; shot @busy.png; sleep 2; shot @new.png; serial cat /tmp/verified\n",
        "key TAB; sleep 1.4; shot @read.png; type /make radio lap --demo; sleep 0.3; key ENTER",
        r"sleep 1.6; shot @generated.png; type /git next\n; sleep 1.8; shot @git.png; serial cat /tmp/gitstate\n; sleep 0.3; key TAB; sleep 0.6; key k+ctrl; sleep 0.5; shot @review.png",
        "key ESC; sleep 0.4; key o+ctrl; sleep 1; shot @edit.png; key l+ctrl; sleep 1.4; shot @linked.png",
        r"type /new timer --demo\n; sleep 1.6; shot @timer.png; key k+ctrl; sleep 0.4; shot @direct.png",
        r"key ESC; sleep 0.4; key o+ctrl; sleep 0.8; shot @timer-edit.png; serial czgit fsck\n; sleep 1",
        r"serial app settings\n; sleep 0.7; key h; sleep 0.3; shot @menu.png; key ENTER; sleep 0.5; shot @settings.png",
        "key DOWN; key DOWN; key ENTER; sleep 0.3; key HOME; sleep 0.7; shot @private.png",
    ]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                                   "--sd", card, "--timeout", "50", "--run",
                                   "; ".join(script).replace("@", str(shots)+"/")],
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = result.stdout.decode(errors="replace")
    print(log[log.find("boot complete"):])
    result.check_returncode()
    assert "sora-git-ok" in log and "sora-skk-ok" in log and "fsck: OK" in log and log.count("app zcode started") >= 2, log
    db = sqlite3.connect(":memory:")
    db.deserialize(database(f"{card}@@1048576"))
    paths = {p for p, in db.execute("SELECT path FROM working WHERE tree='radio'")}
    assert paths == {"lap.js", "timer.js"}, paths
    assert db.execute("SELECT count(*) FROM staged").fetchone() == (0,)

    def bubble(name):
        w, _, rows = read_png(shots / (name + ".png"))
        scale = w // 320
        return [r[144*scale*3:228*scale*3] for r in rows[80*scale:124*scale]]

    assert bubble("busy") != bubble("new") != bubble("private")
    print("Sora SKK, Japanese webhook, notification, zcode, czgit and second app passed")
