"""Build the nine B3R5 motion tracks for the live zclaw portrait."""
import json
from cmath import phase
import struct
import sys
from pathlib import Path
from bake import HERE, Pose, rig, encode

DANCES = ("A02", "A02B", "A05", "A06", "A07")

def tracks():
    rig.akimbo = False
    rig.orbit = True
    rig.gaze_mode = "B"
    rig.contacts = json.loads((HERE/'anchors.json').read_text())
    yield [rig.clothing(rig.projection(i, rig.camera(i)), rig.camera(i)) for i in range(48)]
    rig.akimbo = True
    rig.weight = json.loads((HERE/"akimbo.json").read_text())
    yield [rig.clothing(rig.projection(i, 0), 0) for i in range(48)]
    rig.akimbo = False
    rig.weight = json.loads((HERE/"weight.json").read_text())
    for name in ("A03-physics", "A11", *DANCES):
        view = int(name=="A11")
        frames = json.loads((HERE/"takes"/(name+".json")).read_text())
        poses = [Pose(name, frames, i, view, name=="A03-physics") for i in range(len(frames))]
        if name in DANCES:
            for pose in poses:
                for j in range(2):
                    # D2 paths already include the projected grip. Only A05
                    # needs the beat-height correction on top of that.
                    if not pose.lock[j]:
                        pose.keys[7+j] = (pose.keys[7+j][0], phase(pose.hand_offset[j]))
        yield [pose.keys for pose in poses]

if __name__ == "__main__":
    result = bytearray()
    for i, poses in enumerate(tracks()):
        view = int(i==3)
        clip = encode(poses, view, False, False, True)
        result.extend(struct.pack("<H", len(clip)))
        result.extend(clip)
    out = Path(sys.argv[1]) if len(sys.argv)>1 else HERE.parents[2]/"examples/zclaw/avatar/layers/b3.rig"
    out.write_bytes(result)
