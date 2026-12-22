"""SKK end to end on a temporary QEMU card. No external network or real credentials."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

from czlib import read_png

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--dictionary", type=Path)
parser.add_argument("--ssh", action="store_true")
parser.add_argument("--editor", action="store_true")
args = parser.parse_args()
build = args.B
shots = build / "skk-shots"
shots.mkdir(parents=True, exist_ok=True)


def run(script, *argv):
    subprocess.run([sys.executable, script, *argv], check=True)


def body(name):
    _, h, rows = read_png(shots / (name + ".png"))
    return rows[19*h//170:]


with tempfile.TemporaryDirectory(dir=build) as tmp:
    image = Path(tmp) / "test.img"
    dictionary = args.dictionary
    if not dictionary:
        dictionary = Path(tmp) / "zcode.skk"
        dictionary.write_bytes("にほんご\t日本語\n".encode().ljust(4096, b"\0"))
    options = ["--set", "ssh.enabled=1", "--set", "ssh.password=emutest"] if args.ssh else []
    run("tools/mkimage.py", "--emu", "--no-music", "--no-firmware", "-B", build,
        "--extra", f"{dictionary}=zcode.skk", "-o", image, *options)
    steps = [
        r"wait boot complete; sleep 1; serial app terminal\n; sleep 0.8",
        "type echo; key SPACE; sleep 0.2; shot @before.png",
        "key SPACE+ctrl; type Nihongo; sleep 0.2; shot @reading.png; key SPACE; sleep 0.5",
        "shot @candidate.png; key ESC; key ESC; sleep 0.2; shot @cancel.png",
        "type Nihongo; key SPACE; sleep 0.5; key ENTER; sleep 0.3; shot @commit.png",
        "type l; key SPACE; type >local.txt; key j+ctrl; sleep 0.5; shot @local.png",
        "type echo; key SPACE; key SPACE+ctrl; type Nihongo; key SPACE; sleep 0.5; key ENTER",
        "type l; key LEFT; type a; key SPACE+ctrl; key SPACE+ctrl; key END; key SPACE",
        "type >move.txt; key ENTER; sleep 0.5; shot @move.png; key HOME; sleep 0.5",
    ]
    if args.editor:
        steps += [
            r"serial app zcode\n; sleep 0.8; key n+ctrl; type note; key s+ctrl; sleep 0.3",
            "key SPACE+ctrl; type Nihongo; key SPACE; sleep 0.5; key ENTER; sleep 0.3",
            "shot @filename.png; key ENTER; sleep 0.8; shot @editor.png; key HOME; sleep 0.6",
        ]
    if args.ssh:
        steps += [
            r"serial app ssh\n; sleep 0.5; key ENTER; sleep 0.3; type 127.0.0.1",
            "key ENTER; key ENTER; key ENTER; sleep 0.3; key SPACE+ctrl; type emutest",
            "sleep 0.3; shot @secret.png; key ENTER; sleep 0.3; key n; sleep 2",
            "shot @trust.png; key y; sleep 2; shot @remote.png; type echo; key SPACE",
            "key SPACE+ctrl; type Nihongo; key SPACE; sleep 0.5; shot @remote-ime.png",
            "key ENTER; type l; key SPACE; type >remote.txt; key ENTER; sleep 1",
            "shot @remote-done.png; key HOME; sleep 1",
        ]
    # The guest sshd waits for a live simulated interface even on loopback.
    network = ["--net", "--net-link-up", "--ssh-port", "0"] if args.ssh else []
    run("tools/emu/czrun.py", "-k", build / "kernel8.img", "--sd", image, *network,
        "--timeout", "65", "--run", "; ".join(steps).replace("@", str(shots)+"/"))
    assert body("before") == body("reading") == body("candidate") == body("cancel")
    assert body("commit") != body("before")
    expected = {"local.txt": "日本語", "move.txt": "日本a語"}
    if args.editor:
        expected["日本語.md"] = "note"
    if args.ssh:
        expected["remote.txt"] = "日本語"
    for name, value in expected.items():
        data = subprocess.check_output(["mtype", "-i", f"{image}@@1048576", "::" + name])
        assert data.rstrip(b"\r\n") == value.encode(), (name, data)
        print("SKK verified", name)
