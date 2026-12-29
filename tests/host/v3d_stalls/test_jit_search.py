"""Offline JIT selection under competing issue, timing and size objectives."""
import csv
import io
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3]/'tools'))
import jit_gap
import jit_search


def candidate(pattern, issued, cycles, words=8, peak=1):
    return dict(pattern=pattern, issued=issued, predicted_cycles=cycles,
                words=words, peak_lines=peak, dual=0, l2_fills=1)


class JitSearchTest(unittest.TestCase):
    def test_shared_constraints_and_ties(self):
        base = candidate(0, 20, 120)
        short = candidate(1, 12, 110)
        fast = candidate(2, 13, 100)
        others = [candidate(3, 13, 100), candidate(4, 9, 90, words=9),
                  candidate(5, 10, 95, peak=2), candidate(6, 15, 100)]
        selected = jit_search.select([base, short, fast, *others])
        self.assertEqual(selected, dict(jit=base, best=short, cycles=fast, roomy=others[1]))
        self.assertEqual(jit_search.select([base, *reversed(others), fast, short]), selected)
        self.assertEqual(jit_search.select([base])['cycles'], base)

    def test_invalid_trace(self):
        base = candidate(0, 25, 80)
        for rows in ([], [base, base], [candidate(1, 20, 65)], [base, candidate(1, 15, 0)]):
            with self.assertRaises(ValueError):
                jit_search.select(rows)

    def test_exports_and_frozen_gap(self):
        def fake_probe(args, cwd, **kwargs):
            rows = [candidate(0, 20, 120)]
            if len(args) > 1:
                rows.extend([candidate(1, 12, 110), candidate(2, 13, 100)])
                rows.extend(candidate(i, 20, 120) for i in range(3, 257))
            else:
                rows[0] = candidate(0, 14, 104)
            trace = io.StringIO()
            w = csv.DictWriter(trace, fieldnames=rows[0])
            w.writeheader()
            w.writerows(rows)
            for r in rows[:3]:
                (Path(cwd)/f"{r['pattern']}.hex").write_text(f"{r['pattern']:016x}\n"*8)
            (Path(cwd)/'pixels.bin').write_bytes(b'same')
            return subprocess.CompletedProcess(args, 0, trace.getvalue().encode(), b'')

        with tempfile.TemporaryDirectory() as tmp, patch('jit_search.subprocess.run', fake_probe):
            ref, cur, out = (Path(tmp)/p for p in ('reference', 'current', 'gap.csv'))
            for root, patterns in [(ref, range(1,257)), (cur, [])]:
                root.mkdir()
                row = jit_search.search(('test', b'shader'), 'probe', root, patterns)
                (root/'model.sha256').write_text('a'*64)
                with (root/'summary.csv').open('w', newline='') as f:
                    w = csv.DictWriter(f, fieldnames=row)
                    w.writeheader()
                    w.writerow(row)
            for key, value in [('jit', 0), ('best', 1), ('cycles', 2)]:
                self.assertEqual((ref/'test'/f'{key}.hex').read_text(), f'{value:016x}\n'*8)
            with redirect_stdout(io.StringIO()):
                jit_gap.compare(ref, cur, out)
            with out.open(newline='') as f:
                result = next(csv.DictReader(f))
            for key, value in dict(delta=-6, gap=2, cycle_delta=-16, cycle_gap=4,
                                   cycle_savings=10, extra_issued=1).items():
                self.assertEqual(int(result[key]), value)
            (cur/'model.sha256').write_text('b'*64)
            with self.assertRaisesRegex(ValueError, 'different prediction models'):
                jit_gap.compare(ref, cur, out)
