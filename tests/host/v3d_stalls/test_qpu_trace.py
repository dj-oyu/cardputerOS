"""QRP2 texture alias validation and legacy export."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3]/"tools"))
import qpu_trace
import qpu_align


def capture(pairs):
    head = struct.pack("<8I", 64, 64, 1, 6, 0, 1, 1, len(pairs))
    payload = head + struct.pack("<QI", 123, 456)
    extra = b"".join(struct.pack("<II", *p) for p in pairs)
    return (struct.pack("<4sIII", b"QRP2", 16+len(payload)+len(extra), 1, 1)+payload+extra,
            struct.pack("<4sIII", b"QRP1", 16+len(payload), 1, 1)+payload)


class Trace(unittest.TestCase):
    def test_projection(self):
        p = 32 << 20 | 12 << 8
        data, old = capture([(1, p|5), (1, p|149), (3, p|5)])
        legacy, rows = qpu_trace.unpack(data)
        self.assertEqual(legacy, old)
        self.assertEqual([r["alias"] for r in rows], [1, 1, 3])
        self.assertEqual(rows[1]["sampling"], "nearest")
        self.assertEqual(rows[0]["layout"], "LT")
        self.assertTrue(qpu_trace.equivalent(old, data))
        self.assertFalse(qpu_trace.equivalent(old[:-1], data))
        self.assertFalse(qpu_trace.equivalent(data, capture([(1, p|149)])[0]))

    def test_alignment(self):
        def program(code):
            record = struct.pack("<8I", 64, 64, 1, 6, 0, len(code), 0, 0)
            record += struct.pack(f"<{len(code)}Q", *code)
            return struct.pack("<4sIII", b"QRP2", 16+len(record), 1, 1) + record
        branch = 15 << 60
        ref = list(qpu_align.records(program([branch])))
        qpu_align.verify(ref, program([qpu_align.NOP, branch]), 1)
        with self.assertRaises(ValueError):
            qpu_align.verify(ref, program([0, branch]), 1)
        with self.assertRaises(ValueError):
            qpu_align.verify(ref, program([qpu_align.NOP, branch+8]), 1)
        plain = program([1])
        qpu_align.verify(list(qpu_align.records(plain)), plain, 7)

    def test_invalid(self):
        p = 128 << 20 | 128 << 8 | 5
        for pairs in ([(2,p)], [(1,p), (1,p+256)], [(1,p|8)], [(1,p|0x80000000)], [(1,5)]):
            with self.assertRaises(ValueError):
                qpu_trace.unpack(capture(pairs)[0])


if __name__ == "__main__":
    unittest.main()
