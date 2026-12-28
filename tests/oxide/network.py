"""TCP/TLS loopback in QEMU. All credentials and disk writes are disposable."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "integration"))
from tls_fixture import issue, credentials, pem

build, sd = map(Path, sys.argv[1:])
with tempfile.TemporaryDirectory() as tmp:
    disk = Path(tmp) / "test.img"
    shutil.copyfile(sd, disk)
    def put(file, name):
        subprocess.run(["mcopy", "-o", "-i", f"{disk}@@1048576", file, "::/" + name], check=True)

    root = issue("Testing CA")
    leaf = credentials(issue("localhost", root))
    for name, value in [("leaf.pem",leaf["cert"]), ("leaf.key",leaf["key"]),
                        ("wrong.pem",issue("Other")[0].public_bytes(pem).decode()),
                        ("root.pem",root[0].public_bytes(pem).decode())]:
        file = Path(tmp) / name
        file.write_text(value)
        put(file,name)
    put(build / "gen/lib_tamago/probe.bin","probe.bin")
    put(Path(__file__).with_suffix(".ts"),"network.ts")
    subprocess.run(["timeout","-k","5","100",sys.executable,"tools/emu/czrun.py",
                    "-k",build / "kernel8.img","--sd",disk,"--timeout","36",
                    "--run",r"wait boot complete; sleep 1; serial node /sd/network.ts\r; waitnew tcp-ok; wait tls-ok; wait rollback-ok; wait stream-ok; wait gzip-ok; wait fetch-ok; wait https-ok; wait live=0 fs_live=0; sleep 0.3"],check=True)
