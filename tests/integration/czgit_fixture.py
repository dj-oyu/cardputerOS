"""Exercise the same QEMU command sequences on FAT and virtual checkouts."""
import subprocess


class Checkout:
    def __init__(self, parser):
        parser.add_argument("--vfs", action="store_true", help="test the CZ_CZGITFS build")
        args = parser.parse_args()
        self.build = args.B
        self.virtual = args.vfs
        self.db = "czvfs.db" if args.vfs else "czgit.db"
        self.pending = []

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
