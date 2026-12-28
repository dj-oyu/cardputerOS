"""Compare a JIT run with a frozen PC search, including the sampled output."""
import argparse
import csv
from pathlib import Path


def load(root):
    with (root/'summary.csv').open(newline='') as f:
        rows = list(csv.DictReader(f))
    result = {r['name']: r for r in rows}
    if not rows or len(result) != len(rows):
        raise ValueError(f'{root}: missing or duplicate shader')
    return result


def compare(reference, current, out):
    a, b = load(reference), load(current)
    if a.keys() != b.keys():
        raise ValueError('different shader sets')
    # Preserve issued-word comparisons with archives from before cycle scoring.
    scored = all('jit_predicted_cycles' in next(iter(run.values())) for run in (a, b))
    if scored:
        hashes = [(d/'model.sha256').read_text().strip() for d in (reference, current)]
        if not hashes[0] or hashes[0] != hashes[1]:
            raise ValueError('different prediction models')
    results = []
    for name, before in a.items():
        if int(before['valid']) not in (257, 512) or int(before['rejected']):
            raise ValueError(f'{name}: full validated grid required')
        for file in ('input.glsl', 'pixels.bin'):
            data = (reference/name/file).read_bytes()
            if not data or data != (current/name/file).read_bytes():
                raise ValueError(f'{name}: mismatched {file}')
        row = dict(name=name, pattern=before['best_pattern'])
        programs = [('old', reference, before, 'jit'), ('new', current, b[name], 'jit'),
                    ('pc', reference, before, 'best')]
        fields = ['words', 'issued', 'peak_lines', 'dual', 'l2_fills']
        if scored:
            programs.append(('cycles', reference, before, 'cycles'))
            fields.append('predicted_cycles')
        for label, root, run, key in programs:
            for field in fields:
                row[label+'_'+field] = int(run[key+'_'+field])
            if len((root/name/f'{key}.hex').read_text().splitlines()) != row[label+'_words']:
                raise ValueError(f'{name}: incomplete {label} program')
        row['delta'] = row['new_issued'] - row['old_issued']
        row['gap'] = row['new_issued'] - row['pc_issued']
        if scored:
            row['cycles_pattern'] = before['cycles_pattern']
            target = row['cycles_predicted_cycles']
            row['cycle_delta'] = row['new_predicted_cycles'] - row['old_predicted_cycles']
            row['cycle_gap'] = row['new_predicted_cycles'] - target
            row['cycle_savings'] = row['pc_predicted_cycles'] - target
            row['extra_issued'] = row['cycles_issued'] - row['pc_issued']
            if row['cycle_savings'] < 0 or row['extra_issued'] < 0:
                raise ValueError(f'{name}: inconsistent search winners')
        results.append(row)
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open('w', newline='') as f:
        w = csv.DictWriter(f, fieldnames=results[0])
        w.writeheader()
        w.writerows(results)
    for label, group in [('all', results), ('repository', [r for r in results if not r['name'].startswith(('mix', 'loop'))]),
                         ('generated', [r for r in results if r['name'].startswith(('mix', 'loop'))])]:
        totals = [sum(r[k+'_issued'] for r in group) for k in ('old','new','pc')]
        print(label, len(group), 'old/new/pc', *totals,
              'better', sum(r['delta']<0 for r in group), 'worse', sum(r['delta']>0 for r in group))
        if scored:
            print(label, 'predicted cycles old/new/min-issue/min-cycles',
                  *(sum(r[k+'_predicted_cycles'] for r in group) for k in ('old','new','pc','cycles')),
                  'better', sum(r['cycle_delta']<0 for r in group),
                  'worse', sum(r['cycle_delta']>0 for r in group))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('reference', 'current', 'out'):
        parser.add_argument(key, type=Path)
    compare(**vars(parser.parse_args()))
