"""Measure presented frames with CZ_FRAME_STATS on a private QEMU SD."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
b = parser.parse_args().B
shots = b / "frames"
shots.mkdir(exist_ok=True)


def run(steps):
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b/"kernel8.img",
                             "--sd", card, "--timeout","35","--run",
                             "wait boot complete; sleep 1; " + "; ".join(steps).replace("@", str(shots)+"/")],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = result.stdout.decode(errors="replace").replace("\r","")
    print(log[log.find("boot complete"):],flush=True)
    result.check_returncode()
    return log


with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp)/"bench.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu","--no-music","--no-firmware",
                    "-B", b, "-o", card, "--extra", f"{b}/tools/typescript=tools/typescript",
                    "--extra","lib/node/sd=tools/node","--extra","examples/node/Gauge.tsx=Gauge.tsx"],check=True)
    log = run([r"serial tsc /sd/Gauge.tsx /sd/gauge.js\n; sleep 10"])
    assert "JavaScript saved" in log
    fat = str(card)+"@@1048576"
    code = subprocess.check_output(["mtype","-i",fat,"::gauge.js"]).decode()
    assert "fps: 30" in code and "if (first)" in code
    steps = ["wait boot log saved"]
    for mode, rate in [("dirty",15),("dirty",30),("dirty",60),("full",60),("cycles",60)]:
        src = code.replace("fps: 30",f"fps: {rate}")
        if mode=="full":
            src = src.replace("if (first)", "if (true)")
            src = src.replace("const next =", "bars = 0; const next =")
            assert "bars = 0; const next =" in src
        if mode=="cycles":
            # Positive control: unreachable cycles exercise JS_RunGC.
            src = src.replace("if (first)", "const junk = new Array(2048).fill(0); junk[0] = junk; if (first)")
        name = mode+str(rate)
        path = Path(tmp)/(name+".js")
        path.write_text(src)
        subprocess.run(["mcopy","-i",fat,path,"::"+path.name],check=True)
        steps += [fr"serial jsapp /sd/{name}.js\n; sleep 1; shot @{name}.png",
                  f"waitnew hz={rate} frames=120; shot @{name}-end.png; key HOME; sleep 0.7"]
    log = run(steps+[r"serial ps -p\n; sleep 0.5"])
    assert "jsapp" not in log.rsplit("PPID",1)[-1]
    rows = [dict((k,int(v)) for k,v in re.findall(r"(\w+)=(\d+)",line))
            for line in log.splitlines() if "frames=120" in line]
    assert len(rows)==5
    for row in rows:
        print(row, "FPS", round(120000000/row["us"],3))
    assert rows[2]["pixels"] < rows[3]["pixels"]
    assert rows[4]["gc"] > 0 and rows[4]["alloc"] >= 120
    for row in rows[:4]:
        assert not (row["alloc"] or row["realloc"] or row["gc"])
        assert not (row["vm"] or row["ui"])
        assert row["start"] == row["end"]
    # One-shot callbacks, cancellation, idle panel, wake and shutdown.
    path = Path(tmp)/"sleep.js"
    path.write_text("""
let frames=0, raf=0, last=0;
const old = new OffscreenCanvas(16,16);
const closed = old.getContext("2d");
old.close();
const next = new OffscreenCanvas(16,16);
let rejected=false;
try { closed.clear(0); } catch { rejected=true; }
if (!rejected) throw Error("Stale layer");
next.close();
function check(t) {
    if(t<=last) throw Error("Timestamp");
    last=t;
    if(++raf<3) requestAnimationFrame(check);
}
const id=requestAnimationFrame(()=>{throw Error("Canceled");});
cancelAnimationFrame(id);
requestAnimationFrame(check);
export default function App(){
    return UI.createElement(Canvas,{width:96,height:60,fps:30,onFrame(c,t){
        if(++frames===5 && raf!==3) throw Error("RAF count");
        c.clear(0x102138);
        c.fillCircle(10+frames%72,30,6,0x69dcc9);
    }});
}
""")
    subprocess.run(["mcopy","-i",fat,path,"::sleep.js"],check=True)
    log=run([r"serial jsapp /sd/sleep.js\n; wait UI mounted; sleep 0.7; shot @before.png",
             r"serial power sleep\n; sleep 5; serial power wake\n; sleep 0.7; shot @after.png",
             r"wait hz=30 frames=120; key HOME; sleep 1; serial ps -p\n; sleep 0.5"])
    span=int(re.search(r"frames=120 us=(\d+)",log)[1])
    assert span > 8000000 and (shots/"before.png").read_bytes() != (shots/"after.png").read_bytes()
    assert "jsapp" not in log.rsplit("PPID",1)[-1]
    print("RAF, sleep, resume and teardown passed")
