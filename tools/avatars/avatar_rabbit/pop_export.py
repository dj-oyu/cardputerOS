"""Append optional studies to a verified staging tree, never to the release folder."""
import json
import sys
from pathlib import Path
from extract import extract
from round_study import dance_export
import portrait
import portrait_parts


def wave_preview(scene):
    """Open the hands on the review mesh only. Reuse the simulated wrist joints."""
    import xml.etree.ElementTree as ET
    model = ET.parse(scene / "a14-muscles.xml")
    for side in "LR":
        palm = model.find(f".//body[@name='palm{side}']")
        for old in palm.findall("geom"):
            palm.remove(old)
        def geom(**shape):
            ET.SubElement(palm, "geom", rgba=".96 .976 1 1", contype="0",
                          conaffinity="0", **shape)
        geom(type="ellipsoid", size=".021 .044 .045", pos="0 0 -.032")
        for y, tip in zip((-.030,-.010,.010,.030), (.121,.127,.121,.109)):
            geom(type="capsule", size=".0105", fromto=f"0 {y} -.05 0 {y} -{tip}")
        geom(type="capsule", size=".013", fromto="0 -.021 -.018 0 -.052 -.074")
    model.write(scene / "a14-preview.xml")


def verify_isolation(scene):
    import numpy as np
    import xml.etree.ElementTree as ET
    frames=json.loads((scene/"level15-baked.json").read_text())
    targets=json.loads((scene/"level15.json").read_text())
    hands=np.array([f["palmL"] for f in frames])
    pin=np.array(targets[0]["palmL"])
    mm=250*np.linalg.norm(hands[:,:3]-pin[:3],axis=1)
    q=pin[3:]/np.linalg.norm(pin[3:])
    angle=np.degrees(2*np.arccos(np.clip(abs(hands[:,3:]@q),0,1)))
    excursion=np.ptp([f["armL"][0] for f in frames])
    if len(frames)!=96 or mm.max()>1 or angle.max()>.25 or excursion<.7:
        raise ValueError("A15: wrist drift or missing shoulder travel")
    print("A15 wrist max error (mm, deg)",mm.max(),angle.max())

    # Align the preview hand with the simulated wrist and palm axes.
    model=ET.parse(scene/"avatar_rabbit.xml")
    palm=model.find(".//body[@name='palmL']")
    for old in palm.findall("geom"):
        palm.remove(old)
    for x,tip in zip((.030,.010,-.010,-.030),(.121,.127,.121,.109)):
        ET.SubElement(palm,"geom",type="capsule",size=".0105",
                      fromto=f"{x} 0 -.05 {1.25*x} 0 -{tip}",rgba=".96 .976 1 1",contype="0",conaffinity="0")
    ET.SubElement(palm,"geom",type="ellipsoid",size=".044 .021 .045",
                  pos="0 0 -.032",rgba=".96 .976 1 1",contype="0",conaffinity="0")
    ET.SubElement(palm,"geom",type="capsule",size=".013",
                  fromto=".021 0 -.018 .052 -.01 -.074",rgba=".96 .976 1 1",contype="0",conaffinity="0")
    model.write(scene/"a15-preview.xml")


