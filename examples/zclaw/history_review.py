"""Replay an actual Sync Strata project session on the firmware built in WSL."""
import argparse
import json
import re
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile


def install(folder,card):
    fat=f"{card}@@1048576"
    for src,dst in [(folder/"history.db","history.db"),(Path(__file__).with_name("chat_ui.js"),"chat_ui.js")]:
        subprocess.run(["mcopy","-o","-i",fat,src,"::zclaw/"+dst],check=True)


def review(build,folder):
    folder=folder.resolve()
    out=folder/"history-shots"
    out.mkdir(exist_ok=True)
    with sqlite3.connect(folder/"history.db") as db:
        assert db.execute("PRAGMA integrity_check").fetchone()==("ok",)
        events=db.execute("SELECT kind,label,path,patch FROM events ORDER BY id").fetchall()
        assert events[0][0]==0 and events[-1][0]==1
        assert any(k==3 and path and diff for k,_,path,diff in events)
        native=db.execute("SELECT body FROM events WHERE kind=5 AND label='GUI 実行テスト' ORDER BY id DESC LIMIT 1").fetchone()
        if native:
            assert {Path(path).name for k,_,path,_ in events if k==3}=={"App.tsx","Meter.tsx","logic.ts"}
            assert db.execute("SELECT status FROM tasks").fetchall()==[(1,)]
            diff=db.execute("SELECT body FROM events WHERE label='show_diff' AND kind=2 ORDER BY id DESC LIMIT 1").fetchone()
            assert diff and all(name in diff[0] for name in ("App.tsx","Meter.tsx","logic.ts"))
            assert "advance" in diff[0] and "Canvas" in diff[0]
            assert any(label=="lsp_definition" and kind==2 for kind,label,_,_ in events)
            assert any(label=="ui_types" and kind==2 for kind,label,_,_ in events)
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        t=Path(tmp)
        card=t/"review.img"
        subprocess.run(["cp","--sparse=always",folder/"review.img",card],check=True)
        fat=f"{card}@@1048576"
        if native:
            # Independent screen check after inference is stopped. Never execute
            # arbitrary serial commands from history.
            path=re.search(r"^PASS (/sd/zclaw/run[0-9]+/App\.js) ",native[0],re.M)[1]
            focus=Path(__file__).with_name("focus")
            actions=json.loads((focus/"check.json").read_text())
            steps=["wait boot complete","sleep 1",rf"serial jsapp {path}\n","sleep 2",f"shot {t}/0.png"]
            for i,key in enumerate(actions,1):
                steps.extend(["key "+key,"sleep 0.6",f"shot {t}/{i}.png"])
            steps.extend(["key ESC","sleep 1"])
            proc=subprocess.run([sys.executable,"tools/emu/czrun.py","-k",build/"kernel8.img",
                "--sd",card,"--timeout","25","--run","; ".join(steps)],
                stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
            (out/"gui.log").write_bytes(proc.stdout)
            proc.check_returncode()
            frames=[]
            for i in range(len(actions)+1):
                frames.append((t/f"{i}.png").read_bytes())
                (out/f"{i}.png").write_bytes(frames[-1])
            actual=[frames.index(f) for f in frames]
            print("Screen states",actual,flush=True)
            assert actual==json.loads((focus/"expected.json").read_text())
        steps=["wait boot complete","sleep 1"]
        names=[]
        def keys(*items):
            for item in items:
                if item.startswith("@"):
                    names.append(item[1:])
                    steps.append(f"shot {t}/{item[1:]}.png")
                else:
                    steps.extend(["key "+item,"sleep 0.45"])
        chats=sum(k in (0,1) for k,*_ in events)
        edits=[path for k,_,path,_ in events if k==3]
        target=max(i for i,p in enumerate(edits) if p==edits[0])
        keys("h+ctrl","@tasks","ENTER","@all","RIGHT","@chat","ENTER","@prompt",
             "ESC",*(["DOWN"]*(chats-1)),"ENTER","@answer","ESC","RIGHT","@changes",
             *(["DOWN"]*target),"k","@patch","ESC",
             "k+ctrl","@czgit","ENTER","@diff","DOWN","DOWN","DOWN","DOWN","@diff2",
             "ESC","ESC","RIGHT","@checks")
        checks=[label for k,label,_,_ in events if k in (4,5)]
        failures=[i for i,(k,*_) in enumerate(e for e in events if e[0] in (4,5)) if k==4]
        if failures:
            keys(*(["DOWN"]*failures[0]),"ENTER","@diagnostic","ESC",*(["UP"]*failures[0]))
        passed=next(i for i in reversed(range(len(checks))) if checks[i].endswith("実行テスト"))
        keys(*(["DOWN"]*passed),"ENTER","@result","ESC",
             "LEFT",*(["DOWN"]*target),"o+ctrl")
        steps.extend(["sleep 1",f"shot {t}/zcode.png",r"serial czgit fsck\n","wait fsck: OK","sleep 0.3"])
        proc=subprocess.run([sys.executable,"tools/emu/czrun.py","-k",build/"kernel8.img",
                             "--sd",card,"--timeout","51","--run","; ".join(steps)],
                            stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
        (out/"qemu.log").write_bytes(proc.stdout)
        for p in t.glob("*.png"):
            (out/p.name).write_bytes(p.read_bytes())
        proc.check_returncode()
        assert b"app zcode started" in proc.stdout
        assert len({(t/(n+".png")).read_bytes() for n in names})==len(names)
        print("History: conversation, archived patch, czgit diff, verification and editor",out)
        if native:
            # Booted twice without networking and without a DB import.
            saved=t/"saved.db"
            saved.write_bytes(subprocess.check_output(["mtype","-i",fat,"::zclaw/history.db"]))
            with sqlite3.connect(saved) as db:
                assert db.execute("PRAGMA integrity_check").fetchone()==("ok",)
                assert db.execute("SELECT kind,label,path,patch FROM events ORDER BY id").fetchall()==events
            return
        # The demo card has no webhook configured. Verify that local chat also
        # appends on the device and survives a separate boot without reimport.
        for tag,script in [
            ("native",r"key TAB; sleep 1.8; type hello\n; sleep 3; key h+ctrl; sleep 0.6"),
            ("reboot","key h+ctrl; sleep 0.6; key ENTER; sleep 0.6")]:
            proc=subprocess.run([sys.executable,"tools/emu/czrun.py","-k",build/"kernel8.img",
                 "--sd",card,"--timeout","18","--run",
                 f"wait boot complete; sleep 1; {script}; shot {t}/{tag}.png; sleep 0.3"],
                 stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
            (out/(tag+".log")).write_bytes(proc.stdout)
            proc.check_returncode()
            (out/(tag+".png")).write_bytes((t/(tag+".png")).read_bytes())
        saved=t/"saved.db"
        saved.write_bytes(subprocess.check_output(["mtype","-i",fat,"::zclaw/history.db"]))
        with sqlite3.connect(saved) as db:
            assert db.execute("PRAGMA integrity_check").fetchone()==("ok",)
            assert db.execute("SELECT title FROM tasks ORDER BY id DESC LIMIT 1").fetchone()==("hello",)
            assert db.execute("SELECT count(*) FROM events").fetchone()[0]==len(events)+2
        print("Local ZClaw chat persisted across reboot")


if __name__=="__main__":
    cli=argparse.ArgumentParser()
    cli.add_argument("-B",type=Path,required=True)
    cli.add_argument("folder",type=Path)
    cli.add_argument("--install",action="store_true")
    args=cli.parse_args()
    if args.install:
        install(args.folder,args.folder/"review.img")
    else:
        review(args.B,args.folder)
