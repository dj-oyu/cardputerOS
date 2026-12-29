"""Construct little-endian snapshots for the offline cache analyzer."""
import csv
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import shcache

NOP = 1 << 60
ADD = NOP | 1 << 49 | 1 << 24
DUAL = ADD | 1 << 46 | 1 << 29


def blob(*entries):
    data = b"".join(entries)
    return struct.pack("<8s6I", b"CZSHC001", 32 + len(data), len(entries), 2, 1, 100, 0) + data


def ins(name, bound=0):
    return struct.pack("<BBBBiiii", shcache.OPS.index(name), 0, 0, 0, 1, 0, 0, bound)


def shader(kind=0, code=(ADD,), plain=(), ident=123):
    raw = b"" if kind >= 3 else ins("fadd")
    n = len(raw) // 20
    entry = struct.pack("<Q16I", ident, kind, 20, n, n, 0, 0, len(code), len(plain), n,
                        n, 0, 0, 0, 0, 0, 0)
    return entry + raw + raw + b"".join(struct.pack("<Q", w) for w in code + plain)


class CacheTest(unittest.TestCase):
    def test_alu(self):
        code = (NOP, ADD, DUAL, DUAL | 13 << 60, 15 << 60, NOP, ADD, NOP,
                14 << 60 | 0xffffffff, ADD | 52 << 38, ADD | 56 << 38,
                10 << 60, 3 << 60, 1 << 60 | 53 << 38)
        row = next(iter(shcache.parse(blob(shader(code=code)))[1].values()))
        self.assertEqual(row["words"], len(code))
        self.assertEqual(row["active"], 6)
        self.assertEqual(row["dual"], 2)
        self.assertEqual(row["nop"], 4)
        self.assertEqual(row["branches"], 1)
        self.assertEqual(row["delay_slots"], 3)
        self.assertEqual(row["delay_filled"], 1)
        self.assertEqual(row["load_imm"], 1)
        self.assertEqual(row["sfu_writes"], 1)
        self.assertEqual(row["tmu_requests"], 1)
        self.assertEqual(row["tmu_loads"], 1)

    def test_stall_distances(self):
        request = ADD | 56 << 38
        load = 10 << 60
        code = (request, request, load, NOP, load, request, load,
                4 << 60, 3 << 60, NOP, 5 << 60)
        row = next(iter(shcache.parse(blob(shader(code=code)))[1].values()))
        self.assertEqual(row["tmu_peak_pending"], 2)
        self.assertEqual(row["tmu_gap_words"], 3)
        self.assertEqual(row["tmu_adjacent_loads"], 1)
        self.assertEqual(row["scoreboard_span_words"], 4)

    def test_cost(self):
        body = ins("loop", 10) + ins("rsq") + ins("tex") + ins("endloop")
        self.assertEqual(shcache.ir_cost(body + ins("sel")), 152)
        for invalid in [ins("loop", 10), ins("endloop"), bytes([255]) + bytes(19)]:
            with self.assertRaises(ValueError):
                shcache.ir_cost(invalid)

    def test_comparison(self):
        vs, fs = shader(1, ()), shader(2, ())
        orig = shcache.parse(blob(shader(plain=(NOP,)), vs, fs, shader(3)))[1]
        latest = shcache.parse(blob(fs, shader(4), shader(plain=(ADD,)), vs))[1]
        d = shcache.compare(orig, latest)
        status = {(k[0], k[3]): v["status"] for k, v in d.items()}
        self.assertEqual(status[("qpu", "code")], "same")
        self.assertEqual(status[("qpu", "plain")], "changed")
        self.assertEqual(status[("linked-cs", "code")], "removed")
        self.assertEqual(status[("linked-vs", "code")], "added")
        self.assertEqual(status[("vertex-ir", "ir")], "same")
        self.assertEqual(status[("fragment-ir", "ir")], "same")
        plain = next(v for k, v in d.items() if k[-1] == "plain")
        self.assertEqual(plain["delta_nop"], -1)
        self.assertEqual((plain["ir_changed"], plain["code_changed"]), (0, 1))
        changed = shcache.parse(blob(shader(code=(ADD + 1,))))[1]
        self.assertEqual(shcache.compare(orig, changed)[next(iter(changed))]["code_changed"], 1)

    def test_invalid(self):
        self.assertEqual(shcache.parse(blob())[1], {})
        for data in [b"", blob(shader())[:-1], blob(shader()[:-1]), blob(shader() + b"!"),
                     blob(shader(0, ())), blob(shader(1)), blob(shader(6)), blob(shader(), shader())]:
            with self.assertRaises(ValueError):
                shcache.parse(data)

    def test_cli(self):
        scratch = ROOT / "build" / "pcanalyze"
        scratch.mkdir(exist_ok=True, parents=True)
        with tempfile.TemporaryDirectory(dir=scratch) as tmp:
            a, b, output = [Path(tmp) / n for n in ("a.bin", "b.bin", "result.csv")]
            self.assertEqual(shcache.source_key(b"hello"), ("0xa430d84680aabd0b", 5))
            self.assertEqual(len(shcache.zclaw_labels()), 32)
            a.write_bytes(blob(shader()))
            b.write_bytes(blob(shader(code=(DUAL, NOP))))
            for cmd, args, field, expected in [("analyze", [b], "words", "2"),
                                                ("compare", [a, b], "delta_words", "1")]:
                subprocess.run([sys.executable, "-B", ROOT / "tools/shcache.py", cmd, *args, "--zclaw",
                                "--csv", output], check=True, capture_output=True)
                with output.open(newline="") as f:
                    self.assertEqual(next(csv.DictReader(f))[field], expected)


if __name__ == "__main__":
    unittest.main()
