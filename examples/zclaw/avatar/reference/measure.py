"""In the generated test tree, run with -B build/strip --portraits."""
from pathlib import Path
import os
import re
import statistics
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import demo


def measure(emu, token, pilot):
    light=os.environ.get("AVATAR_SORA_LIGHT","day")
    assert light in ("day","night","morning","evening")
    assert demo.send(token,dict(scene=2,daylight=light,visible=False))["scene"]=="avatar_sora"
    deadline=time.monotonic()+45
    while "strip: n=67 " not in emu.log:
        if "strip: ERROR" in emu.log or time.monotonic()>deadline:
            print(emu.log[-1800:])
            raise RuntimeError("incomplete or mismatched frame")
        time.sleep(.1)
    assert "strip: examples=1" in emu.log
    assert "strip: ERROR" not in emu.log
    rows=re.findall(r"strip: n=(\d+) cmds=(\d+) us=([0-9,]+)",emu.log)
    assert [int(row[0]) for row in rows] == list(range(68))
    data=[list(map(int,r[2].split(","))) for r in rows[4:]]
    assert all(len(r)==7 for r in data)
    paint=list(map(int,re.findall(r"strip: paint=(\d+)",emu.log)))
    assert len(paint)==68
    print("paint_us",statistics.median(paint[4:]),"p95",sorted(paint[4:])[60],
          "commands",statistics.median(int(r[1]) for r in rows[4:]))
    demo.czrun.write_png(demo.out/"strip.png",demo.pixels(emu),320,170,2)
    for i,label in enumerate(["original","full","4x4","8x4","16x4","32x4","64x2"]):
        base=0 if i<2 else 1
        values=sorted(r[i] for r in data)
        ratio=statistics.median(r[i]/r[base] for r in data)
        print(label,"median_us",statistics.median(values),"p95_us",values[60],
              "paired_pct",round((ratio-1)*100,2),"slower",sum(r[i]>r[base] for r in data),flush=True)


if __name__=="__main__":
    demo.portraits=measure
    demo.main()
