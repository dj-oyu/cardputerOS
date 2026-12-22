"""Build a disposable Git fixture, verify the export, then navigate it on QEMU."""
import argparse
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--user-app", action="store_true")
args = parser.parse_args()
build = args.B
shots = build / "git-shots"
shots.mkdir(exist_ok=True)

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    repo = root / "repo"

    def git(*args, data=None):
        return subprocess.check_output(["git", "-C", repo, *args], input=data).strip().decode()

    repo.mkdir()
    git("init", "-q", "-b", "main")

    def revision(branch, title, source, parent=None):
        blob = git("hash-object", "-w", "--stdin", data=source.encode())
        tree = git("mktree", data=f"100644 blob {blob}\tradio.c\n".encode())
        parents = ["-p", parent] if parent else []
        times = {"main": "12:20", "GNSS": "13:08", "LoRa": "14:32"}
        stamp = "2026-12-21 " + (times[branch] if parent else "10:00") + " +0000"
        os.environ.update(GIT_AUTHOR_DATE=stamp, GIT_COMMITTER_DATE=stamp)
        oid = git("-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                  "commit-tree", tree, *parents, "-m", title)
        git("update-ref", "refs/heads/" + branch, oid)
        return oid

    base = revision("main", "通信処理の初版", "wait_rx();\n")
    lora = revision("LoRa", "受信待ちの停止を修正\n\n100ms で受信待ちを打ち切る。",
                    "wait_rx(100);\n", base)
    revision("GNSS", "測位待ちの中断\n\n" + "測定" * 800 + "\nend-of-message", "wait_fix();\n", base)
    revision("main", "通信ログに時刻を追加", "log(time);\nwait_rx();\n", base)
    reports = root / "reports.json"
    reports.write_text(json.dumps({lora: {"summary": "連続受信 20/20 成功",
                                          "checks": "$ check rx\nreceived=20\nexit 0"}}))
    db = root / "czgit.db"
    subprocess.run([sys.executable, "tools/czgit.py", repo, db, "LoRa", "GNSS", "main",
                    "--reports", reports], check=True)
    conn = sqlite3.connect(db)
    commits = [row[0] for row in conn.execute("SELECT oid FROM revisions ORDER BY id")]
    tips = [row[0] for row in conn.execute("SELECT name FROM tips ORDER BY rev,name")]
    patches = conn.execute("SELECT a,b,patch FROM patches").fetchall()
    assert len(patches) == 12
    for a, b, patch in patches:
        assert patch.strip() == git("diff", commits[a], commits[b])
    conn.close()
    (build / "czgit-test.db").write_bytes(db.read_bytes())
    card = root / "sd.img"
    extra = []
    steps = ["wait boot complete; sleep 1"]
    if args.user_app:
        extra = ["--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"]
        steps.append(r"serial app info czgit\n; wait /sd/apps/czgit[.]app; wait not loaded")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{db}=czgit.db", *extra], check=True)
    steps += [r"serial czgit log\n; wait " + lora[:10],
             r"serial czgit show GNSS\n; wait end-of-message",
             r"serial czgit diff " + base[:10] + r" LoRa\n; wait [+]wait_rx[(]100[)]",
             r"serial czgit checks LoRa\n; wait received=20",
             r"serial app czgit\n; sleep 1"]
    steps.extend(["key DOWN"] * tips.index("LoRa"))
    for key, name in [("", "home"), ("ENTER", "summary"), ("RIGHT", "graph"),
                      ("ENTER", "message"), ("RIGHT", "pick"), ("ENTER", "patch"),
                      ("RIGHT", "reverse")]:
        if key:
            steps.append("key " + key)
        steps.append(f"sleep 0.4; shot {shots}/{name}.png")
    steps.extend(["key LEFT", f"sleep 0.4; shot {shots}/back.png",
                  "key ESC", "key LEFT", "key ESC", "key DOWN",
                  "key RIGHT", f"sleep 0.5; shot {shots}/checks.png", "key HOME", "sleep 1"])
    if args.user_app:
        steps += [r"serial app info czgit\n; wait loaded at ",
                  r"serial app czgit\n; sleep 1", f"shot {shots}/reopen.png", "key HOME", "sleep 1"]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "70", "--run", "; ".join(steps)], check=True)
    frames = [(shots / f"{name}.png").read_bytes()
              for name in ("home", "summary", "graph", "message", "pick", "patch", "reverse", "checks")]
    assert len(set(frames)) == len(frames)
    assert (shots / "back.png").read_bytes() == (shots / "pick.png").read_bytes()
    if args.user_app:
        assert (shots / "reopen.png").read_bytes() == frames[0]
        # Fresh boot: launch from the card before the CLI has loaded the app.
        card = root / "no-db.img"
        subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                        "--no-firmware", "-B", build, "-o", card, *extra], check=True)
        steps = [r"wait boot complete; sleep 1; serial app czgit\n; sleep 1",
                 f"shot {shots}/missing.png", "key ESC", "sleep 1",
                 r"serial czgit log\n; wait Cannot open /sd/czgit.db"]
        subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                        "--sd", card, "--timeout", "25", "--run", "; ".join(steps)], check=True)
        assert (shots / "missing.png").read_bytes() not in frames
    print("czgit: 12 patches match Git, CLI and 8 UI states passed")

    # Exercise the edge table with an imported history spanning pages.
    tip = git("rev-parse", "refs/heads/main")
    for i in range(17):
        tip = revision("main", f"import{i}", f"sample{i}\n", tip)
    large = root / "large.db"
    subprocess.run([sys.executable, "tools/czgit.py", repo, large, "main", "--limit", "19"], check=True)
    conn = sqlite3.connect(large)
    assert conn.execute("SELECT count(*) FROM edges").fetchone() == (18,)
    conn.close()
    card = root / "large.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{large}=czgit.db", *extra], check=True)
    steps = [r"wait boot complete; sleep 1; serial czgit log\n; wait " + base[:10],
             r"serial czgit diff " + base[:10] + r" main\n; wait [+]sample16",
             r"serial czgit filter-repo --path radio.c --invert-paths --force\n; wait Read-only v1 snapshot",
             r"serial app czgit\n; sleep 1; key RIGHT; key RIGHT"] + ["key DOWN"] * 18
    steps.extend([f"sleep 0.5; shot {shots}/imported.png", "key HOME", "sleep 0.4"])
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "30", "--run", "; ".join(steps)], check=True)
    print("czgit: 19 imported revisions, cross-page Git diff and write protection passed")
