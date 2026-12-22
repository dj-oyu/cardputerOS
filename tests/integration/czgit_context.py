"""QEMU: select a revision once, cancel, tag, and stage on the second page."""
import argparse
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from czgit_fixture import Checkout

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
checkout = Checkout(parser)
build = checkout.build
shots = build / "git-shots"
shots.mkdir(exist_ok=True)


def boot(*commands, ui=()):
    commands = checkout.commands(commands)
    steps = ["wait boot complete", "sleep 1"]
    for i, cmd in enumerate(commands):
        steps += [f"serial {cmd}\\n", "sleep 1.5" if i == 0 else "sleep 0.5"]
    if ui:
        steps += [r"serial app czgit\n", "sleep 1"]
        for key in ui:
            if key.endswith(".png"):
                steps += ["sleep 0.5", f"shot {shots}/{key}"]
            elif key.startswith(("sleep ", "type ")):
                steps.append(key)
            else:
                steps.append(f"key {key}")
        steps += ["key HOME", "sleep 0.5"]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "75", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = result.stdout.decode(errors="replace").replace("\r", "")
    print(log[log.find("boot complete"):])
    result.check_returncode()
    return log


def read(name):
    return subprocess.check_output(["mtype", "-i", fat, "::" + name])


def snapshot():
    path = root / "check.db"
    path.write_bytes(checkout.snapshot(fat))
    db = sqlite3.connect(path)
    assert db.execute("pragma integrity_check").fetchone() == ("ok",)
    return db


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    card = root / "context.img"
    fat = f"{card}@@1048576"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-firmware", "--no-music",
                    "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    main, rx = "cd /sd/wt/stable", "cd /sd/wt/agent"
    up = "cd /sd/wt/bus"

    def commit(name, value):
        return [f"echo {value} > {name}", f"czgit add {name}", f"czgit commit -m {value}"]

    boot("czgit init", "czgit checkout main stable", main, *commit("main.c","boot"),
         "czgit branch lora main", "czgit worktree add agent lora", "czgit branch gnss main",
         "czgit worktree add bus gnss", up, *commit("gps.c","parse_nmea"), main, *commit("gpio.c","init_gpio"),
         rx, *commit("radio.c","set_frequency"), main, *commit("irq.c","attach_irq"), rx, *commit("rx.c","read_packet"),
         *commit("crc.c","validate_crc"), main, "czgit merge lora", *commit("led.c","blink_on_receive"))
    ui = ["home15.png","RIGHT","summary15.png","RIGHT","DOWN","DOWN","graph15.png",
          "ENTER","detail15.png","RIGHT","pick15.png","RIGHT","diff15.png","LEFT","ESC","back15.png"]
    ui += ["DOWN"]*4 + ["take15.png","ENTER","confirm15.png","ESC","cancel15.png",
                        "UP","UP","RIGHT","sleep 0.5","type tested","ENTER","sleep 0.5","ENTER",
                        "sleep 2","LEFT","return15.png"]
    boot(main, ui=ui)
    for a,b in (("detail","back"), ("take","cancel"), ("graph","return")):
        assert (shots / (a+"15.png")).read_bytes() == (shots / (b+"15.png")).read_bytes(), a
    with snapshot() as db:
        assert db.execute("SELECT name,rev FROM tags").fetchall() == [("tested",-7)]
        assert db.execute("SELECT rev FROM tips WHERE name='main'").fetchone() == (-9,)
    boot(main, ui=["RIGHT","DOWN","RIGHT","clean15.png","DOWN","ENTER","reflog15.png",
                   "ESC","LEFT","UP","ENTER","DOWN","DOWN","RIGHT","DOWN","RIGHT","sleep 0.5",
                   "type trial","ENTER","sleep 0.5","ENTER","sleep 1","trial15.png"])
    with snapshot() as db:
        assert db.execute("SELECT rev FROM tips WHERE name='trial'").fetchone() == (-7,)
    ui = ["RIGHT","DOWN","RIGHT","work15.png"] + ["DOWN"]*6 + ["page15.png","ENTER","added15.png"]
    boot(main, *(f"echo data > file{i}.c" for i in range(7)), ui=ui)
    with snapshot() as db:
        assert db.execute("SELECT path FROM staged").fetchall() == [("file6.c",)]
    ui = ["RIGHT","DOWN","RIGHT"] + ["DOWN"]*7
    ui += ["ENTER","sleep 0.5","type saved","ENTER","commit15.png","ENTER","sleep 1","saved15.png"]
    boot(main,ui=ui)
    with snapshot() as db:
        assert db.execute("SELECT title FROM revisions JOIN tips ON id=rev WHERE name='main'").fetchone() == ("saved",)
        assert db.execute("SELECT path FROM files JOIN tips USING(rev) WHERE name='main' AND path LIKE 'file%'").fetchall() == [("file6.c",)]
        assert not db.execute("SELECT * FROM staged").fetchall()
