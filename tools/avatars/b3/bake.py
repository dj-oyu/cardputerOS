"""Lower the editable B3 rig to CardputerOS motion and batched vector paths."""
import argparse
import json
from pathlib import Path
import struct

import dual as rig
import make_parts as art
from reel import Pose, clips

HERE = Path(__file__).resolve().parent
BONES = 18


def capture(draw, arg, transform=(0, 0)):
    rig.begin()
    draw(arg)
    pos, angle = transform
    result = []
    for fill, stroke, width, path, closed in art.layer["paths"]:
        points = []
        for cmd in path:
            for x, y in zip(cmd[::2], cmd[1::2]):
                p = pos + complex(x, y) * rig.unit(angle)
                points.extend((round(p.real, 5), round(p.imag, 5)))
        # These parts are convex polygons or have one leading quadratic.
        curve = len(path[1]) == 4
        if any(len(cmd) != 2 for cmd in path[2:]):
            raise ValueError("Unsupported curve in " + draw.__name__)
        if draw == art.buckle_shape and len(path) == 24 and angle == 0 and stroke < 0:
            # Keep the two concentric ellipses as native ovals.
            result.append([fill, stroke, width, closed, curve,
                           [pos.real, pos.imag, path[0][0], path[6][1]]])
        else:
            result.append([fill, stroke, width, closed, curve, points])
    return result


def sleeve():
    # Lower the three editable parts to one vertex stream. Axial coordinates
    # are affine in the projected length and the foreshortening of the rim.
    def shape(length, depth):
        band = rig.LimbBand(0, length, .52, 158, 29)
        band.depth = depth
        return sum((capture(draw, band, (.52 * length, 0)) for draw in
                    (art.sleeve_shape, art.piping_shape, art.upper_arm_shape)), [])
    base = shape(0, 0)
    for path, long, bent in zip(base, shape(100, 0), shape(0, 1)):
        xy = path[-1]
        path.append([round((x-y)/100, 5) for x, y in zip(long[-1], xy)])
        path.append([round(x-y, 5) for x, y in zip(bent[-1], xy)])
    return base


def bake(clip, view, out):
    frames = json.loads((HERE/'takes'/(clip+'.json')).read_text())
    poses = [Pose(clip, frames, i, view) for i in range(len(frames))]
    template = poses[0].keys
    if rig.parents[BONES:] != (15, 18, 13, 20):
        raise ValueError("Check clothing hierarchy before baking")
    slide = any(p.keys[21][0].real != template[21][0].real for p in poses)
    if any(p.keys[19:21] != template[19:21] or p.keys[21][1] != template[21][1]
           or p.keys[21][0].imag != template[21][0].imag for p in poses):
        raise ValueError("Animated child cannot be folded into a fixed attachment")
    sx = 1-.28*view
    pocket = capture(art.pen_shape, sx, template[19]) + capture(art.pocket_shape, sx)
    waist = capture(art.belt_shape, view, template[20])
    pos, rot = template[20]
    offset, angle = template[21]
    waist += capture(art.buckle_shape, view, (pos + offset*rig.unit(rot), rot+angle))
    paths = json.dumps([pocket, waist, sleeve()], separators=(',', ':'))
    data = bytearray(struct.pack('<4sBBBB18b', b'B3R3' if slide else b'B3R2', BONES, len(poses), 24,
                                 view, *rig.parents[:BONES]))
    for pose in poses:
        keys = rig.quantize(pose.keys)
        depth = [round(255*rig.LimbBand(0, pose.keys[j][0], .52, 158, 29).depth)
                 for j in (5, 6)]
        # 18 rig tracks, one pocket correction in chest space and two rim depths.
        data.extend(struct.pack('<57h2B', *keys[:57], *depth))
        if slide:
            data.extend(struct.pack('b', round(2*(pose.keys[21][0]-offset).real)))
    out.mkdir(parents=True, exist_ok=True)
    (out/'motion.rig').write_bytes(data)
    (out/'outfit.js').write_text('const paths='+paths+';\n'+(HERE/'player.js').read_text())
    (out/'preview.js').write_text((HERE/'preview.js').read_text().replace(
        '"/sd/a11.rig"', '"/sd/zclaw/b3/motion.rig"'))
    print(f'B3 {clip} view={view}: {BONES} bones, {len(data)} bytes')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('clip', choices=clips)
    parser.add_argument('out', type=Path)
    parser.add_argument('--side', action='store_true')
    args = parser.parse_args()
    bake(args.clip, int(args.side), args.out)
