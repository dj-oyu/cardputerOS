"""Record the live avatar_cat zclaw UI offline on Linux/WSL. Run from the repo root."""
import argparse
import hashlib
import json
import signal
import subprocess
import sys
import time
from pathlib import Path
from types import SimpleNamespace

sys.path[:0] = ["examples/zclaw", "tools/emu"]
import czrun
import image


SIZE = 320 * 170 * 2


def card(build, folder, live, steam, fps):
    src = Path("examples/zclaw/avatar/characters/avatar_cat.js").read_text()
    marker = "    native=ctx.height===108 && globalThis.zclawCatFrame?.(skin,t,yaw,stage,age);"
    assert src.count(marker)==1
    src = """import {readFileSync} from "node:fs";
let start;
const shots=JSON.parse(readFileSync("/sd/zclaw/angles.json","utf8"));
""" + src.replace(marker, """
    if(start===undefined)start=t;
    const n=Math.min(shots.length-1,Math.floor((t-start)/.25));
    const shot=shots[n];
    native=globalThis.zclawCatFrame(shot[0],shot[4],shot[1],shot[2],shot[3]);
    if(!native)throw Error("avatar_cat unavailable");
    ctx.fillRect(2,100,2,1,0x38c8a8);ctx.fillRect(4,100,1,1,0xe80000+n*8);
""")
    (folder/"avatar_cat.js").write_text(src)
    replacements = {"zclaw/characters/avatar_cat.js":folder/"avatar_cat.js"}
    if live:
        app = Path("examples/zclaw/chat_ui.js").read_text()
        marker = "    if(avatar.exchange)avatar.exchange(busy,performance.now()<speaking);"
        assert app.count(marker)==1
        app = app.replace("function animate(ctx,now){","let debut,previous=-1;function animate(ctx,now){")
        app = app.replace(marker, """
    if(debut===undefined)debut=now;
    const sec=(now-debut)*.001;
    const i=/*AVATAR_CAT_CUE*/;
    if(i!==previous){
        previous=i;
        const key=["calm","think","happy","smug","puzzled","focus","calm"][i];
        expression.call(avatar,{key,seconds:1},performance.now());
        caption=[["福猫","思考中…","回答","猫紳士","京劇猫面","蒸気獅子","福猫"][i]];
    }
    avatar.exchange(i===1,i===2);
""")
        cue = "5" if steam else "sec<2?0:sec<5.6?1:sec<7.5?2:sec<10?3:sec<12.5?4:sec<16?5:6"
        app=app.replace("/*AVATAR_CAT_CUE*/",cue)
        (folder/"chat_ui.js").write_text(app)
        replacements={"zclaw/chat_ui.js":folder/"chat_ui.js"}
    extras = image.extras(build)
    for i, arg in enumerate(extras):
        dest = arg.partition("=")[2]
        if dest in replacements:
            extras[i] = f"{replacements.pop(dest)}={dest}"
    if replacements:
        raise ValueError(f"Missing SD entries {replacements}")
    # Keep only our disposable test card. Mesh and pose changes bypass the JS build.
    digest = hashlib.sha256(Path(__file__).read_bytes())
    digest.update(bytes([live,steam,fps]))
    for name in ["kernel8.img","apps/czgit.app"]:
        digest.update((build/name).read_bytes())
    for path in sorted(Path("examples/zclaw").rglob("*.js")):
        digest.update(str(path).encode())
        digest.update(path.read_bytes())
    sd = folder / "test.img"
    stamp = folder / "ready"
    if stamp.exists() and sd.exists() and stamp.read_text()==digest.hexdigest():
        return sd, stamp, digest.hexdigest()
    stamp.unlink(missing_ok=True)
    subprocess.run([sys.executable, "tools/mkimage.py", "-B", build, "--emu", "--no-music",
                    "--no-firmware", "--set", "zclaw.skin=6", "--set", f"zclaw.fps={fps}", "--set", "power.dim_s=0", "--set", "power.sleep_s=0",
                    "--extra", "lib/node/sd=tools/node", *extras, "-o", sd], check=True, timeout=90)
    return sd, stamp, digest.hexdigest()


