"""Record the live avatar_rabbit zclaw UI offline on Linux/WSL. Run from the repo root."""
import argparse
import json
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from types import SimpleNamespace

sys.path[:0] = ["examples/zclaw", "tools/emu"]
import czrun
import image

KEYS = "curious wink laugh focus puzzled happy calm smug think shock worry deadpan".split()
IDS = "A02 A02B A03 A05 A06 A07 A09 A11 A12 A13 A14 A15".split()
FPS = 30
SIZE = 320 * 170 * 2


def card(build, folder, layers, pop, transfer=False, loop=False):
    # Only the SD copy drives scripted cues. Keep the original portrait and UI.
    app = Path("examples/zclaw/chat_ui.js").read_text()
    for marker, insert in [
        ("function animate(ctx,now){", "let debut,shot=-1;"),
        ("    portrait(avatar,ctx,", """
    if(debut===undefined)debut=now;
    const n=Math.min(KEYS.length-1,Math.floor((now-debut)/4000));
    if(n!==shot){
        shot=n;
        const key=KEYS[n];
        if(TRANSFER)avatar.study(n,key);
        if(!LOOP||!n||key!==KEYS[n-1])
            expression.call(avatar,{key,seconds:LOOP?22:6},performance.now());
        if(avatar.motionId!==IDS[n])throw Error("Unexpected avatar_rabbit cue "+key);
        caption=[(n<9?"0":"")+(n+1)+"/"+KEYS.length,key,avatar.motionId];
    }
""".replace("KEYS", json.dumps(KEYS)).replace("IDS", json.dumps(IDS))
    .replace("TRANSFER",json.dumps(transfer)).replace("LOOP",json.dumps(loop))),
    ]:
        if app.count(marker) != 1:
            raise ValueError("Update recording hook for " + marker)
        app = app.replace(marker, insert + marker)
    script = folder / "chat_ui.js"
    script.write_text(app)
    replacements = {"zclaw/chat_ui.js": script, "layers/avatar_rabbit.rig": layers / "avatar_rabbit.rig",
                    "layers/avatar_rabbit.parts": layers / "avatar_rabbit.parts"}
    if pop:
        # Route existing expression calls to the staged tracks only on this SD.
        character = Path("examples/zclaw/avatar/characters/avatar_rabbit.js").read_text()
        marker = "let clips,epoch="
        if character.count(marker) != 1:
            raise ValueError("Update study hook in avatar_rabbit.js")
        hook = "ids.length=9;ids.push(..."+json.dumps(IDS)+");Object.assign(cues,"+json.dumps(
            {key:9+i for i,key in enumerate(KEYS)})+");\n"
        if transfer:
            character = character.replace("get motionId()", "study(n,key){cues[key]=9+n;this.setExpression(key)},get motionId()")
        path = folder / "avatar_rabbit.js"
        path.write_text(character.replace(marker, hook+marker))
        replacements["zclaw/characters/avatar_rabbit.js"] = path
    extras = image.extras(build)
    for i, arg in enumerate(extras):
        dest = arg.partition("=")[2]
        if dest in replacements:
            extras[i] = f"{replacements.pop(dest)}={dest}"
    if replacements:
        raise ValueError(f"Missing SD entries {replacements}")
    sd = folder / "test.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "-B", build, "--emu", "--no-music",
                    "--no-firmware", "--set", "zclaw.skin=3", "--set", "power.dim_s=0", "--set", "power.sleep_s=0",
                    "--extra", "lib/node/sd=tools/node", *extras, "-o", sd], check=True, timeout=90)
    return sd


def capture(build, sd, raw):
    opts = SimpleNamespace(kernel=str(build / "kernel8.img"), sd=str(sd), audio=None,
        audio_fast=False, no_pv=False, battery=80, gdb=False, qemu="qemu-system-aarch64",
        qemu_arg=[], scale=2, net=False, net_link_up=False, ssh_port=0, helper=None,
        trace_net=False, quiet=True, hostfwd=[])
    emu = czrun.Emu(opts)

    def stop(*_):
        raise SystemExit(124)

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGALRM, stop)
    signal.alarm(145)
    try:
        emu.start()
        if czrun.run_script(emu, "wait boot complete; sleep 1; key TAB; wait UI mounted", 85):
            raise RuntimeError(emu.log[-1500:])
        start = time.monotonic()
        with raw.open("wb") as out:
            for i in range((4*len(KEYS)+2) * FPS):
                time.sleep(max(0, start + i / FPS - time.monotonic()))
                if emu.proc.poll() is not None:
                    raise RuntimeError(emu.log[-1500:])
                out.write(emu.mm[czrun.OFF_FB:czrun.OFF_FB + SIZE])
    finally:
        signal.alarm(0)
        emu.finish()


