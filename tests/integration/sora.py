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
            return;
        }
        if(message.startsWith("Edit one exact substring")){
            const {source,request}=JSON.parse(message.split("\\n")[1]);
            if(request==="rename" && !source.includes("LAP COUNTER"))throw Error("Cancelled edit leaked");
            if(request==="conflict" && source.includes("SKY COUNTER")){
                writeFileSync("/wt/radio/lap.js",source.replace("SKY COUNTER","NEW COUNTER"));
                server.close();
            }
            const old=request==="conflict"?"SKY COUNTER":"LAP COUNTER";
            const next=request==="conflict"?"BAD COUNTER":"SKY COUNTER";
            res.end(JSON.stringify({response:JSON.stringify({old,new:next})}));
            return;
        }
        if(message==="日本語"){writeFileSync("/tmp/verified","sora-skk-ok");console.log("sora-received")}
        setTimeout(()=>{
            res.end(JSON.stringify({response:"日本語で話そう！",expression:{key:"happy",seconds:6}}));
        },1600);
    });
});
server.listen(42617,"127.0.0.1",()=>console.log("mock-ready"));
""", encoding="utf-8")
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", b, "--emu", "--no-music",
                    "--no-firmware", "--set", "power.dim_s=0", "--set", "power.sleep_s=0", "--dictionary", dictionary, "-o", card,
                    "--extra", f"{t}/server.mjs=server.mjs",
                    "--extra", f"{t}/config.json=zclaw/config.json"], check=True)
    script = [
        r"wait boot complete; sleep 1; serial node --prepare /sd/zclaw/chat.mjs\n; wait prepared /sd/zclaw/chat.mjs",
        r"serial czgit init\n; sleep 1; serial czgit checkout main radio\n",
        r"sleep 1; serial node /sd/server.mjs &\n; sleep 1; key DOWN; key DOWN; sleep 0.4; shot @home.png",
        "key TAB; wait UI mounted; sleep 0.5; key j+ctrl; type Nihongo; sleep 0.3; shot @reading.png",
        "key SPACE; sleep 0.5; shot @candidate.png; key ENTER; sleep 0.3; shot @confirmed.png",
        r"key ENTER; waitnew sora-received; key TAB; sleep 0.5; shot @busy.png; sleep 2; shot @new.png; serial cat /tmp/verified\n",
        "key TAB; waitnew UI mounted; sleep 0.5; shot @read.png; key TAB+shift; sleep 0.3; key TAB+shift; sleep 0.3; type /make radio lap --demo; sleep 0.3; key ENTER",
        r"waitnew request finished; sleep 0.4; shot @generated.png; type /git next\n; waitnew request finished; sleep 0.4; shot @git.png; serial cat /tmp/gitstate\n; sleep 0.3; key TAB; sleep 0.6; key k+ctrl; sleep 0.5; shot @review.png",
        "key ESC; sleep 0.4; key o+ctrl; sleep 1; shot @edit.png; key l+ctrl; waitnew UI mounted; sleep 0.5; shot @linked.png",
        r"key TAB+shift; sleep 0.3; type /edit rename\n; sleep 0.4; shot @confirm.png; key y; waitnew request finished; sleep 0.5; key n; waitnew request finished; sleep 0.4",
        r"key TAB+shift; sleep 0.3; type /edit rename\n; sleep 0.4; key y; waitnew request finished; sleep 0.5; shot @proposal.png; key y; waitnew request finished; sleep 0.4; shot @applied.png",
        r"key TAB+shift; sleep 0.3; type /edit conflict\n; sleep 0.4; key y; waitnew request finished; sleep 0.5; key y; waitnew request finished; sleep 0.4; shot @conflict.png",
        r"key TAB+shift; sleep 0.3; key TAB+shift; sleep 0.3; type /new timer --demo\n; waitnew request finished; sleep 0.4; shot @timer.png; key k+ctrl; sleep 0.4; shot @direct.png",
        r"key ESC; sleep 0.4; key o+ctrl; sleep 0.8; shot @timer-edit.png; key ESC; waitnew UI mounted; sleep 0.5; shot @back-sora.png; serial czgit fsck\n; sleep 1",
        r"serial app settings\n; sleep 0.7; key h; sleep 0.3; shot @menu.png; key ENTER; sleep 0.5; shot @settings.png",
        "key DOWN; key DOWN; key ENTER; sleep 0.3; key HOME; sleep 0.7; shot @private.png",
    ]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                                   "--sd", card, "--timeout", "48", "--run",
                                   "; ".join(script).replace("@", str(shots)+"/")],
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = result.stdout.decode(errors="replace")
    print(log[log.find("boot complete"):])
    result.check_returncode()
    assert "sora-git-ok" in log and "sora-skk-ok" in log and "fsck: OK" in log and log.count("app zcode started") >= 2, log
    assert "app zclaw started" in log.rsplit("app zcode started", 1)[-1].split("fsck: OK")[0], log
    db = sqlite3.connect(":memory:")
    db.deserialize(database(f"{card}@@1048576"))
    paths = {p for p, in db.execute("SELECT path FROM working WHERE tree='radio'")}
    assert paths == {"lap.js", "timer.js"}, paths
    lap,=db.execute("SELECT data FROM working JOIN blobs USING(hash) WHERE tree='radio' AND path='lap.js'").fetchone()
    assert b"NEW COUNTER" in lap and b"BAD COUNTER" not in lap,lap
    assert db.execute("SELECT count(*) FROM staged").fetchone() == (0,)

    def bubble(name):
        w, _, rows = read_png(shots / (name + ".png"))
        scale = w // 320
        return [r[144*scale*3:228*scale*3] for r in rows[80*scale:124*scale]]

    assert bubble("busy") != bubble("new") != bubble("private")
    print("Sora SKK, Japanese webhook, notification, ZCode edit/cancel/conflict, czgit and second app passed")
