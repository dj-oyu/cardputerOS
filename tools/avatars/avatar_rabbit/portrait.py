"""Build the nine B3R5 motion tracks for the live zclaw portrait."""
import json
from cmath import phase
from math import atan2
import struct
import sys
from pathlib import Path
from bake import HERE, Pose, rig, encode

DANCES = ("A02", "A02B", "A05", "A06", "A07")

def tracks(dances=DANCES):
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
    for name in ("A03-physics", "A11", *dances):
        view = int(name=="A11")
        frames = json.loads((HERE/"takes"/(name+".json")).read_text())
        poses = [Pose(name, frames, i, view, name=="A03-physics") for i in range(len(frames))]
        if name in dances:
            for i,pose in enumerate(poses):
                for j in range(2):
                    if name=="A15" and j==0:
                        # Round the parent translations first. Otherwise
                        # their residual shifts the pinned hand by a texel.
                        def snap(z):
                            return complex(round(z.real*16),round(z.imag*16))/16
                        chain=[pose.keys[k][0] for k in (1,3,5,7)]
                        pose.keys[7]=(snap(sum(chain))-sum(map(snap,chain[:3])),0)
                    elif name=="A14":
                        # Rotate the horizontal open hand about the wrist
                        # using the measured world direction of local -Z.
                        w,x,y,z=frames[i]["palm"+"LR"[j]][3:]
                        angle=atan2(1-2*(x*x+y*y),-2*(x*z+w*y)*(2*j-1))*(2*j-1)
                        pose.keys[7+j]=(pose.keys[7+j][0], angle)
                    elif not pose.lock[j]:
                        pose.keys[7+j] = (pose.keys[7+j][0], phase(pose.hand_offset[j]))
        yield [pose.keys for pose in poses]

def pack(dances=DANCES):
    result = bytearray()
    for i, poses in enumerate(tracks(dances)):
        view = int(i==3)
        clip = encode(poses, view, False, False, True)
        result.extend(struct.pack("<H", len(clip)))
        result.extend(clip)
    return result


if __name__ == "__main__":
    result = pack()
    out = Path(sys.argv[1]) if len(sys.argv)>1 else HERE.parents[2]/"examples/zclaw/avatar/layers/avatar_rabbit.rig"
    out.write_bytes(result)