def encode(raw, output):
    # Detect actual cue boundaries from the caption, outside the moving rig.
    with raw.open("rb") as src:
        def frame(i):
            src.seek(i * SIZE)
            return src.read(SIZE)

        def panel(i):
            f = frame(i)
            return b"".join(f[y*640+400:y*640+606] for y in range(38, 92))

        samples = [panel(120*i+60) for i in range(len(KEYS))]
        if len(set(samples)) != len(KEYS):
            raise RuntimeError("Missing distinct captions")
        starts = []
        for i, sample in enumerate(samples):
            start = next((j for j in range(max(0, 120*i-30), 120*i+60)
                          if panel(j) == sample and panel(j+1) == sample), None)
            if start is None or (starts and abs(start-starts[-1]-120) > 10):
                raise RuntimeError(f"Missing or late cue {KEYS[i]}")
            if len({frame(j) for j in range(start+4, start+115, 4)}) < 5:
                raise RuntimeError(f"Frozen cue {KEYS[i]}")
            starts.append(start)
    starts.append(starts[-1]+120)
    meta = raw.with_suffix(".txt")
    chapters = [";FFMETADATA1"]
    for i, (key, clip) in enumerate(zip(KEYS, IDS)):
        chapters.extend(["[CHAPTER]", "TIMEBASE=1/30", f"START={starts[i]-starts[0]}",
                         f"END={starts[i+1]-starts[0]}", f"title={i+1:02} {key} - {clip}"])
    meta.write_text("\n".join(chapters) + "\n")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb565le",
                    "-s", "320x170", "-r", str(FPS), "-i", raw, "-i", meta, "-map_chapters", "1",
                    "-vf", f"trim=start_frame={starts[0]}:end_frame={starts[-1]},setpts=PTS-STARTPTS,"
                    "scale=1280:680:flags=neighbor,format=yuv420p", "-c:v", "libx264", "-crf", "12",
                    "-movflags", "+faststart", output], check=True, timeout=120)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-B", type=Path, default=Path("build/zclaw"))
    parser.add_argument("--layers", type=Path, default=Path("examples/zclaw/avatar/layers"))
    parser.add_argument("-o", type=Path, default=Path("build/avatar_rabbit/avatar_rabbit-all.mp4"))
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--fresno", action="store_true", help="A13 Single Fresno study")
    group.add_argument("--wave", action="store_true", help="A14 round trip and rest across the loop")
    group.add_argument("--loop", action="store_true", help="stock A13, A14, then 20 s of A15 and reset")
    group.add_argument("--parallel", action="store_true", help="P8 parallel hip and shoulder travel")
    group.add_argument("--long", action="store_true", help="4, 8 and 12 second isolation takes")
    group.add_argument("--machine", action="store_true", help="W3a joint drives")
    group.add_argument("--clockwork", action="store_true", help="W3 clockwork timing")
    group.add_argument("--wall", action="store_true", help="F2 clockwork wall studies")
    group.add_argument("--puppet", action="store_true", help="F2 puppet studies")
    group.add_argument("--arm-hit", action="store_true", help="E5 arm hit comparison")
    group.add_argument("--twist", action="store_true", help="A15 weighted twist")
    group.add_argument("--transfer", action="store_true", help="A15 hand transfer matrix")
    group.add_argument("--pop", action="store_true", help="preview A13-A15 from --layers STUDY/pop")
    args = parser.parse_args()
    if args.wave:
        KEYS = ["worry"]*3
        IDS = ["A14"]*3
    elif args.loop:
        KEYS = ["shock","worry"]+["deadpan"]*5+["calm"]
        IDS = ["A13","A14"]+["A15"]*5+["A09"]
    elif args.parallel:
        IDS = ["P8a","P8b"]
        KEYS = ["focus"]*len(IDS)
    elif args.long:
        IDS = ["M1","L8a","L8b","L12a","L12b","L12c"]
        KEYS = ["focus"]*len(IDS)
    elif args.machine:
        IDS = ["W3a","M1","M2","M3"]
        KEYS = ["focus"]*len(IDS)
    elif args.clockwork:
        IDS = ["W3","W3a","W3b"]
        KEYS = ["focus"]*len(IDS)
    elif args.wall:
        IDS = ["W1","W2","W3"]
        KEYS = ["focus"]*len(IDS)
    elif args.puppet:
        IDS = ["F2"+suffix for suffix in "abcde"]
        KEYS = ["focus"]*len(IDS)
    elif args.arm_hit:
        KEYS = ["focus"]*4
        IDS = ["E5","E5a","E5b","E5c"]
    elif args.twist:
        KEYS = ["focus"]*6
        IDS = ["E"+str(i) for i in range(1,7)]
    elif args.transfer:
        KEYS = ["focus"]*24
        IDS = [s+str(i) for s in "ABCD" for i in range(1,7)]
    elif args.fresno:
        KEYS = ["focus"]
        IDS = ["A13"]
    elif args.pop:
        KEYS = ["focus","curious","wink"]
        IDS = ["A13","A14","A15"]
    args.o.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="avatar_rabbit-record-") as tmp:
        folder = Path(tmp)
        transfer = args.transfer or args.twist or args.arm_hit or args.puppet or args.wall or args.clockwork or args.machine or args.long or args.parallel
        sd = card(args.B, folder, args.layers, args.pop or args.fresno or transfer, transfer, args.loop or args.wave)
        capture(args.B, sd, folder / "take.rgb")
        encode(folder / "take.rgb", args.o)
    print(args.o)
