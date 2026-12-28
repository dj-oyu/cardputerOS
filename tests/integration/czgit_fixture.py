"""Exercise the same QEMU command sequences on FAT and virtual checkouts."""
import sqlite3
import subprocess
import tempfile
from pathlib import Path


def database(fat, name="czvfs.db"):
    """Recover the stopped guest's DB and WAL together, on a private copy."""
    data = subprocess.check_output(["mtype", "-i", fat, "::" + name])
    if data[18:20] != b"\x02\x02":
        return data
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "copy.db"
        path.write_bytes(data)
        wal = subprocess.run(["mtype", "-i", fat, "::" + name + "-wal"], capture_output=True)
        if wal.returncode:
            assert b"not found" in wal.stderr.lower(), wal.stderr
        else:
            (Path(tmp) / "copy.db-wal").write_bytes(wal.stdout)
        db = sqlite3.connect(path)
        try:
            assert db.execute("pragma journal_mode=delete").fetchone() == ("delete",)
        finally:
            db.close()
        return path.read_bytes()



class Checkout:
    def __init__(self, parser):
        parser.add_argument("--vfs", action="store_true", help="test the CZ_CZGITFS build")
        args = parser.parse_args()
        self.build = args.B
        self.virtual = args.vfs
        self.db = "czvfs.db" if args.vfs else "czgit.db"
        self.pending = []

    def snapshot(self, fat):
        return database(fat, self.db)

    def put(self, fat, source, path):
        dest = "wt/" + path
        if self.virtual:
            dest = f"input{len(self.pending)}.bin"
            self.pending.append(f"cp /sd/{dest} /wt/{path}")
        subprocess.run(["mcopy", "-o", "-i", fat, source, "::" + dest], check=True)

    def commands(self, commands):
        if not self.virtual:
            return commands
        result, self.pending = self.pending, []
        return result + [c.replace("/sd/wt/", "/wt/").replace("cd wt/", "cd /wt/") for c in commands]

    @staticmethod
    def files(snapshot, tree):
        db = snapshot()
        try:
            return dict(db.execute("SELECT path,data FROM working JOIN blobs USING(hash) WHERE tree=?", (tree,)))
        finally:
            db.close()
