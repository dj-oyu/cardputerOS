"""Replay existing Node fixtures against an Oxide metrics kernel on disposable media."""
from pathlib import Path
import hashlib
import re
import shutil
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
cases = {
    "rotation": ("probe.js", "rotation-ok"),
    "commonjs": ("entry.cjs", "commonjs-ok"),
    "interop": ("interop.mjs", "interop-ok"),
    "addresses": ("node_addresses.js", "addresses-ok"),
    "agent_queue": ("node_agent_queue.mjs", "agent-queue-ok"),
    "context_http": ("node_context_http.mjs", "context-http-ok"),
    "dir": ("node_dir.js", "dir-ok"),
    "fd": ("node_fd.mjs", "fd-ok"),
    "file_blob": ("node_file_blob.mjs", "file-blob-ok"),
    "headers": ("node_headers.js", "headers-ok"),
    "http_server": ("node_http_server.js", "server-keepalive-ok"),
    "iterators": ("node_iterators.mjs", "iterators-ok"),
    "pool": ("node_pool.js", "pool-ok"),
    "readable": ("node_readable.js", "readable-ok"),
    "reader": ("node_reader.js", "reader-ok"),
    "refs": ("node_refs.js", "refs-ok"),
    "stat": ("node_stat.mjs", "stat-ok"),
    "tcp_ready": ("node_tcp_ready.mjs", "tcp-ready-ok"),
    "timeouts": ("node_timeouts.js", "timeouts-ok"),
    "timers": ("node_timers.mjs", "timer-handles-ok"),
    "unshift": ("node_unshift.mjs", "unshift-ok"),
    "upload": ("node_upload.mjs", "stream-upload-ok"),
    "writer": ("node_writer.mjs", "writer-ok"),
    "hono": ("../oxide/hono-http.ts", "WIFI-END ok"),
    "adapters": ("node_adapters.mjs","adapters-ok"),
    "pipeline": ("node_web_pipeline.mjs","web-pipeline-ok"),
    "builtins": ("node_builtin.js","builtins-ok"),
    "registry": ("../oxide/registry.ts","registry-ok"),
    "module": ("../oxide/module.mjs","module-ok"),
    "async": ("node_async_context.mjs","async-context-ok"),
    "memory": ("../oxide/memory.mjs","memory-ok"),
    "ws": ("node_ws.js","wss-ok"),
    "question": ("node_question.mjs","input-done blue green"),
    "stdin": ("node_stdin.mjs","stdin-ended"),
    "console": ("node_console.mjs","console-ok 42"),
    "assert": ("node_assert.mjs","assert-ok"),
    "args": ("node_parse_args.mjs","args-ok"),
    "diagnostics": ("node_diagnostics.mjs","diagnostics-ok"),
    "perf": ("node_perf.js","perf-ok"),
    "web": ("node_stream_web.mjs","web-streams-ok"),
    "response": ("node_response.mjs","response-ok"),
    "consumers": ("node_consumers.mjs","consumers-ok"),
    "codecs": ("node_web_codecs.mjs", "web-codecs-ok"),
    "buffer": ("node_buffer.js", "buffer-numbers-ok"),
    "text": ("node_text.mjs","byte-text-ok"),
    "lines": ("node_file_lines.mjs","file-lines-ok"),
    "readline": ("node_readline.mjs","readline-ok"),
    "operators": ("node_operators.mjs","operators-ok"),
    "cork": ("node_cork.mjs","cork-ok"),
    "transform": ("node_transform.js","transform-ok"),
    "crypto": ("node_builtin.js","crypto-ok"),
    "sync": ("node_fs_sync.mjs","sync-fs-ok"),
    "udp": ("node_udp.js", "udp-ok"),
    "dns": ("../oxide/dns.ts", "dns-ok"),
}
build, image = map(Path, sys.argv[1:3])
# The optional server test needs the TypeScript Hono tree under /zhono.
selected = sys.argv[3:] or [k for k in cases if k != "hono"]
# Bound each boot independently. A single deadline for the entire suite
# causes false timeouts on busy hosts and can mask the failing fixture.
if len(selected) > 2:
    for start in range(0, len(selected), 2):
        subprocess.run([sys.executable, __file__, build, image, *selected[start:start+2]], check=True)
    sys.exit(0)
