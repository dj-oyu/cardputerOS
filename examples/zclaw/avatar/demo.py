"""QEMU avatar preview. From repo root: python3 examples/zclaw/avatar/demo.py -B build/claw --record"""
import argparse
import json
import secrets
import sys
import subprocess
import time
import tempfile
from array import array
from pathlib import Path
from urllib.request import Request, urlopen
from types import SimpleNamespace

sys.path.insert(0, "tools/emu")
import czrun

here = Path(__file__).resolve().parent
out = Path("build/avatars")
out.mkdir(exist_ok=True, parents=True)
codes = ["avatar_fox","avatar_jelly","avatar_sora","avatar_rabbit","avatar_denjiro","avatar_bon","avatar_cat","Chibi"]


def card(b,sd,key=None,stage=False,config=None):
    extras = ["--extra",f"{here}/Companion.js=apps/Companion/main.js","--extra","lib/node/sd=tools/node"]
    for folder in ("characters", "shared"):
        extras += ["--extra", f"{here}/{folder}=apps/Companion/{folder}"]
    if key:
        extras += ["--extra",f"{key}=avatar.key"]
    if config:
        extras += ["--extra",f"{config}=zclaw/config.json"]
    extras += ["--extra",f"{here}/layers/avatar_rabbit.rig=layers/avatar_rabbit.rig","--extra",f"{here}/layers/avatar_rabbit.parts=layers/avatar_rabbit.parts"]
    for sprite in sorted((here/"layers").glob("*.spr")):
        if sprite.name not in ("avatar_sora.spr","avatar_bon.spr","phone.spr"):
            extras += ["--extra",f"{sprite}=layers/{sprite.name}"]
    if stage:
        extras += ["--extra",f"{here}/README.md=portrait.mode"]
    subprocess.run([sys.executable,"tools/mkimage.py","--emu","--no-music","--no-firmware",
                    "--set","ssh.enabled=0","--set","net.ntp_auto=0","--set","net.ip=10.0.2.15",
                    "--set","power.sleep_s=0","--set","power.dim_s=0","-B",b,"-o",sd,*extras],check=True)


def send(token,obj):
    data=json.dumps(obj).encode()
    req=Request("http://127.0.0.1:18117/",data,{"X-Avatar":token,"Content-Type":"application/json"})
    with urlopen(req,timeout=36) as res:
        return json.loads(res.read(4096))


def pixels(emu):
    return bytes(emu.mm[czrun.OFF_FB:czrun.OFF_FB+320*170*2])


def record(emu,token):
    def keys(script):
        if czrun.run_script(emu,script,5):
            raise RuntimeError(script)
    keys("key RIGHT; sleep 0.2; key RIGHT; sleep 0.2")
    def capture(f, count):
        start=time.monotonic()
        frames=[]
        for j in range(count):
            time.sleep(max(0,start+j/20-time.monotonic()))
            frames.append(pixels(emu))
        f.writelines(frames)
        return frames
    with (out/"demo.rgb").open("wb") as f:
        for i,code in enumerate(codes):
            if i:
                keys("key ENTER; sleep 0.35")
            frames=capture(f,60)
            czrun.write_png(out/(code+".png"),frames[14],320,170,2)
            print(code,len(set(frames)),"distinct frames",flush=True)
            assert len(set(frames))>5
    keys("key LEFT; sleep 0.3; type hi; sleep 0.3")
    with (out/"text.rgb").open("wb") as clip:
        capture(clip,15)
        keys("key ENTER")
        capture(clip,55)
    emu.screenshot(out/"text.png")
    if token:
        reply=send(token,{"scene":2,"text":"hello"})
        print(reply,flush=True)
        assert reply["reply"].startswith("Hi!")
        transcript=Path("build/voice/transcript.txt")
        if transcript.exists():
            with (out/"voice.rgb").open("wb") as clip:
                send(token,{"scene":1})
                time.sleep(.2)
                capture(clip,31)
                reply=send(token,{"text":transcript.read_text()})
                print(reply,flush=True)
                assert "こんにちは" in reply["reply"]
                (out/"answer.txt").write_text(reply["reply"])
                pcm=array("h",Path("build/voice/reply.pcm").read_bytes())
                levels=[min(100,round((sum(v*v for v in pcm[i:i+1200])/1200)**.5/40))
                        for i in range(0,len(pcm),1200)]
                send(token,{"levels":levels})
                frames=capture(clip,80)
                czrun.write_png(out/"voice.png",frames[9],320,170,2)
    keys(r"key HOME; sleep 0.7; serial ps -p\n; sleep 0.5")
    assert "jsapp" not in emu.log.rsplit("PPID",1)[-1] and "KERNEL PANIC" not in emu.log


def portraits(emu,token,pilot=False):
    with (out/("pilot.rgb" if pilot else "portraits.rgb")).open("wb") as video:
        for i in ([2] if pilot else [2,1,0,3,4,5]):
            assert send(token,{"scene":i})["scene"]==codes[i]
            time.sleep(.45)
            start=time.monotonic()
            frames=[]
            for j in range(120):
                time.sleep(max(0,start+j/20-time.monotonic()))
                frames.append(pixels(emu))
            video.writelines(frames)
            for n in (5,17,18,19,26,42,56,85):
                czrun.write_png(out/f"{codes[i]}-{n}.png",frames[n],320,170,2)
            print(codes[i],len(set(frames)),"distinct",flush=True)
            assert len(set(frames))>15
            # Header and caption rectangles must stay pixel-identical during motion.
            regions=[(10,10,169,119),(61,132,248,155),(24,47,130,94),
                     (205,53,307,143),(10,10,309,29),(12,133,308,155)]
            x,y,right,bottom=regions[i]
            def fixed(frame):
                return b"".join(frame[2*(320*j+x):2*(320*j+right)] for j in range(y,bottom))
            assert len({fixed(frame) for frame in frames})==1,codes[i]
    assert "KERNEL PANIC" not in emu.log


