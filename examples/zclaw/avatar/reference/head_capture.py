"""Capture avatar_sora (optionally --skin) or avatar_fox (--fox) with frame IDs on the left."""
from pathlib import Path
import shutil
import sys
import tempfile
import time

src = Path(__file__).resolve().parents[1]
out = Path("build/avatars")
out.mkdir(parents=True, exist_ok=True)


def capture(emu, token, pilot):
    assert demo.send(token, dict(scene=index, daylight="night", visible=False))["scene"] == demo.codes[index]
    frames = {}
    deadline = time.monotonic() + 40
    while len(frames) < 180 and time.monotonic() < deadline:
        frame = demo.pixels(emu)
        # White/black ID and its complement, at both ends of the scan.
        def read(y):
            return sum((frame[2*(320*y+8+i*2)+1] == 255) << i for i in range(16))
        code = read(8)
        n = code & 255
        if n < 180 and (code >> 8) == (255-n) and read(161) == code:
            frames[n] = frame
        time.sleep(.005)
    if len(frames) != 180:
        raise RuntimeError(f"missing {sorted(set(range(180))-frames.keys())}")
    (out/("skin.rgb565" if skin else "fox.rgb565" if index==0 else "head.rgb565")).write_bytes(b"".join(frames[i] for i in range(180)))
    print("Captured 180 numbered QEMU frames")


if __name__ == "__main__":
    skin = "--skin" in sys.argv
    index = 0 if "--fox" in sys.argv else 2
    if index == 0:
        sys.argv.remove("--fox")
    if skin:
        sys.argv.remove("--skin")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        d = Path(tmp).resolve()
        for folder in ("characters","shared","layers"):
            shutil.copytree(src/folder,d/folder)
        if skin:
            path = d/"shared/portrait.js"
            js = path.read_text()
            marker = "const p=slots[rig[n+4]];"
            assert js.count(marker)==1
            path.write_text(js.replace(marker,marker+' if(p.kind!=="skin")continue; c.clear(0);'))
        shutil.copy2(src/"README.md",d)
        (d/"demo.py").write_text((src/"demo.py").read_text().replace("18117","18132"))
        app = (src/"Companion.js").read_text()
        if index==2:
            app=app.replace("const scenes=", "avatar_sora.draw=avatar_sora.drawRange; avatar_sora.blink=null; delete avatar_sora.restMouth;\nconst scenes=")
        assert "const t=(time-origin)*.001;" in app
        app = app.replace("function animate(ctx,time){","let sample=0;\nfunction animate(ctx,time){")
        app = app.replace("const t=(time-origin)*.001;", """const n=sample%180;
    const t=index===2?n/20:(time-origin)*.001;""")
        app = app.replace("if(art)portrait(scene,ctx,t,m);","""if(art){
        portrait(scene,ctx,t,m);
        if(index===2){
            const bits=n|((255-n)<<8);
            for(let i=0;i<16;i++){
                const color=bits&(1<<i)?0xffffff:0;
                ctx.fillRect(i*2,0,2,1,color);
                ctx.fillRect(i*2,153,2,1,color);
            }
            sample++;
        }
    }""")
        (d/"Companion.js").write_text(app.replace("index===2",f"index==={index}"))
        sys.path.insert(0,str(d))
        import demo
        demo.portraits = capture
        sys.argv.append("--pilot")
        demo.main()