def capture(build, sd, folder, shots, live):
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

        if live:
            start=time.monotonic()
            with (folder/"live.rgb").open("wb") as out:
                for i in range(18*30):
                    time.sleep(max(0,start+i/30-time.monotonic()))
                    if emu.proc.poll() is not None or "unavailable" in emu.log:
                        raise RuntimeError(emu.log[-1200:])
                    out.write(emu.mm[czrun.OFF_FB:czrun.OFF_FB+SIZE])
            return
        for i in range(len(shots)):
            deadline=time.monotonic()+6
            marker = bytes.fromhex("553e553e") + (0xe800+i).to_bytes(2,"little")
            while True:
                fb = emu.mm[czrun.OFF_FB:czrun.OFF_FB+SIZE]
                if marker in fb:
                    (folder/f"{i:02}.rgb").write_bytes(fb)
                    break
                if time.monotonic()>deadline or emu.proc.poll() is not None:
                    (folder/"error.rgb").write_bytes(fb)
                    raise RuntimeError(emu.log[-1500:])
                time.sleep(.02)
    finally:
        signal.alarm(0)
        emu.finish()
        (folder/"guest.log").write_text(emu.log)


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("-B",type=Path,default=Path("build/zclaw"))
    parser.add_argument("-o",type=Path,default=Path("build/avatar_cat-shots"))
    parser.add_argument("--skins",type=int,nargs="+",default=[0,1,5,9,2])
    parser.add_argument("--angles",type=float,nargs="+",default=[0,.78,1.57,2.42])
    parser.add_argument("--time",type=float,default=.44)
    parser.add_argument("--no-stars",action="store_true")
    parser.add_argument("--live",action="store_true")
    parser.add_argument("--steam",action="store_true",help="hold the steam lion for the whole live recording")
    parser.add_argument("--fps",type=int,choices=(15,30),default=15,help="avatar update limit on the disposable SD")
    args=parser.parse_args()
    if args.steam:
        args.live=True
    start=time.monotonic()
    shots=[[skin,a,0,0] for skin in args.skins for a in args.angles]
    if not args.no_stars:
        shots.extend([[1,0,1,k*.3] for k in range(6)]+[[1,0,2,t] for t in (.45,1.1)])
    args.o.mkdir(parents=True,exist_ok=True)
    if len(shots)>32:
        parser.error("At most 32 poses per pass")
    for shot in shots:
        shot.append(args.time)
    folder=args.B/("avatar_cat-live" if args.live else "avatar_cat-preview")
    folder.mkdir(exist_ok=True)
    sd,stamp,key=card(args.B,folder,args.live,args.steam,args.fps)
    stamp.unlink(missing_ok=True)
    cues=folder/"angles.json"
    cues.write_text(json.dumps(shots,allow_nan=False))
    for path,dest in [(cues,"zclaw/angles.json")]+[
        (Path("examples/zclaw/avatar/sketch")/shader,"zclaw/"+shader)
        for shader in ("avatar_cat.glsl","steam.glsl")]+[
        (Path(f"examples/zclaw/avatar/layers/avatar_cat-{i}.mesh"),f"layers/avatar_cat-{i}.mesh")
        for i in (set([0,1,2,5,9]) if args.live else {pose[0] for pose in shots})
    ]:
        subprocess.run(["mcopy","-o","-i",f"{sd}@@1048576",path,"::/"+dest],check=True)
    capture(args.B,sd,args.o,shots,args.live)
    stamp.write_text(key)
    if args.live:
        subprocess.run(["ffmpeg","-y","-v","error","-f","rawvideo","-pix_fmt","rgb565le",
                        "-s","320x170","-r","30","-i",args.o/"live.rgb","-vf",
                        "scale=1280:680:flags=neighbor,format=yuv420p","-c:v","libx264","-crf","14",
                        args.o/"live.mp4"],check=True)
        sys.exit(0)
    (args.o/"shots.json").write_text(json.dumps(shots))
    print(f"{len(shots)} shots in {time.monotonic()-start:.2f}s")
    with (args.o/"sheet.png").open("wb") as out:
        subprocess.run(["ffmpeg","-v","error","-f","rawvideo","-pix_fmt","rgb565le",
                        "-s","320x170","-i","-","-vf",
                        f"crop=148:108:138:8,scale=296:216:flags=neighbor,tile=4x{(len(shots)+3)//4}",
                        "-frames:v","1","-f","image2pipe","-c:v","png","-"],
                       input=b"".join((args.o/f"{i:02}.rgb").read_bytes() for i in range(len(shots))),
                       check=True,stdout=out)