with tempfile.TemporaryDirectory() as tmp:
    disk = Path(tmp) / "test.img"
    shutil.copyfile(image, disk)

    def put(file, name):
        subprocess.run(["mcopy", "-o", "-i", f"{disk}@@1048576", file, "::/" + name], check=True)

    put(build / "gen/lib_tamago/probe.bin", "probe.bin")
    script = ["wait boot complete", "sleep 1"]
    markers = []
    if {"commonjs", "interop"}.intersection(selected):
        sys.path.insert(0, str(here.parent / "integration"))
        from node_packages import packages
        scripts = Path(tmp) / "scripts"
        scripts.mkdir()
        packages(scripts)
        subprocess.run(["mcopy", "-s", "-i", f"{disk}@@1048576", scripts, "::/"], check=True)
    for case in selected:
        name, marker = cases[case]
        if case == "rotation":
            sys.path.insert(0, str(here.parent / "integration"))
            from tls_fixture import rotation, rotation_steps
            sd = Path(tmp) / "tools/node"
            sd.mkdir(parents=True)
            rotation(sd)
            subprocess.run(["mcopy", "-o", "-s", "-i", f"{disk}@@1048576", sd.parent, "::/"], check=True)
            markers.append(marker)
            script.append(r"serial app terminal\n; sleep 1")
            script.extend(rotation_steps())
            continue
        if case in ("commonjs", "interop"):
            markers.append(marker)
            script += ["serial node /sd/scripts/" + name + r"\r",
                       "waitnew " + marker + r"|node: |Error: |PANIC", "sleep 0.5"]
            continue
        source = (here.parent / "integration" / name).read_text()
        if case in ("reader", "dir"):
            scripts = Path(tmp) / "scripts"
            scripts.mkdir(exist_ok=True)
            source = source.replace("/sd/scripts/", "/sd/")
            if case == "dir":
                fixture = scripts / "dir-fixture"
                fixture.mkdir()
                for i in range(193):
                    (fixture / f"item{i:03d}.txt").touch()
                subprocess.run(["mcopy", "-s", "-i", f"{disk}@@1048576", fixture, "::/"], check=True)
            else:
                data = scripts / "input.bin"
                payload = bytes(range(256))*12288 + b"end"
                data.write_bytes(payload)
                put(data, data.name)
                source = source.replace("EXPECTED_HASH", hashlib.sha256(payload).hexdigest())
        if case == "registry":
            sdk = (here.parents[1] / "lib/node/runtime.d.ts").read_text()
            names = sorted(re.findall(r'^declare module "node:([^"]+)"', sdk, re.M))
            source = source.replace("__NAMES__", ",".join(names))
        if case == "ws":
            sys.path.insert(0, str(here.parent / "integration"))
            from tls_fixture import issue, credentials, pem
            ca = issue("WS test CA")
            leaf = credentials(issue("localhost", ca))
            for directory in ["tools", "tools/node"]:
                target = ["-i", f"{disk}@@1048576", "::/" + directory]
                if subprocess.run(["mdir", *target], capture_output=True).returncode:
                    subprocess.run(["mmd", *target],check=True)
            for filename, content in [("ca.pem",ca[0].public_bytes(pem).decode()),
                                      ("server.pem",leaf["cert"]), ("server.key",leaf["key"])]:
                path = Path(tmp) / filename
                path.write_text(content)
                put(path, "tools/node/" + filename)
        if case == "module":
            dep = Path(tmp) / "delay.mjs"
            dep.write_text('globalThis.visits=(globalThis.visits||0)+1; export const value=await new Promise(resolve=>setTimeout(()=>resolve(42),10));')
            put(dep,dep.name)
            legacy = Path(tmp) / "value.cjs"
            legacy.write_text('module.exports={id:require("node:path").basename("/a/ok")};')
            put(legacy,legacy.name)
        if case == "lines":
            data = Path(tmp) / "lines-large.txt"
            data.write_bytes((b"x"*1023+b"\n")*2304)
            put(data, data.name)
            source = source.replace("/sd/scripts/lines-large.txt", "/sd/lines-large.txt")
        if case == "crypto":
            imports = next(line for line in source.splitlines() if 'from "node:crypto"' in line)
            start = source.index('const hash = createHash(')
            end = source.index('const u = new URL(', start)
            source = (imports + '\nfunction check(value,label){if(!value) throw Error(label); }\n'
                      + source[start:end] + 'console.log("crypto-ok");')
        script_name = case + Path(name).suffix
        file = Path(tmp) / script_name
        file.write_text(source)
        put(file, script_name)
        markers.append(marker)
        args = {"args":" -vtfirst --tag second item","stdin":" eof"}.get(case,"")
        if case == "question":
            args += r"\r; waitnew input-first; wait input-timer; serial blue\n; wait input-second; serial green"
        if case == "stdin":
            script += [r"serial node /sd/stdin.mjs eof\r", "waitnew read-until eof", "serial tail",
                       "serialhex 04", "wait line-value tail", "wait stdin-ended", "wait live=0 fs_live=0", "sleep 0.3"]
            continue
        limit = "--memory-limit-mib=8 " if case == "memory" else ""
        script += ["serial node " + limit + "/sd/" + script_name + args + r"\r",
                   r"waitnew live=0 fs_live=0|node: (?:Check SD compiler|TS[0-9]+|CZC validation)", "sleep 0.3"]
    script += [r"serial netstat\r", "waitnew sockets: tcp 0 udp 0", "sleep 0.2"]
    result = subprocess.run(["timeout","-k","5","155",sys.executable,"tools/emu/czrun.py",
                    "-k",build / "kernel8.img","--sd",disk,"--timeout","65",
                    "--run","; ".join(script)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    sys.stdout.buffer.write(result.stdout)
    result.check_returncode()
    if result.stdout.count(b"live=0 fs_live=0") != len(selected) - selected.count("commonjs"):
        raise SystemExit("Missing clean VM exit")
    for line in result.stdout.splitlines():
        if line.startswith(b"failed "):
            raise SystemExit(line.decode(errors="replace"))
    for marker in markers:
        if marker.encode() not in result.stdout:
            raise SystemExit("Missing fixture result: " + marker)
