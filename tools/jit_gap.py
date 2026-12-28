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
    results = []
    for name, before in a.items():
        if int(before['valid']) not in (257, 512) or int(before['rejected']):
            raise ValueError(f'{name}: full validated grid required')
        for file in ('input.glsl', 'pixels.bin'):
            data = (reference/name/file).read_bytes()
            if not data or data != (current/name/file).read_bytes():
                raise ValueError(f'{name}: mismatched {file}')
        row = dict(name=name, pattern=before['best_pattern'])
        for label, root, run, key in [('old',reference,before,'jit'),
                                      ('new',current,b[name],'jit'),
                                      ('pc',reference,before,'best')]:
            for field in ('words','issued','peak_lines','dual','l2_fills'):
                row[label+'_'+field] = int(run[key+'_'+field])
            if len((root/name/f'{key}.hex').read_text().splitlines()) != row[label+'_words']:
                raise ValueError(f'{name}: incomplete {label} program')
        row['delta'] = row['new_issued'] - row['old_issued']
        row['gap'] = row['new_issued'] - row['pc_issued']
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


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('reference', 'current', 'out'):
        parser.add_argument(key, type=Path)
    compare(**vars(parser.parse_args()))
