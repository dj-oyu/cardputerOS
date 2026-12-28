import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
import v3d_pingpong as runner


def sweep(t=1):
    return "".join(
        f"op={op} n=65536 workers=2 batches=8 neon_us={2*t} serial_us={3*t} "
        f"ping_us={t} prep_us={t} wait_us=0 checked=65536\r\n"
        for op in ("add", "sub", "mul", "min", "max", "and", "or", "xor")
    )


class Port:
    def __init__(self, replies):
        self.replies = iter(replies)
        self.commands = []

    def run(self, cmd, timeout):
        self.commands.append((cmd, timeout))
        return next(self.replies)


class TestRunner(unittest.TestCase):
    def test_collect_and_report(self):
        port = Port((0, sweep(t)) for t in range(1, 21))
        batches, samples = runner.collect(port, 2, 65536, 20)
        self.assertEqual(batches, 8)
        self.assertEqual(port.commands, [("v3d gltest pingpong 2 65536", 60)] * 20)
        report = list(runner.summary(samples))
        self.assertEqual(len(report), 10)
        self.assertEqual(report[2].split(),
                         ["add", "21/38", "31.5/57", "10.5/19", "10.5/19", "0/0", "2.000", "3.000"])

    def test_submicrosecond(self):
        text = sweep(0).replace("65536", "1").replace("batches=8", "batches=1")
        _, row = runner.parse_run(text, 2, 1)
        self.assertEqual(list(runner.summary([row]))[-1].split()[-2:], ["n/a", "n/a"])

    def test_invalid_sweep(self):
        for old, new in [
            ("op=xor", "op=or"), ("op=sub", "op=div"), ("n=65536", "n=123"),
            ("workers=2", "workers=1"), ("checked=65536", "checked=65535"),
            ("batches=8", "batches=9"), ("batches=8", "batches=0"),
            ("neon_us=2", "neon_us=-2"), ("prep_us=1", ""), ("wait_us=0", "wait_us=oops")
        ]:
            with self.subTest(old=old, new=new), self.assertRaises(ValueError):
                runner.parse_run(sweep().replace(old, new, 1), 2, 65536)
        for bad in ["", sweep().split("op=xor")[0], sweep() + "failed\n", sweep() + sweep()]:
            with self.assertRaises(ValueError):
                runner.parse_run(bad, 2, 65536)

    def test_abort_on_inconsistent_sweeps(self):
        for bad in [(1, sweep()), (0, "no V3D hardware"), (0, sweep().replace("batches=8", "batches=7"))]:
            port = Port([(0, sweep()), bad])
            with self.assertRaisesRegex(ValueError, "run 2"):
                runner.collect(port, 2, 65536, 3)
            self.assertEqual(len(port.commands), 2)


if __name__ == "__main__":
    unittest.main()
