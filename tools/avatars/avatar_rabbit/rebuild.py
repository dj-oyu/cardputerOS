# /// script
# requires-python = ">=3.11,<3.12"
# dependencies = ["bpy==4.3.0", "mujoco==4.2.0", "numpy==1.26.4", "pillow==13.0.0"]
# ///
"""Rebuild avatar_rabbit from Blender in an empty staging tree. No production file is written."""
import argparse
import json
import shutil
import subprocess
import sys
from hashlib import sha256
from pathlib import Path
from tempfile import mkdtemp

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
LAYERS = Path("examples/zclaw/avatar/layers")


def channels(folder, tools):
    # The signature borrows the beginning of the same weight shift as A09.
    for name, take, start, count, joints in [
        ("joint12", "finish", 0, 48, "armL armR foreL foreR palmL palmR neck specs scapL scapR earL earR"),
        ("akimbo", "akimbo", 7, 24, "pelvis lumbar body neck armL armR foreL foreR earL earR"),
        ("weight", "akimbo", 7, 15, "pelvis lumbar thoracic body neck armL armR scapL scapR"),
    ]:
        frames = json.loads((folder / (take + "-baked.json")).read_text())
        rows = [json.dumps({k: row[k] for k in joints.split()}, separators=(",", ":"))
                for row in frames[start:start+count]]
        (tools / (name + ".json")).write_text("[\n" + ",\n".join(rows) + "\n]\n", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--fresno", action="store_true", help="A13 Single Fresno study")
    group.add_argument("--pop", action="store_true", help="append the three popping studies")
    parser.add_argument("--no-hit", action="store_true", help="omit the impulse layer for comparison")
    args = parser.parse_args()
    release = not (args.pop or args.fresno)
    pop = not release
    if args.no_hit and not pop:
        parser.error("--no-hit requires --pop or --fresno")
    (ROOT / "build").mkdir(exist_ok=True)
    work = Path(mkdtemp(dir=ROOT / "build", prefix="avatar_rabbit-repro-"))
    print(work, flush=True)
    tools = work / "tools/avatars/avatar_rabbit"
    tools.mkdir(parents=True)
    (tools / "takes").mkdir()
    (work / LAYERS).mkdir(parents=True)
    for p in HERE.glob("*.py"):
        shutil.copyfile(p, tools / p.name)
    shutil.copyfile(HERE / "winding.json", tools / "winding.json")
    studio = work / "studio"
    shutil.copytree(HERE / "studio", studio)
    scene = studio / "avatar_rabbit-Final"

    def run(script, *args, cwd=work):
        print(Path(script).name, *args, flush=True)
        subprocess.run([sys.executable, "-B", "-X", "utf8", script, *args], cwd=cwd, check=True)

    for script in ["teacher.py", "retro.py", "two_moves.py", "finish.py"]:
        run(script, cwd=studio)
    flags = ["--no-hit"] if args.no_hit else []
    run("fresno.py", *flags, cwd=studio)
    if not args.fresno:
        run("pop.py", *flags, cwd=studio)
    selection = scene / "selection.json"
    spec = json.loads(selection.read_text())
    spec["active"].extend(["A13"] if args.fresno else ["A13","A14","A15"])
    selection.write_text(json.dumps(spec))
    extra = ["level13"] if args.fresno else ["level13","level14","level15"]
    if release:
        extra.remove("level15")  # P8 uses separate dual-hand drives below.
    run(scene / "run.py", "--build", "level2", "level3", "level5", "level6", "level7",
        "akimbo", "twistHip", "bow", "finish", *extra)


    channels(scene, tools)
    run(tools / "extract.py", scene)
    run(tools / "simulate_arms.py", scene, tools / "takes/A03-physics.json")
    run(tools / "hand_study.py", scene, "anatomy")
    run(tools / "round_study.py", "anatomy", "--dance", scene)
    run(tools / "contacts.py", "anatomy", "--hooks", "2")
    run(tools / "make_parts.py")
    run(tools / "portrait_parts.py")
    run(tools / "portrait.py")

    if release:
        # Keep the nine-track authoring pack separate for isolated studies.
        shutil.copytree(work / LAYERS, work / "base")
        run(tools / "study15.py", "--parallel")
        for src in (work / "parallel/P8").glob("level15*"):
            shutil.copyfile(src,scene/src.name)
        metrics=scene/"metrics.json"
        stats=json.loads(metrics.read_text())
        stats["level15"]=json.loads((scene/"level15-metrics.json").read_text())
        metrics.write_text(json.dumps(stats,indent=2))
        run(tools / "pop_export.py", scene, "level13", "level14", "--release")
    for script in ["teacher_bake.py", "verifyTeacher.py"]:
        run(script, cwd=studio)
    changed = []
    for path in [*(tools / name for name in ("joint12.json", "akimbo.json", "weight.json", "anchors.json")), *sorted((tools / "takes").glob("*.json")),
                 work / LAYERS / "avatar_rabbit.rig", work / LAYERS / "avatar_rabbit.parts"]:
        relative = path.relative_to(work)
        data = path.read_bytes()
        if relative.parent==Path("tools/avatars/avatar_rabbit/takes") and path.stem in ("A13","A14"):
            continue  # Generated in staging and checked in the final pack.
        original = (ROOT / relative).read_bytes()
        if not release and relative.parent==LAYERS:
            original=original[:len(data)]
        same = (json.loads(data) == json.loads(original) if path.suffix == ".json" else data == original)
        print("OK" if same else "DIFF", relative, sha256(data).hexdigest())
        if not same:
            changed.append(str(relative))
    if changed:
        raise SystemExit("Changed outputs in " + str(work) + "\n" + "\n".join(changed))

    if pop:
        run(tools / "pop_export.py", scene, *extra)


if __name__ == "__main__":
    main()
