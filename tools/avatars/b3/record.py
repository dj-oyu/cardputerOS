"""Record the live B3 zclaw UI offline on Linux/WSL. Run from the repo root."""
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
IDS = "A02 A02B A03 A05 A06 A07 A09 A11 A12 A09 A09 A09".split()
FPS = 30
SIZE = 320 * 170 * 2


def card(build, folder, layers):
    # Only the SD copy drives scripted cues. Keep the original portrait and UI.
    app = Path("examples/zclaw/Sora.js").read_text()
    for marker, insert in [
        ("let lastMinute=", "Sora=B3;let debut,shot=-1;"),
        ("    portrait(Sora,ctx,", """
    if(debut===undefined)debut=now;
    const n=Math.min(11,Math.floor((now-debut)/4000));
    if(n!==shot){
        shot=n;
        const key=KEYS[n];
        expression.call(Sora,{key,seconds:6},performance.now());
        if(B3.motionId!==IDS[n])throw Error("Unexpected B3 cue "+key);
        caption=[(n<9?"0":"")+(n+1)+"/12",key,B3.motionId];
    }
""".replace("KEYS", json.dumps(KEYS)).replace("IDS", json.dumps(IDS))),
    ]:
        if app.count(marker) != 1:
            raise ValueError("Update recording hook for " + marker)
        app = app.replace(marker, insert + marker)
    script = folder / "Sora.js"
    script.write_text(app)
    replacements = {"zclaw/Sora.js": script, "layers/b3.rig": layers / "b3.rig",
                    "layers/b3.parts": layers / "b3.parts"}
    extras = image.extras(build)
    for i, arg in enumerate(extras):
        dest = arg.partition("=")[2]
        if dest in replacements:
            extras[i] = f"{replacements.pop(dest)}={dest}"
    if replacements:
        raise ValueError(f"Missing SD entries {replacements}")
    sd = folder / "test.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "-B", build, "--emu", "--no-music",
                    "--no-firmware", "--set", "power.dim_s=0", "--set", "power.sleep_s=0",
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
            for i in range(50 * FPS):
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
            raise RuntimeError("Expected 12 different captions")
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
    parser.add_argument("-o", type=Path, default=Path("build/b3/B3-all.mp4"))
    args = parser.parse_args()
    args.o.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="b3-record-") as tmp:
        folder = Path(tmp)
        capture(args.B, card(args.B, folder, args.layers), folder / "take.rgb")
        encode(folder / "take.rgb", args.o)
    print(args.o)