def verify_wave(scene):
    """Check the simulated crest before converting its rotations to sprites."""
    import numpy as np
    frames = json.loads((scene / "level14-baked.json").read_text())
    heights = []
    tip_x = []
    for frame in frames:
        arms = []
        tips = []
        for side in "LR":
            wrist = frame["palm"+side]
            w, x, y, z = wrist[3:7]
            tips.append(wrist[0]-1.1*(x*z+w*y))
            tip = wrist[2] - .55*(1-2*(x*x+y*y))
            arms.append([tip, wrist[2], frame["fore"+side][2], frame["arm"+side][2]])
        # A skull rotation alone must not count as a cervical lean.
        lift = arms[1][3]-arms[0][3]
        shift = frame["neck"][0]-frame["body"][0]
        if abs(lift) > .20 and np.sign(lift)*shift < .055:
            raise ValueError(f"A14 frame {len(heights)}: neck stayed over collar")
        heights.append(arms[0]+arms[1][::-1])
        tip_x.append(tips)
    for sweep in np.array(tip_x).reshape(4,24,2):
        # Shoulder transfer covers samples 9..15 in either direction.
        drift = np.ptp(sweep[9:16], axis=0)
        if np.max(drift) > .035 or np.ptp(sweep, axis=0).max() > .10:
            raise ValueError(f"A14 fingertip drift: {drift}")
    for i, segment in enumerate(np.array(heights).reshape(4,24,8)):
        if i%2:
            segment = segment[:,::-1]
        # Neutral is one straight line, including the hand. Check slopes
        # independently of the small residual from the joint controllers.
        rest = segment[0]
        slopes = np.diff(rest)/[.55,.707,.734,1.,.734,.707,.55]
        if max(np.ptp(slopes[:3]),np.ptp(slopes[-3:])) > .025:
            raise ValueError(f"A14 passage {i}: bent resting arm {slopes}")
        segment = segment-rest
        # Shoulders cross once and share the lift over several samples.
        balance = segment[10:15,4]-segment[10:15,3]
        if np.any(np.diff(balance)<=0) or np.max(np.diff(balance))>.17:
            raise ValueError(f"A14 passage {i}: abrupt shoulder transfer {balance}")
        peaks = segment.argmax(axis=0)
        if np.any(np.diff(peaks)<=0) or np.min(np.ptp(segment,axis=0))<.27:
            raise ValueError(f"A14 passage {i}: missing or out-of-order crest {peaks}")
        for t, row in enumerate(segment):
            # Passive joints may flex below the main crest.
            active = np.flatnonzero(row > max(.08, .55*row.max()))
            if (2<=t<=22 and not len(active)) or np.any(np.diff(active)>1):
                raise ValueError(f"A14 passage {i}, frame {t}: split or lost crest {row}")
        print("A14 passage", i, "peaks", peaks)


if __name__ == "__main__":
    scene = Path(sys.argv[1]).resolve()
    if scene != Path.cwd() / "studio/avatar_rabbit-Final":
        raise SystemExit("Use rebuild.py --pop")
    release = "--release" in sys.argv
    extra = {"A"+name.removeprefix("level"):name for name in sys.argv[2:] if name!="--release"}
    if "A14" in extra:
        verify_wave(scene)
        wave_preview(scene)
    if "A15" in extra:
        verify_isolation(scene)
    extract(scene, extra)
    dance_export(scene, Path("anatomy"), studies=extra)
    dances = portrait.DANCES + tuple(extra)
    layers = Path("examples/zclaw/avatar/layers")
    preview = layers if release else Path("pop")
    if release:
        layers=Path("base")
    preview.mkdir(exist_ok=True)
    wall=Path("parallel") if release else None
    parts = portrait_parts.build(dances,wall)
    tracks = portrait.pack(dances)
    if wall:
        tracks.extend((wall/"A15.rig").read_bytes())
    for ext, data in [("parts", parts), ("rig", tracks)]:
        name = "avatar_rabbit."+ext
        original = (layers/name).read_bytes()
        if not data.startswith(original):
            raise ValueError(f"Study changed existing {name}")
        if "A15" in extra and ext=="rig":
            import numpy as np
            at=len(original)
            for key in extra:
                size=int.from_bytes(data[at:at+2],"little")
                if key=="A15":break
                at+=2+size
            rows=np.frombuffer(data[at+23:at+2+size],dtype="<i2").reshape(96,-1)
            palm=rows[:,0:2]+rows[:,4:6]+rows[:,8:10]
            if np.any(palm!=palm[0]) or np.any(rows[:,10]):
                raise ValueError("A15 quantization moved fixed hand")
        if "A13" in extra:
            # B3R5 has a 2-byte size and 21-byte header. Check the shipped
            # representation, including the two per-frame grip indices.
            at = len(original)
            if ext == "rig":
                for key in extra:
                    size = int.from_bytes(data[at:at+2], "little")
                    if key == "A13":break
                    at += 2+size
                raw = data[at+23:at+2+size]
            else:
                at += 192*tuple(extra).index("A13")
                raw = data[at:at+192]
            stride, remainder = divmod(len(raw), 96)
            if remainder or not stride:
                raise ValueError(f"Unexpected A13 {name} layout")
            for start in range(6, 96, 24):
                held = raw[start*stride:(start+1)*stride]
                if raw[start*stride:(start+4)*stride] != held*4:
                    raise ValueError(f"A13 {name} drift during freeze at {start}")
        (preview/name).write_bytes(data)
        print(name, "added", len(data)-len(original), "bytes")
