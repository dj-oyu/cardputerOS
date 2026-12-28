"""Search QPU code generation policies for trusted project shaders. Run from the repository root."""
import argparse
import csv
import io
import random
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from shader_pack import shaders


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
        base = rows[0]
        assert base['pattern'] == 0
        # No regressions in code size or sampled instruction working set.
        candidates = [r for r in rows if r['words'] <= base['words']
                      and r['peak_lines'] <= base['peak_lines']]
        best = min(candidates, key=lambda r: (r['issued'], r['peak_lines'], r['words'], r['pattern']))
        # Preserve the no-growth oracle. Also allow a short loop to trade a
        # larger body for fewer issued words, bounded to 320 words / 40 lines.
        roomy = [r for r in rows if r['words'] <= max(320, base['words'])
                 and r['peak_lines'] <= max(40, base['peak_lines'])]
        fast = min(roomy, key=lambda r: (r['issued'], r['peak_lines'], r['words'], r['pattern']))
        selected = [('jit', base), ('best', best), ('roomy', fast)]
        for label, row in selected:
            code = (Path(tmp)/f"{row['pattern']}.hex").read_bytes()
            assert len(code.splitlines()) == row['words']
            (dest/f'{label}.hex').write_bytes(code)
        return dict(name=name, valid=len(rows), rejected=len(patterns)+1-len(rows),
                    **{f'{label}_{k}': v for label, r in selected for k,v in r.items()})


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
        compile_probe(exe)
        rows = list(pool.map(lambda c: search(c, exe, args.out, patterns), corpus(args.loops)))
    with (args.out/'summary.csv').open('w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)
    print(len(rows), 'programs,', sum(r['valid'] for r in rows), 'valid,',
          sum(r['rejected'] for r in rows), 'rejected')


if __name__ == '__main__':
    main()
