"""Synthetic czterm batch logs for the V3D GPU counter analysis."""
import csv
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
import v3d_stalls as stalls
import v3d_wait_compare as waits


def sample(app, s, j, gl, i, shader):
    for phase in ("bin", "render"):
        yield (f"stall app={app} s={s} j={j} gl={gl} i={i} shader={shader} dst=0 phase={phase} "
               "counts=0,4294967295,200,10,4,6,7,1,0,0,66,5,2,1,90,10")


def fox():
    for j in range(6):
        yield f"fox s=167 j={j} draw=1/2 copy=3/4 hash=ff/ff diff=0 bad=0 passes=1/1"
        yield f"foxpass s=167 j={j} i=0 shader=1 dst=0 us=1/2 bin=3/4 render=5/6"
        for gl in (0, 1):
            yield from sample("fox", 167, j, gl, 0, 1)
    yield "foxbench start=167 stage=0"
    yield "foxbench failed=0"


def cat():
    for j in range(10):
        yield f"scene j={j} direct=2 gl=4 diff=0 passes=3/{2+j%3}"
        for gl, n in enumerate((3, 2+j%3)):
            for i in range(n):
                yield from sample("cat", 2, j, gl, i, i)
    yield "catbench scene stage=0"


class TestStalls(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name)

    def log(self, rows):
        path = self.out / "log.txt"
        path.write_text("".join(f"  | {r}\n" for r in rows), encoding="utf-8")
        return path

    def test_valid(self):
        stalls.report([self.log([*fox(), *cat()])], self.out)
        with (self.out / "summary.csv").open(newline="") as f:
            rows = [r for r in csv.DictReader(f)
                    if r["state"] == "steady" and r["gl"] == "1" and r["phase"] == "render"]
        self.assertEqual({r["role"]: r["samples"] for r in rows},
                         {"room": "9", "steam": "9", "mesh": "9", "present": "5"})
        row = next(r for r in rows if r["app"] == "fox")
        self.assertEqual(int(row["qpu_fragment_cycles"]), 5 * 4294967295)
        self.assertEqual([row[k] for k in stalls.RATIOS], ["5.0", "2.0", "3.0", "12.5", "", "10.0", "5e-06", "5.0"])

    def test_paired_waits(self):
        stalls.report([self.log(list(fox()))], self.out)
        first = self.out / "raw.csv"
        lines = first.read_text().splitlines()
        second = self.out / "second.csv"
        second.write_text("\n".join([lines[0]] + list(reversed(lines[1:]))).replace(
            ",200,10,4,6,", ",200,5,8,6,"))
        row = next(r for r in waits.compare(first, second)
                   if r["s"] == "all" and r["role"] == "present" and r["state"] == "steady")
        self.assertEqual((row["pairs"], row["tmu_delta_pct"], row["sb_delta_pct"]), (5, -50, 100))
        self.assertEqual((row["tmu_pairs_down"], row["sb_pairs_up"]), (5, 5))
        for bad in (lines[:-1], lines + [lines[-1]], lines[:1]):
            second.write_text("\n".join(bad))
            with self.assertRaises(ValueError):
                waits.compare(first, second)

    def test_corrupt(self):
        rows = list(fox())
        for bad in (rows[:-1], rows[:3] + rows[4:], rows + [rows[2]], list(cat())[1:],
                    list(cat())[:-2] + ["catbench scene stage=0"]):
            with self.assertRaises(ValueError):
                stalls.parse(self.log(bad))
        for old, new in (("4294967295", "4294967296"), ("90,10", "90"),
                         ("hash=ff/ff", "hash=ff/fe"), ("phase=bin", "phase=other"),
                         ("i=0 shader=1 dst=0 us=", "i=0 shader=2 dst=0 us=")):
            with self.assertRaises(ValueError):
                stalls.parse(self.log([r.replace(old, new) for r in rows]))


if __name__ == "__main__":
    unittest.main()
