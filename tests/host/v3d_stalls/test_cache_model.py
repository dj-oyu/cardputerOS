"""Small controlled traces for the offline cache model."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3]/"tools"))
import cache_model as model
import line_model as lines
import miss_model as misses
import issue_sweep
import fetch_model
import overlap_model
import l2_model
import fetch_sweep


class CacheModelTest(unittest.TestCase):
    def test_miss_selection_excludes_validation_and_wait(self):
        base = dict.fromkeys(misses.GRID, 0)
        base.update(groups=1, source="lab", lookups=1, i4=0, qpu_tmu_wait_cycles=0)
        rows = [dict(base, width=96, b64k4w2=i, misses_hw=i, b32k8=1, tmu_hw=3)
                for i in (1, 2)]
        rows.append(dict(base, width=256, b64k4w2=100, misses_hw=1, b32k8=1, tmu_hw=3))
        choices, sweep = misses.calibrate(rows)
        self.assertEqual(len(sweep), 64)
        self.assertEqual(choices["miss"]["size"], "b64k4w2")
        self.assertEqual(choices["wait"]["size"], "b32k8")
        self.assertEqual(choices["diagnostic"]["size"], "misses_hw")
        self.assertEqual([r["validation"] for r in sweep if r["selected"]], [99])
        self.assertIsNone(misses.errors([dict(x=1, y=0)], "x", "y"))

    def test_path_selection(self):
        rows = [dict(width=w, l2_misses_hw=y, ways1=1, ways2=2, ways4=4, ways8=8)
                for w,y in ((96,4),(256,8))]
        best, scores = fetch_sweep.select_paths(rows)
        self.assertEqual(best, "ways4")
        self.assertEqual([x["validation"] for x in scores if x["selected"]], [50])

    def test_texture_free_sweep(self):
        p = dict(index=0, program=0, words=1920, width=96, height=64, lookups=0,
                 texture_reads=0, branches=0, groups=384, qpu_valid_cycles=4*1920*384)
        r = dict(i=0, case=0, rep=0, words=1920, path=0, tmu_misses=0, tmu_quads=0,
                 qpu_tmu_wait_cycles=0, qpu_valid_cycles=p["qpu_valid_cycles"], qpu_fragment_cycles=4000000)
        fetch_sweep.validate(0, p, r)
        for bad in (dict(tmu_quads=16), dict(rep=1), dict(qpu_valid_cycles=1)):
            with self.assertRaises(ValueError):
                fetch_sweep.validate(0, p, dict(r, **bad))

    def test_l2_select_and_accounting(self):
        row = {f"code{i}": i for i in range(20)}
        row.update({f"tex{i}": 0 for i in range(20)})
        rows = [dict(row, width=96, l2_misses_hw=3), dict(row, width=256, l2_misses_hw=5)]
        k, scores = l2_model.rank(rows)
        self.assertEqual(k, 3)
        self.assertEqual(scores[k]["validation"], 40)
        counts = dict(l2_hits=4, l2_misses=2, icache_misses=1, tmu_misses=3, uniform_misses=2)
        result = l2_model.accounting([counts, dict(counts, l2_hits=1)], "test")
        self.assertEqual((result["mismatches"], result["max_absolute"]), (1, 3))

    def test_shared_traffic(self):
        choice = dict(size="tiles")
        self.assertEqual(overlap_model.pressure(dict(fill3=0, lookups=0), choice)["shared"], 0)
        row = dict(fill3=12, lookups=1, tiles=4)
        self.assertEqual(overlap_model.pressure(row, choice)["shared"], 3)

    def test_overlap_accounts_once(self):
        row = dict(wait3=160, concurrent3=60, fill3=3, lookups=1)
        old = overlap_model.proxy(row, False)
        new = overlap_model.proxy(row, True)
        self.assertEqual(old["i4"], new["i4"]+new["overlap"])
        self.assertEqual(new["overlap"], .75)
        for bad in (dict(lookups=0), dict(concurrent3=161), dict(concurrent3=-1)):
            with self.assertRaises(ValueError):
                overlap_model.proxy(dict(row, **bad), True)

    def test_fetch_blend(self):
        rows = [dict(axis=1, qpu_fragment_cycles_hw=y) for y in (100, 120)]
        fits = {"single": [200, 210], "pair": [90, 120]}
        self.assertAlmostEqual(fetch_model.centered_paths(rows, fits), .5)
        self.assertEqual(fetch_model.blend_weight([2], [3], [1]), 0)
        self.assertEqual(fetch_model.blend_weight([2], [3], [4]), 1)
        with self.assertRaises(ValueError):
            fetch_model.blend_weight([], [1], [1])

    def test_fetch_misses_separate_from_delay(self):
        row = dict(i4=10, fill1=15, wait1=640)
        p = fetch_model.proxy(row, "pair")
        self.assertEqual((p["predicted_misses"], p["i4"]), (15, 8))
        self.assertEqual(row["i4"], 10)

    def test_issue_sweep_order_and_work(self):
        predictions, obs = [], []
        for rep in range(4):
            for case in range(24):
                axis, level = divmod(23-case if rep%2 else case, 6)
                for width in (96, 256):
                    predictions.append(dict(width=width, words=90, lookups=0, qpu_valid_cycles=width))
                    obs.append(dict(i=len(obs), axis=axis, level=level, rep=rep, words=90,
                                    qpu_valid_cycles=width, qpu_fragment_cycles=2*width))
        issue_sweep.validate(predictions, obs)
        obs[-1]["level"] = 1
        with self.assertRaises(ValueError):
            issue_sweep.validate(predictions, obs)
        obs[-1]["level"] = 0
        obs[-1]["qpu_valid_cycles"] = predictions[-1]["qpu_valid_cycles"] = 260
        with self.assertRaises(ValueError):
            issue_sweep.validate(predictions, obs)

    def test_line_reference(self):
        row = dict(index=1, groups=3, words=4, t128=8)
        fills = dict.fromkeys(lines.GRID + lines.CONTROLS, 8)
        fills.update(row)
        lines.attach([row], [fills])
        with self.assertRaises(ValueError):
            lines.attach([row], [dict(fills, b64k8=9)])
        with self.assertRaises(ValueError):
            lines.attach([row], [dict(fills, index=2)])

    def test_line_selection(self):
        base = dict.fromkeys(lines.GRID + lines.CONTROLS, 0)
        base.update(groups=1, source="lab", lookups=1, i4=1, qpu_tmu_wait_cycles=0)
        rows = [dict(base, width=96, b128k4=i, tmu_hw=i*3) for i in (1, 2)]
        rows.append(dict(base, width=256, b128k4=100, tmu_hw=0))
        choices = lines.calibrate(rows)
        self.assertEqual([k for k, v in choices.items() if v["selected"]], ["b128k4"])
        self.assertEqual(choices["b128k4"]["validation"], 300)

    def test_select_uses_only_small_targets(self):
        small = [dict(width=96, groups=1, source="locality", lookups=1,
                      ic_hw=2, i1=5, i2=4, i4=2, i8=7, tmu_hw=3*x+2*y,
                      qpu_tmu_wait_cycles=x, t16=1, t32=2, t64=y, t128=4)
                 for x, y in ((1, 0), (0, 1), (0, 2), (2, 1))]
        choice = model.select(small)
        self.assertEqual(choice["ways"], "i4")
        self.assertEqual(choice["size"], "t64")
        self.assertAlmostEqual(choice["wait"]["t64"]["issue"], 3)
        self.assertAlmostEqual(choice["wait"]["t64"]["fill"], 2)
        self.assertEqual(choice, model.select(small + [dict(width=256)]))

    def test_measurements_not_used_by_transform(self):
        choice = dict(ways="i4", size="t32", wait={"t32":dict(issue=.5, fill=3)})
        row = dict(i4=12, t32=6, lookups=2, icache_misses=17, qpu_tmu_wait_cycles=8)
        for actual in (0, 98765):
            r = dict(row, icache_misses_hw=actual, qpu_tmu_wait_cycles_hw=actual)
            revised = model.transform(r, choice, True)
            self.assertEqual(revised["icache_misses"], 12)
            self.assertEqual(revised["textured_fills"], 12)
            self.assertEqual(revised["qpu_tmu_wait_cycles"], 22)
            self.assertEqual(model.transform(r, choice, False)["qpu_tmu_wait_cycles"], 8)
            self.assertEqual(r["icache_misses"], 17)


if __name__ == "__main__":
    unittest.main()
