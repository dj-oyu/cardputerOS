"""Smoke test --oxide on a disposable copy of an existing FAT SD image."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

build, sd = map(Path, sys.argv[1:])
with tempfile.TemporaryDirectory() as tmp:
    disk = Path(tmp) / "test.img"
    shutil.copyfile(sd, disk)
    def put(file, name):
        subprocess.run(["mcopy", "-o", "-i", f"{disk}@@1048576", file, "::/" + name], check=True)

    put(build / "gen/lib_tamago/probe.bin", "probe.bin")
    entry = Path(tmp) / "smoke.ts"
    entry.write_text('import { n } from "./value"; const x: number = n; Promise.resolve(x + 2).then(v => console.log("typed", v));')
    dep = Path(tmp) / "value.ts"
    dep.write_text("export const n: number = 40;")
    put(Path(__file__).with_name("storage.ts"), "storage.ts")
    put(Path(__file__).with_name("events.ts"), "events.ts")
    put(Path(__file__).with_name("stack.mjs"), "stack.mjs")
    put(Path(__file__).with_name("stack-worker.mjs"), "stack-worker.mjs")
    hold = Path(tmp) / "hold.ts"
    hold.write_text("""
        import fs from "node:fs/promises";
        (async () => {
            const path = "/sd/atomic.txt";
            await fs.writeFile(path, "published");
            const file = await fs.open(path, "w");
            await file.writeFile("private");
            await file.sync();
            setTimeout(() => file.close(), 60000);
            console.log("stage-ready");
        })();
    """)
    put(hold, hold.name)
    put(entry, entry.name)
    put(dep, dep.name)

    for name, contents in {
        "a.cjs": 'exports.value=21; exports.b=require("./b");',
        "b.cjs": 'module.exports=require("./a").value+require("./data.json").value;',
        "data.json": '{"value":21}',
        "main.cjs": 'const a=require("./a"); if (require.main!==module || require("./a.cjs")!==a || a.b!==42) throw Error("require"); console.log("cjs-ok",a.b);',
    }.items():
        path = Path(tmp) / name
        path.write_text(contents)
        put(path,name)

    def run(script):
        subprocess.run(["timeout", "-k", "5", "100", sys.executable, "tools/emu/czrun.py",
                        "-k", build / "kernel8.img", "--sd", disk, "--timeout", "40",
                        "--run", "wait boot complete; sleep 1; " + script], check=True)

    run(r"""serial node /sd/main.cjs\r; waitnew cjs-ok 42; sleep 0.3;
            serial node -e 'import {n} from "./value.ts"\x3bconsole.log("eval-ok",await Promise.resolve(n+2),process.argv[1],import.meta.main)' hello\r; waitnew eval-ok 42 hello true; sleep 0.3""")
    run(r"""serial node -e 'Promise.resolve(20).then(n=>console.log(n+22))'\r; wait \b42\b;
            serial node -e 'Promise.reject(1)'\r; wait Unhandled promise rejection; sleep 0.3""")
    # Native recursion ends in an exception on every kind of VM thread: node -e,
    # a file, a background job and an app. The app writes its result to a file.
    run(r"""serial node -e 'try{(function f(){[1].map(f)})()}catch(e){console.log("nested",e.name)}'\r; waitnew nested InternalError; sleep 0.3;
            serial node /sd/stack.mjs\r; waitnew stack-ok 11; sleep 0.3;
            serial node /sd/stack.mjs > /sd/job.txt &\r; waitnew Done +node; sleep 0.3;
            serial cat /sd/job.txt\r; waitnew stack-ok 11; sleep 0.3; serial rm /sd/stack.txt\r; sleep 0.3;
            serial jsapp /sd/stack.mjs\r; waitnew UI mounted; sleep 0.3;
            serial cat /sd/stack.txt\r; waitnew stack-ok 11; sleep 0.3""")
    if b"worker VM" in (build / "kernel8.elf").read_bytes():  # -D CZ_OXIDE_WORKERS
        run(r"""serial node /sd/stack-worker.mjs\r; waitnew stack-worker-ok; sleep 0.3""")
    run(r"""
            serial node /sd/smoke.ts\r; waitnew typed 42; sleep 0.2;
            serial node /sd/smoke.ts\r; waitnew typed 42; sleep 0.2;
            serial node /sd/storage.ts\r; waitnew storage-ok /sd; sleep 0.2;
            serial node /sd/events.ts\r; waitnew events-ok 42 3; sleep 0.2""")
    run(r"""
            serial node -e 'setTimeout(()=>console.log(99),60000)' &\r; waitnew \[1\] \d+; sleep 11;
            serial node -e 'Promise.resolve(7).then(v=>console.log(v*11))'\r; waitnew \b77\b; sleep 0.2;
            serial kill %1\r; waitnew Terminated +node; sleep 0.2;
            serial node -e 'setTimeout(()=>console.log(7*9),10)'\r; waitnew \b63\b; sleep 0.2""")
    run(r"""serial node /sd/hold.ts\r; waitnew stage-ready;
            serialhex 03; sleep 0.5; serial cat /sd/atomic.txt\r; waitnew published; sleep 0.2;
            serial node /sd/hold.ts &\r; waitnew \[1\] \d+; sleep 4;
            serial logs %1\r; waitnew stage-ready;
            serial kill %1\r; waitnew Terminated +node; sleep 0.2;
            serial cat /sd/atomic.txt\r; waitnew published; sleep 0.2""")
    saved = subprocess.check_output(["mtype", "-i", f"{disk}@@1048576", "::/atomic.txt"])
    if saved != b"published":
        raise RuntimeError(f"Unexpected data after kill: {saved!r}")
    dep.write_text("export const n: number = 41;")
    put(dep, dep.name)
    run(r"serial node /sd/smoke.ts\r; wait typed 43; sleep 0.2")
