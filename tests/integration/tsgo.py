"""Run the native tsgo parser and binder on a resident worker, without evaluating source."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

cli = argparse.ArgumentParser()
cli.add_argument("-B", type=Path, required=True)
cli.add_argument('--export-fixtures', action='store_true', help='write device inputs under BUILD/g4-inputs and exit')
args = cli.parse_args()
b = args.B
bad_line = 'const label = "日本😀"; const n = ;'
bad = ('// first\r\n' + bad_line + '\r\n').encode()
large = ''.join(f'const n{i}=0;\n' for i in range(8000)).encode()
fixtures = {
    'Counter.tsx': Path('examples/node/Counter.tsx').read_bytes(),
    'Error.ts': bad,
    'Bad.tsx': b'export default <Column><Text>O</Column>;',
    'Type.ts': b'const n: number = "a"; throw Error("do not execute");',
    'Large.ts': large,
    'Dense.ts': b'f(1,2,3);\n' * 12000,
    'Empty.ts': b'',
    'Invalid.ts': b'const n = "\xff";',
    'Limit.ts': b' ' * (128*1024 + 1),
}
bind_inputs = {
    'Duplicate.ts': 'const 名前 = 1;\nconst 名前 = 2;\n'.encode(),
    'Scope.ts': b'const x = 1; function f() { const x = 2; return x; }',
}
bind_names = [*bind_inputs, 'Error.ts', 'Counter.tsx', 'Large.ts', 'Dense.ts']
if args.export_fixtures:
    target = b / 'g4-inputs'
    target.mkdir(parents=True, exist_ok=True)
    for name, data in (fixtures | bind_inputs).items():
        (target / name).write_bytes(data)
    (target / 'runtime.d.ts').write_bytes(Path('lib/node/runtime.d.ts').read_bytes())
    sys.exit(0)

with tempfile.TemporaryDirectory(dir=b) as temp:
    card = Path(temp) / "tsgo.img"
    image = b / "gen/lib_tamago/probe.bin"
    cmd = [sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
           "-B", b, "-o", card, "--extra", f"{image}=probe.bin"]
    names = [*fixtures, 'Counter.tsx']
    for name, data in (fixtures | bind_inputs).items():
        path = Path(temp) / name
        path.write_bytes(data)
        cmd.extend(["--extra", f"{path}={name}"])
    subprocess.run(cmd, check=True)
    steps = ["wait boot complete; sleep 1",
             r"serial goprobe parse /sd/Dense.ts\n; waitnew G4 parser checkpoint; serialhex 03; waitnew status=130; sleep 0.3",
             r"serial cores\n; waitnew jobs running: 0; sleep 0.3"]
    for name in names:
        steps.append(rf"serial goprobe parse /sd/{name}\n; waitnew G4 total_us=; sleep 0.3")
    for name in bind_names:
        steps.append(rf"serial goprobe bind /sd/{name}\n; waitnew G5 total_us=; sleep 0.3")
    steps.append(r"serial cores\n; waitnew jobs running: 0; sleep 0.3")
    steps.append(r"serial ps -p\n; sleep 0.5")
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                             "--sd", card, "--timeout", "35", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
    log = result.stdout.decode(errors="replace")
    print(log)
    result.check_returncode()
    assert "heap check failed" not in log
    stopped, normal = log.split("jobs running: 0", 1)
    assert re.search(r"worker stopped points=\d+ result=130", stopped), stopped
    assert "G4 bytes" not in stopped
    normal, *bindings = normal.split("goprobe bind /sd/")
    assert len(bindings) == len(bind_names)
    for name, out in zip(bind_names, bindings):
        assert out.startswith(name)
        status = int(name in ("Duplicate.ts", "Error.ts"))
        assert re.search(rf'G5 core=[123] worker_us=\d+ exit={status}', out), out
        assert re.search(rf'G5 total_us=\d+ status={status}', out), out
        if name == "Error.ts":
            assert "TS1109" in out and "G5 symbols" not in out
            continue
        m = re.search(r"G5 symbols (\d+) errors (\d+)", out)
        assert m and int(m[2]) == (2 if name == "Duplicate.ts" else 0), out
        assert re.search(r"G5 bind_us \d+ allocated \d+ heap \d+ gc \d+", out)
        if name == "Duplicate.ts":
            assert "TS2451 1:7 byte 6 length 6" in out and "TS2451 2:7" in out, out
        elif name == "Scope.ts":
            assert int(m[1]) >= 3
        elif name == "Large.ts":
            assert int(m[1]) >= 8000
    parts = normal.split("goprobe parse /sd/")[1:]
    assert len(parts) == len(names)
    for name, out in zip(names, parts):
        assert out.startswith(name)
        if name == "Limit.ts":
            assert "128 KiB max" in out and "G4 core=" not in out and "status=1" in out
            continue
        status = 2 if name == "Invalid.ts" else int(name in ("Error.ts", "Bad.tsx"))
        assert re.search(rf'G4 core=[123] worker_us=\d+ exit={status}', out), out
        assert re.search(rf'G4 total_us=\d+ status={status}', out)
        assert re.search(r'Worker_us dispatch \d+ init [1-9]\d*', out)
        assert re.search(r'Probe_us alloc \d+ read [1-9]\d* .* source \d+', out)
        assert re.search(r'load [1-9]\d* wait \d+ hash_core [123]', out), out
        if name == "Invalid.ts":
            assert "invalid UTF-8" in out
            continue
        m = re.search(r'G4 bytes (\d+) statements (\d+) nodes (\d+) errors (\d+)', out)
        size, statements, nodes, errors = map(int, m.groups())
        assert size == len(fixtures[name]) and bool(errors) == bool(status)
        if name == 'Error.ts':
            column = len(bad_line[:-1].encode('utf-16-le'))//2 + 1
            assert f'TS1109 2:{column} byte {bad.rindex(b";")} length 1 Expression expected.' in out, out
        elif name == 'Bad.tsx':
            assert "TS17008 1:25 byte 24 length 4 JSX element 'Text' has no corresponding closing tag." in out
        elif name == 'Large.ts':
            assert statements == 8000 and nodes > 4*statements
        elif name == 'Dense.ts':
            assert statements == 12000 and nodes > 5*statements
            assert re.search(r' gc [1-9]\d*', out), out
        elif name == 'Counter.tsx':
            assert statements == 2 and nodes > 100
    assert 'PPID' in log and 'goprobe' not in log.rsplit('PPID',1)[-1]
    print('G4 native parser and G5 binder passed')
