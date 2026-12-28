"""Search QPU code generation policies for trusted project shaders. Run from the repository root."""
import argparse
import csv
import hashlib
import io
import random
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from shader_pack import shaders


def model_digest():
    """Identify simulation inputs separately from the JIT being compared."""
    h = hashlib.sha256()
    for name in ('tools/jit_search.c', 'tools/jit_cycles.h', 'tools/qpu_ilines.h',
                 'tools/qpu_cache.h', 'tools/qpu_issue.h', 'tools/qpu_l2.h',
                 'tools/qpu_fetch.h', 'tools/qpu_tmu.h', 'tests/host/v3d/qpu_sim.h',
                 'tests/host/v3d/qpu_perf.h'):
        h.update(Path(name).read_bytes().replace(b'\r\n', b'\n'))
    return h.hexdigest()


def select(rows):
    """Rank the same candidates by issued words and by modeled cycles."""
    if not rows or rows[0]['pattern'] != 0:
        raise ValueError('missing JIT baseline')
    base = rows[0]
    if len({r['pattern'] for r in rows}) != len(rows):
        raise ValueError('duplicate candidate')
    if any(r['predicted_cycles'] <= 0 for r in rows):
        raise ValueError('invalid cycle prediction')

    def by_issue(r):
        return r['issued'], r['peak_lines'], r['words'], r['pattern']

    # A slower, smaller program cannot win on code size alone. The cycle
    # winner may issue more instructions but gets the same size budget.
    candidates = [r for r in rows if r['words'] <= base['words']
                  and r['peak_lines'] <= base['peak_lines']]
    best = min(candidates, key=by_issue)
    cycles = min(candidates, key=lambda r: (r['predicted_cycles'], by_issue(r)))
    # A separate loop experiment allows small programs to grow.
    roomy = [r for r in rows if r['words'] <= max(320, base['words'])
             and r['peak_lines'] <= max(40, base['peak_lines'])]
    return dict(jit=base, best=best, roomy=min(roomy, key=by_issue), cycles=cycles)


def corpus(loops=False):
    names = 'steam room tide willow crossing stamp sheet mirror dark wake'.split()
    sources = [s for kind, s in shaders() if kind == 0]
    for name, src in zip(names, sources[:2] + sources[2::2], strict=True):
        yield name, src
    for f in sorted(Path('tests/host/tgl/glsl').glob('*.glsl')):
        yield f.stem, f.read_bytes()
    if loops:
        for n in (3, 5, 8, 12, 16, 24, 32, 48):
            yield f'loop{n:02}', (f'void main(){{vec2 p=gl_FragCoord.xy*.003;'
                                  f'for(int i=0;i<{n};i++){{p=fract(p.yx*.83+p*p+.19);}}'
                                  'gl_FragColor=vec4(p,p.x*p.y,1.);}').encode()
    for seed in range(64):
        rng = random.Random(seed)
        lines = ['void main(){vec2 p=gl_FragCoord.xy*.003; vec2 q=p.yx;']
        length = 5 + 2*(seed % 12) if seed < 32 else 28 + (seed * 17 % 94)
        for _ in range(length):
            v = rng.randrange(10, 99)
            lines.append(rng.choice([
                f'p=fract(p*.{v}+q.yx);', f'q=abs(p-q*.{v});',
                f'p=mix(q,p.yx,.{v});', f'q=sin(p*.{v}+q.yx);',
                f'if(p.x<.{v})q+=p.yx*.13;', f'p=q*inversesqrt(dot(q,q)+.{v});']))
        lines.append('gl_FragColor=vec4(fract(p),fract(q.x+q.y),1.);}')
        yield f'mix{seed:02}', '\n'.join(lines).encode()


