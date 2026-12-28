"""Check frequency acceptance and transitions without hardware."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from clock_lab import verify


class BracketTest(unittest.TestCase):
    def setUp(self):
        self.phases = [("a", 1), ("b", 1)]
        self.rows = [dict(i=i, t=i+100, pre=249999000, post=250001000,
                          arm=600000000 if not i else 0, core=250000000 if not i else 0, us=2)
                     for i in range(2)]

    def test_fixed(self):
        self.assertEqual(verify(self.rows, "250", self.phases)[0]["low"], 2)
        with self.assertRaises(ValueError):
            verify(self.rows, "300", self.phases)
        self.rows[1]["post"] = 300000000
        with self.assertRaises(ValueError):
            verify(self.rows, "250", self.phases)
        b = verify(self.rows, "dynamic", self.phases)[1]
        self.assertEqual((b["low"], b["high"], b["changes"]), (1, 1, 1))

    def test_missing(self):
        for rows in (self.rows[:1], self.rows[::-1], [self.rows[0]]*2):
            with self.assertRaises(ValueError):
                verify(rows, "dynamic", self.phases)
        for field in ("pre", "post", "arm", "core"):
            with self.assertRaises(ValueError):
                verify([dict(self.rows[0], **{field: 0}), self.rows[1]], "dynamic", self.phases)


if __name__ == "__main__":
    unittest.main()
