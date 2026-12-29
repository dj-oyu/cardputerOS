"""Synthetic czterm batch logs for the V3D GPU counter analysis."""
import csv
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
import factor_model as factor
import lab_model as lab
import qpu_compare as replay
import qpu_learn as learn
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

    def test_replay(self):
        commands = ["$ qreplay start", "$ catbench reverse stalls",
                    "$ foxbench all reverse stalls", "$ qreplay dump"]
        starts = sorted(stalls.foxbench.STARTS)
        sweep = [r.replace("167", str(s)) for s in starts for r in list(fox())[:-1]]
        log = self.log(list(cat()) + sweep + ["foxbench failed=0"])
        log.write_text("\n".join(commands) + "\n" + log.read_text(encoding="utf-8"), encoding="utf-8")
        predictions = []
        for gl in (1, 0):
            for frame in range(10):
                count = 1+frame%3 if gl else 2
                for step in range(count):
                    predictions.append(dict.fromkeys(replay.COLUMNS, "1"))
                    predictions[-1]["target"] = str(int(step+1 < count))
        for _ in range(12*len(starts)):
            predictions.append(dict.fromkeys(replay.COLUMNS, "1"))
            predictions[-1]["target"] = "0"
        for i, r in enumerate(predictions):
            r["index"] = str(i)
        rows = replay.pair(log, predictions)
        self.assertEqual((rows[0]["gl"], rows[-1]["gl"]), (1, 0))
        model = replay.fit(rows)
        self.assertEqual(model["samples"], 2+len(starts))
        self.assertEqual(replay.estimate(rows[0], model),
                         replay.estimate({**rows[0], "qpu_fragment_cycles_hw": 0}, model))
        with self.assertRaises(ValueError):
            replay.pair(log, predictions[:-1])
        predictions[0]["target"] = "1"
        with self.assertRaises(ValueError):
            replay.pair(log, predictions)

    def test_learn(self):
        train = [dict(app="cat", role="steam", program=i, gl=0, frame=0, groups=2,
                      icache_misses=i, icache_misses_hw=i, qpu_tmu_wait_cycles_hw=18,
                      qpu_tmu_wait_cycles=20, qpu_scoreboard_wait_cycles=0,
                      lookups=1, tmu_quads=32, qpu_valid_cycles=300,
                      qpu_fragment_cycles_hw=500+64*i) for i in range(3)]
        held = dict(train[0], app="fox", role="mirror", program=3)
        test = [dict(held, frame=1, gl=1, index=1)]
        for split in ("role", "app"):
            a = list(learn.evaluate(train+[held], test, split))
            b = list(learn.evaluate(train+[dict(held, qpu_fragment_cycles_hw=99)], test, split))
            self.assertEqual(a, b)
            self.assertEqual(len(a), len(learn.MODELS))
            self.assertTrue(all(r["predicted"] >= 300 for r in a))
        costs = learn.fit(train, "selected")
        self.assertTrue(all(c >= 0 for c in costs.values()))
        self.assertEqual(learn.predict(held, costs),
                         learn.predict(dict(held, qpu_fragment_cycles_hw=0), costs))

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


class FactorTest(unittest.TestCase):
    def test_footprint_pairing(self):
        r = dict(index=0, words=120, groups=12, lookups=8, icache_misses=42)
        c = dict(index=0, words=120, groups=12, cells=75)
        x = factor.attach([r], [c])[0]
        self.assertEqual((x["cells"], x["textured_fills"]), (75, 42))
        for bad in ([], [dict(c, groups=10)], [dict(c, index=1)]):
            with self.assertRaises(ValueError):
                factor.attach([r], bad)

    def test_sparse_and_dense(self):
        row = dict(words=3270, groups=10, qpu_valid_cycles=326*40, icache_misses=55)
        sparse = factor.split_fills(row)
        self.assertEqual((sparse["icache_misses"], sparse["sparse_fills"]), (0, 55))
        dense = factor.split_fills(dict(row, qpu_valid_cycles=3270*40))
        self.assertEqual((dense["icache_misses"], dense["sparse_fills"]), (55, 0))
        self.assertEqual(row["icache_misses"], 55)

    def test_only_target_from_device(self):
        r = dict(words=42, qpu_fragment_cycles=100, icache_misses=999, cells=999)
        p = lab.straight(dict(w=64, h=64, words=42))
        x = factor.sample("state", r, p)
        y = factor.sample("state", dict(r, icache_misses=22, cells=33), p)
        self.assertEqual(x, y)
        self.assertEqual(x["cells"], 0)
        self.assertEqual(x[learn.Y], 100)
        with self.assertRaises(ValueError):
            factor.matched([], [], [])


class LabTest(unittest.TestCase):
    def test_parser(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)/"log"
            p.write_text("  | vsweep name=x counts=" + ",".join(map(str, range(16))))
            self.assertEqual(lab.parse(p, "vsweep")[0]["qpu_fragment_cycles"], 1)
            p.write_text("  | vsweep name=x counts=0,1")
            with self.assertRaises(ValueError):
                lab.parse(p, "vsweep")

    def test_independent_features(self):
        r = dict(w=64, h=64, words=80, tex=1, gap=5, tail=6)
        pred = lab.straight(r)
        self.assertEqual(pred, lab.straight(dict(r, qpu_valid_cycles=1, icache_misses=777)))
        self.assertEqual(pred["qpu_valid_cycles"], pred["groups"]*320)
        self.assertEqual(pred["qpu_tmu_wait_cycles"], pred["groups"]*64)
        row = dict(pred, app="cat", gl=1, frame=1, role="test", index=1,
                   qpu_fragment_cycles=100, qpu_fragment_cycles_hw=102)
        other = dict(row, qpu_fragment_cycles_hw=123)
        a,b = lab.evaluate([row,other], learn.PRIOR)
        self.assertEqual(a["learned"], b["learned"])
        self.assertNotEqual(a["actual"], b["actual"])
        self.assertEqual(list(lab.evaluate([dict(row, frame=0)], learn.PRIOR)), [])

    def test_source_weight(self):
        row = dict(lab.straight(dict(w=64,h=64,words=64)), qpu_fragment_cycles_hw=100000)
        single = learn.regress([row], "ridge", .01)
        repeated = learn.regress([row]*10, "ridge", .01, lambda r: .1)
        for k in single:
            self.assertAlmostEqual(single[k], repeated[k])


if __name__ == "__main__":
    unittest.main()