def compile_probe(path):
    subprocess.run(['cc', '-O2', '-std=gnu11', '-ffp-contract=off', '-DCZ_SELFTEST_TGL',
                    '-DCZ_JIT_SEARCH', '-Iinclude', '-Ilib/tgl', '-Idrivers/vc', '-Itests/host/v3d',
                    '-D_GNU_SOURCE', '-Dstrlcpy=shim_strlcpy', '-include', 'tests/host/tgl/shim.h',
                    'tools/jit_search.c', 'tests/host/tgl/shim.c', 'lib/tgl/shader.c',
                    'lib/tgl/shader_tidy.c', 'lib/tgl/shader_cpu.c', 'lib/tgl/shader_qpu.c',
                    'drivers/vc/v3d_tex.c', '-lm', '-o', path], check=True)


def search(case, exe, out, patterns):
    name, src = case
    dest = out/name
    dest.mkdir(exist_ok=True)
    (dest/'input.glsl').write_bytes(src)
    with tempfile.TemporaryDirectory() as tmp:
        p = subprocess.run([exe, *map(str, patterns)], cwd=tmp, input=src, capture_output=True)
        if p.returncode:
            raise ValueError(f'{name}: {p.returncode} {p.stderr.decode()}')
        (dest/'rejected.txt').write_bytes(p.stderr)
        (dest/'pixels.bin').write_bytes((Path(tmp)/'pixels.bin').read_bytes())
        rows = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(io.StringIO(p.stdout.decode()))]
        for r in rows:
            axes = max(0, r['pattern'] - 256)
            for shift, axis in enumerate(('schedule', 'constants', 'remat', 'unroll')):
                r[axis] = (axes >> (2 * shift)) & 3
        with (dest/'search.csv').open('w', newline='') as f:
            writer = csv.DictWriter(f, fieldnames=rows[0])
            writer.writeheader()
            writer.writerows(rows)
        selected = select(rows)
        for label, row in selected.items():
            code = (Path(tmp)/f"{row['pattern']}.hex").read_bytes()
            if len(code.splitlines()) != row['words']:
                raise ValueError(f'{name}: incomplete {label} program')
            (dest/f'{label}.hex').write_bytes(code)
        best, cycles = selected['best'], selected['cycles']
        return dict(name=name, valid=len(rows), rejected=len(patterns)+1-len(rows),
                    **{f'{label}_{k}': v for label, r in selected.items() for k,v in r.items()},
                    cycle_savings=best['predicted_cycles'] - cycles['predicted_cycles'],
                    extra_issued=cycles['issued'] - best['issued'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('out', type=Path)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument('--joint', action='store_true', help='bank grid and four-axis product')
    modes.add_argument('--axes', action='store_true', help='four-axis product only')
    parser.add_argument('--loops', action='store_true', help='include eight loop workloads')
    modes.add_argument('--quick', action='store_true')
    modes.add_argument('--jit-only', action='store_true', help='evaluate a new JIT against a saved search')
    parser.add_argument('-j', type=int, choices=range(1,5), default=2)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    patterns = [1, 256, 86, 171, 52, 205, 16, 241] if args.quick else range(1,257)
    if args.joint or args.axes:
        patterns = range(1 if args.joint else 257, 512)
    if args.jit_only:
        patterns = []
    with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor(args.j) as pool:
        exe = Path(tmp)/'probe'
        model = model_digest()
        compile_probe(exe)
        if model_digest() != model:
            raise ValueError('model changed during probe compilation')
        rows = list(pool.map(lambda c: search(c, exe, args.out, patterns), corpus(args.loops)))
    (args.out/'model.sha256').write_text(model+'\n')
    with (args.out/'summary.csv').open('w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)
    print(len(rows), 'programs,', sum(r['valid'] for r in rows), 'valid,',
          sum(r['rejected'] for r in rows), 'rejected')
    print('predicted cycles for JIT / minimum issue / minimum cycles:',
          *(sum(r[label+'_predicted_cycles'] for r in rows) for label in ('jit', 'best', 'cycles')),
          'cycle wins:', sum(r['cycle_savings'] > 0 for r in rows))


if __name__ == '__main__':
    main()
