"""Lower the editable avatar_rabbit rig to CardputerOS motion and batched vector paths."""
import argparse
import json
from pathlib import Path
import struct
import subprocess

import dual as rig
import make_parts as art
from reel import Pose, clips

HERE = Path(__file__).resolve().parent
BONES = 18
# Fixed zero channels in the editable rig: four upper arm/elbow angles,
# glasses X and angle, and both ear translations.
ZERO = (11, 14, 17, 20, 36, 38, 48, 49, 51, 52)
CHANNELS = tuple(i for i in range(9, BONES*3) if i not in ZERO)


def compact_parents(count):
    return tuple(max(-1, parent-3) for parent in rig.parents[3:count])


def fold_keys(keys):
    # Add the already quantized translations. Rounding after reparenting
    # would change the illustrated shoulder and collar positions.
    if any(keys[i] for i in (0, 1, 2, 5, 8)):
        raise ValueError("Root or clavicle is no longer translation-only")
    result = list(keys)
    for j, parent in enumerate(rig.parents):
        if j >= 3 and parent in (1, 2):
            for axis in (0, 1):
                result[3*j+axis] += keys[3*parent+axis]
    return result[9:]


# Glasses and ears have a single local channel each. Keep their original
# quantization (1/16 art unit, 1/4096 rad) in a 10 + 11 + 11 bit word.
PARTS = (37, 50, 53)
BODY = tuple(i for i in CHANNELS if i not in PARTS)
JOINTS = (*range(3, 12), 13, 14, 15)
BODY_PARENTS = tuple(JOINTS.index(rig.parents[i]) if rig.parents[i] in JOINTS
                     else -1 for i in JOINTS)


def body_frame(keys):
    if any(keys[i] for i in ZERO) or any(rig.parents[i] != 11 for i in (12, 16, 17)):
        raise ValueError("Unsupported head attachment or moving zero channel")
    folded = fold_keys(keys)
    y, left, right = (keys[i] for i in PARTS)
    if not (-512 <= y < 512 and -1024 <= left < 1024 and -1024 <= right < 1024):
        raise ValueError("Head motion exceeds B3R5 range")
    word = (y & 1023) | ((left & 2047) << 10) | ((right & 2047) << 21)
    return struct.pack('<32hI', *(folded[i-9] for i in BODY), word)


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


def bake(clip, view, out, compact=False, *, head_parts=False):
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
    data = encode([p.keys for p in poses], view, slide, compact, head_parts)
    count = data[4]
    out.mkdir(parents=True, exist_ok=True)
    (out/'motion.rig').write_bytes(data)
    (out/'outfit.js').write_text('const paths='+paths+';\n'+(HERE.parents[2]/'examples/zclaw/avatar/shared/avatar_rabbit-motion.js').read_text()+(HERE/'player.js').read_text())
    (out/'preview.js').write_text((HERE/'preview.js').read_text().replace(
        '"/sd/a11.rig"', '"/sd/zclaw/avatar_rabbit/motion.rig"'))
    print(f'avatar_rabbit {clip} view={view}: {count} bones, {len(data)} bytes')


def encode(poses, view, slide, compact, head_parts):
    offset = poses[0][21][0]
    count = BONES-3 if compact else BONES
    if head_parts:
        count = len(JOINTS)
        data = bytearray(struct.pack('<4sBBBB12bB', b'B3R5', count, len(poses), 24,
                                     view, *BODY_PARENTS, slide))
    elif compact:
        data = bytearray(struct.pack('<4sBBBB15bB', b'B3R4', count, len(poses), 24,
                                     view, *compact_parents(BONES), slide))
    else:
        data = bytearray(struct.pack('<4sBBBB18b', b'B3R3' if slide else b'B3R2', count,
                                     len(poses), 24, view, *rig.parents[:count]))
    for pose in poses:
        keys = rig.quantize(pose)
        depth = [round(255*rig.LimbBand(0, pose[j][0], .52, 158, 29).depth)
                 for j in (5, 6)]
        if head_parts:
            data.extend(body_frame(keys))
        elif compact:
            if any(keys[i] for i in ZERO):
                raise ValueError("A compact zero channel is animated")
            folded = fold_keys(keys)
            data.extend(struct.pack('<35h', *(folded[i-9] for i in CHANNELS)))
        else:
            data.extend(struct.pack('<54h', *keys[:54]))
        data.extend(struct.pack('<3h2B', *keys[54:57], *depth))
        if slide:
            data.extend(struct.pack('b', round(2*(pose[21][0]-offset).real)))
    return data


def preview_rows(poses, view):
    """Adapt the 12-bone player's output to the editable illustration slots."""
    slide = any(row[21][0] != poses[0][21][0] for row in poses)
    data = encode(poses, view, slide, False, True)
    result = subprocess.check_output(['node', HERE/'parts_preview.mjs'], input=data)
    rows = []
    for keys, line in zip(poses, result.splitlines(), strict=True):
        values = list(map(float, line.split()))
        if len(values) != 54:
            raise ValueError("Invalid attachment preview row")
        # No root/clavicle matrices. Position ears at the shared head pivot.
        head = values[32:36]
        mat = [0.]*12 + values[:36] + values[48:50] + head[2:] + values[36:48]
        mat.extend(head[:2] + values[50:52] + head[:2] + values[52:54])
        # The host draws the editable clothes separately using the same
        # pocket and buckle quantization as the baked artwork.
        for j in range(18, 22):
            at = rig.parents[j]*4
            axis = complex(*mat[at+2:at+4])
            z, angle = keys[j]
            if j == 18:
                x, y, a = rig.quantize(keys)[54:57]
                z, angle = complex(x,y)/16, a/4096
            if j == 21:
                initial = poses[0][j][0]
                z = initial + round(2*(z-initial).real)/2
            mat.extend((*rig.xy(complex(*mat[at:at+2])+axis*z), *rig.xy(axis*rig.unit(angle))))
        rows.append(mat)
    return rows


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('clip', choices=clips)
    parser.add_argument('out', type=Path)
    parser.add_argument('--side', action='store_true')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--compact', action='store_true', help='15-bone B3R4 comparison')
    mode.add_argument('--legacy', action='store_true', help='18-bone comparison')
    args = parser.parse_args()
    bake(args.clip, int(args.side), args.out, args.compact, head_parts=not (args.compact or args.legacy))