def chibi(emu,token):
    assert send(token,{"scene":codes.index("Chibi")})["scene"]=="Chibi"
    time.sleep(.4)
    frames=[]
    start=time.monotonic()
    for i in range(160):
        time.sleep(max(0,start+i/20-time.monotonic()))
        frames.append(pixels(emu))
    (out/"chibi.rgb").write_bytes(b"".join(frames))
    for i in range(6):
        x,y=10+i%3*101,10+i//3*77
        def tile(frame):
            return b"".join(frame[2*(320*j+x):2*(320*j+x+98)] for j in range(y,y+73))
        distinct=len({tile(frame) for frame in frames})
        print("Chibi",i+1,distinct,"distinct frames")
        assert distinct>10
    assert "KERNEL PANIC" not in emu.log


def sky(emu,token):
    assert send(token,{"scene":2})["scene"]=="avatar_sora"
    for hour,expected in [(4,"night"),(5,"morning"),(10,"day"),(16,"evening"),(18,"night")]:
        assert send(token,{"localMs":hour*3600000})["light"]==expected
    with (out/"sky.rgb").open("wb") as video:
        for mode,thickness,coverage,opacity,speed,seconds,label in [
            ("morning",32,54,62,2,6,"おはよう！"),
            ("day",88,80,89,2,16,""),
            ("evening",32,54,62,2,6,""),
            ("night",52,61,75,2,7,"Ready to code?")]:
            weather=dict(thickness=thickness,coverage=coverage,opacity=opacity,speed=speed)
            result=send(token,dict(daylight=mode,weather=weather,visible=bool(label),balloon=label))
            assert result["weather"]==weather and result["light"]==mode
            assert result["visible"]==bool(label) and result["balloon"]==label
            time.sleep(.5)
            start=time.monotonic()
            frames=set()
            for j in range(20*seconds):
                time.sleep(max(0,start+j/20-time.monotonic()))
                frame=pixels(emu)
                video.write(frame)
                frames.add(hash(frame))
                if j%20==4:
                    czrun.write_png(out/f"sky-{mode}-{j//20}.png",frame,320,170,2)
            print(mode,len(frames),"distinct frames",flush=True)
            assert len(frames)>seconds*12
    assert send(token,{"text":"こんにちは"})["reply"].startswith("こんにちは")
    assert "KERNEL PANIC" not in emu.log


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("-B",type=Path,required=True)
    parser.add_argument("--record",action="store_true")
    parser.add_argument("--portraits",action="store_true")
    parser.add_argument("--pilot",action="store_true")
    parser.add_argument("--sky",action="store_true")
    parser.add_argument("--chibi",action="store_true")
    parser.add_argument("--offline",action="store_true")
    parser.add_argument("--config",type=Path,help="ZClaw webhook config for the interactive panel")
    args=parser.parse_args()
    if args.chibi and (args.config or args.record or args.offline or args.sky or args.portraits or args.pilot):
        parser.error("--chibi requires its own bridge session")
    if args.config and (args.record or args.offline or args.sky or args.portraits or args.pilot):
        parser.error("--config is only for interactive use")
    args.portraits |= args.pilot
    if args.sky and (args.portraits or args.record or args.offline):
        parser.error("--sky requires its own bridge session")
    if args.portraits and (args.offline or args.record):
        parser.error("--portraits requires its own bridge session")
    with tempfile.TemporaryDirectory(dir=out) as temp:
        token=None if args.offline else secrets.token_hex(18)
        sd=out/"demo.img" if not token else Path(temp)/"guest.img"
        key=Path(temp)/"avatar.key"
        if token:
            key.write_text(token)
        card(args.B,sd,key if token else None,token and not args.record,args.config)
        opts=SimpleNamespace(kernel=str(args.B/"kernel8.img"),sd=str(sd),audio=None,audio_fast=False,
            no_pv=False,battery=80,gdb=False,qemu="qemu-system-aarch64",qemu_arg=[],scale=2,
            net=bool(token),net_link_up=bool(token),ssh_port=0,helper=None,trace_net=False,quiet=False,
            hostfwd=["tcp:127.0.0.1:18117-:8117"] if token else [])
        emu=czrun.Emu(opts)
        try:
            emu.start()
            script=r"wait boot complete; sleep 1; serial jsapp /sd/apps/Companion/main.js\n; wait UI mounted"
            if czrun.run_script(emu,script,25):
                raise RuntimeError("boot")
            emu.screenshot(out/"boot.png")
            assert "UI mounted" in emu.log
            if args.chibi:
                chibi(emu,token)
            elif args.sky:
                sky(emu,token)
            elif args.portraits:
                portraits(emu,token,args.pilot)
            elif args.record or args.offline:
                record(emu,token)
            else:
                from panel import serve
                send(token,{"scene":2})
                serve(emu,token,send,pixels)
        finally:
            emu.finish()


if __name__=="__main__":
    main()
