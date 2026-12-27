"""Check every baked view against its editable controls without a C++ build."""
import json
from pathlib import Path
import struct
import shutil
import sys
import subprocess
from tempfile import TemporaryDirectory
import unittest

from bake import bake, body_frame, HERE, Pose, clips, rig


class BakeTest(unittest.TestCase):
    def test_portrait_pack(self):
        with TemporaryDirectory() as tmp:
            out = Path(tmp)/"avatar_rabbit.rig"
            subprocess.run([sys.executable, "-B", str(HERE/"portrait.py"), str(out)],
                           check=True, cwd=tmp)
            pack = (HERE.parents[2]/"examples/zclaw/avatar/layers/avatar_rabbit.rig").read_bytes()
            self.assertTrue(pack.startswith(out.read_bytes()))
            for frames in (48, 48) + (96,)*9 + (192,):
                size, = struct.unpack_from("<H", pack)
                self.assertEqual(pack[2:9], b"B3R5" + bytes([12, frames, 24]))
                pack = pack[2+size:]
            self.assertFalse(pack)

    def test_portrait_parts(self):
        data = (HERE.parents[2]/"examples/zclaw/avatar/layers/avatar_rabbit.parts").read_bytes()
        offset = 0
        for index in range(100):
            x, y, width, height = struct.unpack_from("<hhHH", data, offset)
            self.assertTrue(0 < width <= 1024 and 0 < height <= 1024)
            offset += 8
            end = offset + 4*width*height
            for b, g, r, alpha in struct.iter_unpack("4B", data[offset:end]):
                self.assertLessEqual(max(b, g, r), alpha)
            if index == 50:
                # Red pen cap above the pocket and buckle below it.
                for px, py in ((255, 516), (214, 668)):
                    col = int((px-x/2)/3+width/2)
                    row = int((py-y/2)/3+height/2)
                    b,g,r,a = struct.unpack_from("4B", data, offset+4*(row*width+col))
                    self.assertGreater(r, b+60)
            if index == 53:
                # The open mouth follows the two collar leaves directly.
                self.assertEqual((x,y,width,height), (3,1,17,15))
                self.assertEqual(data[offset+4*(height//2*width+width//2):][:4],
                                 bytes((189, 37, 8, 255)))
            if index == 57:
                self.assertEqual((x,y,width,height), (126,0,70,28))
                # Blue sleeve, white trim, white arm, sampled on the axis.
                axis = offset+4*(height//2*width)
                self.assertLess(data[axis+4*20+2], 40)
                self.assertGreater(max(data[axis+4*29+2:axis+4*34:4]), 140)
                self.assertGreater(data[axis+4*44+2], 230)
            offset = end + (8 if index in range(3, 22, 2) else 0)
        codes = data[offset:offset+5*192]
        extra = data[offset+5*192:offset+9*192]
        offset += 9*192
        count = 100
        while offset < len(data):
            _,_,w,h = struct.unpack_from("<hhHH",data,offset)
            offset += 8+4*w*h
            count += 1
        self.assertEqual(offset,len(data))
        self.assertEqual(len(extra),768)
        self.assertTrue(all(100 <= (i&127) < count-10 for i in extra[:384]))
        self.assertEqual(set(extra[384:]),{count-10+i for i in (0,1,4,5,8,9)})
        self.assertEqual(extra[384:386],extra[-2:])
        for i, code in enumerate(codes):
            if i//192==1 and i%2:
                self.assertEqual(code, 23)
            else:
                self.assertIn(code & 127, range(88,100) if i%2 else range(76,88))
        self.assertTrue(any(code & 128 for code in codes[3*192:4*192]))

    def test_bow_head_height(self):
        frames = json.loads((HERE/'takes/A11.json').read_text())
        for i in range(len(frames)):
            front, side = (Pose('A11', frames, i, v) for v in (0, 1))
            self.assertAlmostEqual(front.keys[11][0].imag, side.keys[11][0].imag,
                                   msg=f'A11 head height at frame {i}')

    @unittest.skipUnless(shutil.which("node"), "Node required for playback comparison")
    def test_compact_player(self):
        with TemporaryDirectory() as tmp:
            for clip in clips:
                for view in (0, 1):
                    root = Path(tmp)/f'{clip}-{view}'
                    bake(clip, view, root/'full')
                    bake(clip, view, root/'compact', compact=True)
                    bake(clip, view, root/'parts', head_parts=True)
                    parts = (root/'parts/motion.rig').read_bytes()
                    self.assertEqual(parts[:5], b'B3R5\x0c')
                    self.assertEqual(len(parts), 21+(76+parts[20])*parts[5])
                    data = (root/'compact/motion.rig').read_bytes()
                    self.assertEqual(data[:5], b'B3R4\x0f')
                    self.assertEqual(len(data), 24+(78+data[23])*data[5])
            subprocess.run(['node', str(HERE/'test_compact.mjs'), tmp], check=True)

    def test_head_limits(self):
        keys = [0] * 66
        for index, limit in ((37, 512), (50, 1024), (53, 1024)):
            for value in (-limit, limit - 1):
                keys[index] = value
                self.assertEqual(len(body_frame(keys)), 68)
            for value in (-limit - 1, limit):
                keys[index] = value
                with self.assertRaises(ValueError):
                    body_frame(keys)
            keys[index] = 0

    def test_views(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            for clip in clips:
                frames = json.loads((HERE/'takes'/(clip+'.json')).read_text())
                for v in (0, 1):
                    with self.subTest(clip=clip, view=v):
                        bake(clip, v, root)
                        data = (root/'motion.rig').read_bytes()
                        stride = 117 if clip=='A07' else 116
                        self.assertEqual(len(data), 26+stride*len(frames))
                        self.assertEqual(struct.unpack_from('<4sBBBB', data),
                                         (b'B3R3' if stride==117 else b'B3R2', 18, len(frames), 24, v))
                        self.assertEqual(struct.unpack_from('<18b', data, 8), rig.parents[:18])
                        paths = json.loads((root/'outfit.js').read_text().splitlines()[0].removeprefix('const paths=').removesuffix(';'))
                        for i in range(len(frames)):
                            pose = Pose(clip, frames, i, v)
                            row = struct.unpack_from('<57h2B', data, 26+stride*i)
                            if stride==117:
                                if not i: origin = pose.keys[21][0].real
                                slide = struct.unpack_from('b', data, 26+stride*i+116)[0]/2
                                self.assertAlmostEqual(origin+slide, pose.keys[21][0].real, delta=.25)
                            self.assertEqual(list(row[:57]), rig.quantize(pose.keys)[:57])
                            for j in range(2):
                                band = rig.LimbBand(0, pose.keys[5+j][0], .52, 158, 29)
                                pipe = paths[2][1]
                                ctrl = pipe[5][2]+pipe[6][2]*band.length+pipe[7][2]*row[57+j]/255
                                expected = abs(band.center)+band.rim(-10,5,.55)[1][0]
                                self.assertAlmostEqual(ctrl, expected, delta=.053)


if __name__ == '__main__':
    unittest.main()
