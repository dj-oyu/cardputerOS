"""Measure one-shot G4 launches with czterm, or summarize an existing run."""
import argparse
import csv
from pathlib import Path
import re
from statistics import median
import sys

FILES = ('Counter.tsx', 'runtime.d.ts', 'Large.ts', 'Dense.ts')


def measure(log, rounds):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
    import czterm
    port = czterm.Port(None, 5)

    def command(cmd):
        # Skip history so each distinct input doesn't retain a command line.
        status, out = port.run(' ' + cmd, 15)
        print(cmd, status, out, file=log, flush=True)
        if status or 'heap check failed' in out:
            raise RuntimeError(out)

    try:
        command('free')
        for i in range(rounds):
            offset = i % len(FILES)
            for name in FILES[offset:] + FILES[:offset]:
                command('goprobe parse /sd/g4probe/' + name)
        command('free')
        command('sdinfo')
    finally:
        port.close()


def samples(text):
    for chunk in text.split('goprobe parse /sd/g4probe/')[1:]:
        name, status, output = chunk.split(' ', 2)
        row = {'file': name}
        for line in output.splitlines():
            if line.startswith(('G4 ', 'Probe_us ', 'Worker_us ')):
                prefix, fields = line.split(' ', 1)
                for key, value in re.findall(r'(\w+)[ =](\d+)', fields):
                    row[prefix + '_' + key] = int(value)
        if (status != '0' or row['G4_status'] or row['G4_errors'] or row['G4_core'] not in (1, 2, 3)
                or row['G4_total_us'] != row['Probe_us_total']
                or row['G4_worker_us'] != row['Worker_us_total']):
            raise ValueError(chunk)
        if 'Probe_us_load' in row:
            elapsed = row['Probe_us_load']
            if (row['Probe_us_hash_core'] not in range(4) or elapsed > row['Probe_us_ready']
                    or elapsed < max(row['Probe_us_read'], row['Probe_us_sha'])):
                raise ValueError(chunk)
        yield row


if __name__ == '__main__':
    cli = argparse.ArgumentParser()
    cli.add_argument('log', type=Path)
    cli.add_argument('--rounds', type=int, default=10)
    cli.add_argument('--replay', action='store_true', help='read log without accessing USB')
    args = cli.parse_args()
    if args.rounds < 1:
        cli.error('rounds must be positive')
    if not args.replay:
        with args.log.open('x', encoding='utf-8') as log:
            measure(log, args.rounds)
    rows = list(samples(args.log.read_text(encoding='utf-8')))
    for name in FILES:
        group = [row for row in rows if row['file'] == name]
        if len(group) != args.rounds:
            raise ValueError(f'{name} has {len(group)} samples')
        fields = ('Probe_us_read', 'Probe_us_sha', 'Probe_us_load', 'Probe_us_wait',
                  'Worker_us_init', 'G4_parse_us', 'G4_total_us')
        print(name, 'median us', *(f'{k}={median(r[k] for r in group)}'
                                  for k in fields if k in group[0]))
    with args.log.with_suffix('.metrics.csv').open('w', newline='', encoding='utf-8') as f:
        writer = csv.DictWriter(f, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)
