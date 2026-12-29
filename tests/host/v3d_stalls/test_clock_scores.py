"""Synthetic multi-clock captures, with independent device observations."""
import csv
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3]/"tools"))
import clock_scores as clocks
import qpu_compare as replay
import qpu_learn as learn


class ClockScores(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for i, mode in enumerate(clocks.MODES, 1):
            d = self.root/mode
            (d/"validation").mkdir(parents=True)
            costs = {name: {k: i if k == "groups" else 0 for k in keys}
                     for name, keys in clocks.FEATURES.items()}
            model = dict(costs=costs, samples={"placement": i})
            (d/"model.json").write_text(json.dumps(model))
            inputs, cells, passes = [], [], []
            for app, n in (("fox", 138), ("cat", 18)):
                for gl in (0, 1):
                    for j in range(n+1):
                        r = dict.fromkeys(replay.COLUMNS, 0)
                        r.update(index=len(inputs), groups=10, words=20, qpu_valid_cycles=800)
                        inputs.append(r)
                        cells.append(dict(index=r["index"], groups=10, words=20, cells=0))
                        passes.append(dict(r, app=app, gl=gl, role="example", frame=j,
                                           qpu_fragment_cycles=800,
                                           qpu_fragment_cycles_hw=800+10*i if j else 1))
            replay.write(d/"test.csv", inputs)
            replay.write(d/"test-cells.csv", cells)
            replay.write(d/"validation/passes.csv", passes)
            t = dict.fromkeys(clocks.FEATURES["expanded"], 0)
            t.update(sample="", source="placement", words=20, groups=10,
                     qpu_valid_cycles=800, qpu_fragment_cycles_hw=810)
            replay.write(d/"training.csv", [t]*i)

    def test_cross_scores(self):
        rows = clocks.evaluate(self.root)
        totals = [r for r in rows if r["role"] == "all"]
        self.assertEqual(len(totals), 3*(3*4+1)*4)
        for r in totals:
            self.assertEqual(r["n"], 138 if r["app"] == "fox" else 18)
            if r["train"] == "pooled":
                continue
            train = clocks.MODES.index(r["train"])+1
            test = clocks.MODES.index(r["test"])+1
            self.assertAlmostEqual(r["learned_wape"], 100*abs(train-test)/(80+test))
        with (self.root/"errors.csv").open() as f:
            self.assertEqual(len(list(csv.DictReader(f))), 3*13*312)
        self.assertTrue((self.root/"pooled.json").is_file())

    def test_frozen(self):
        rows = clocks.evaluate(self.root, self.root/"250")
        for mode in ("250", "300", "dynamic"):
            subset = [r for r in rows if r["test"] == mode]
            self.assertEqual([r["learned_wape"] for r in subset if r["train"] == "250"],
                             [r["learned_wape"] for r in subset if r["train"] == "frozen"])

    def test_different_workload(self):
        p = self.root/"300/validation/passes.csv"
        p.write_text(p.read_text().replace("example", "other", 1))
        with self.assertRaisesRegex(ValueError, "different avatar workload"):
            clocks.evaluate(self.root)

    def test_bad_model(self):
        p = self.root/"250/model.json"
        model = json.loads(p.read_text())
        model["costs"]["expanded"][learn.Y] = 1
        p.write_text(json.dumps(model))
        with self.assertRaisesRegex(ValueError, "coefficients"):
            clocks.evaluate(self.root)

    def test_pooled_repeated_rows(self):
        models = {m: clocks.load_model(self.root/m) for m in clocks.MODES}
        costs = clocks.pooled(self.root, models)
        reference = clocks.pooled(self.root, {"250": models["250"]})
        for k in reference:
            self.assertAlmostEqual(costs[k], reference[k])


if __name__ == "__main__":
    unittest.main()
