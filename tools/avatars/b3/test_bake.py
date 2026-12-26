"""Check every baked view against its editable controls without a C++ build."""
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest

from bake import bake, HERE, Pose, clips, rig


class BakeTest(unittest.TestCase):
    def test_bow_head_height(self):
        frames = json.loads((HERE/'takes/A11.json').read_text())
        for i in range(len(frames)):
            front, side = (Pose('A11', frames, i, v) for v in (0, 1))
            self.assertAlmostEqual(front.keys[11][0].imag, side.keys[11][0].imag,
                                   msg=f'A11 head height at frame {i}')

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
