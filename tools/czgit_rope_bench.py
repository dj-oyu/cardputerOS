"""Host-only storage experiment. No repository or device writes.

Compare SQLite page counts for whole blobs and a persistent binary rope.
Roots are content-addressed in both stores. Include the SQLite index for
node interning. This measures retained bytes, not RAM or edit time.
"""
import hashlib
import sqlite3
import struct
import subprocess


def sha(data):
    return hashlib.sha256(data).hexdigest()


def shared(a, b):
    prefix = suffix = 0
    limit = min(len(a), len(b))
    while prefix < limit and a[prefix] == b[prefix]:
        prefix += 1
    while suffix < limit - prefix and a[-1-suffix] == b[-1-suffix]:
        suffix += 1
    return prefix, suffix


def splice(old, leaves, data, block):
    """Keep unchanged outer leaves even on full-buffer editor saves."""
    prefix, suffix = shared(old, data)
    left, right = 0, len(leaves)
    a, b = 0, len(data)
    while left < right and a + len(leaves[left]) <= prefix:
        a += len(leaves[left])
        left += 1
    while left < right and b - len(leaves[right-1]) >= len(data) - suffix:
        right -= 1
        b -= len(leaves[right])
    return leaves[:left] + [data[i:min(i+block, b)] for i in range(a, b, block)] + leaves[right:]


def measure(versions, block):
    db = sqlite3.connect(":memory:")
    db.execute("PRAGMA page_size=4096")
    db.execute("CREATE TABLE blobs(hash TEXT PRIMARY KEY, data BLOB NOT NULL)")
    if block:
        db.execute("CREATE TABLE nodes(id INTEGER PRIMARY KEY, digest BLOB UNIQUE, "
                   "size INTEGER, l INTEGER, r INTEGER, bytes BLOB)")

    def intern(size, l, r, data):
        key = b"L" + data if data is not None else b"N" + struct.pack(">QQ", l, r)
        digest = hashlib.sha256(key).digest()
        row = db.execute("SELECT id FROM nodes WHERE digest=?", (digest,)).fetchone()
        if row:
            return row[0], size
        cur = db.execute("INSERT INTO nodes(digest,size,l,r,bytes) VALUES(?,?,?,?,?)",
                         (digest, size, l, r, data))
        return cur.lastrowid, size

    def build(parts):
        if len(parts) <= 1:
            data = parts[0] if parts else b""
            return intern(len(data), None, None, data)
        mid = len(parts) // 2
        l, n = build(parts[:mid])
        r, m = build(parts[mid:])
        return intern(n + m, l, r, None)

    def read(node):
        size, l, r, data = db.execute("SELECT size,l,r,bytes FROM nodes WHERE id=?", (node,)).fetchone()
        result = data if data is not None else read(l) + read(r)
        assert len(result) == size
        return result

    old, parts = b"", []
    for data in versions:
        if block:
            parts = splice(old, parts, data, block)
            old = data
            value = build(parts)[0]
        else:
            value = data
        db.execute("INSERT OR IGNORE INTO blobs VALUES(?,?)", (sha(data), value))
    db.commit()
    for data in versions:
        value, = db.execute("SELECT data FROM blobs WHERE hash=?", (sha(data),)).fetchone()
        assert (read(value) if block else value) == data
    pages = db.execute("PRAGMA page_count").fetchone()[0]
    db.close()
    return pages * 4


def metadata(compact):
    """Identical snapshots except for one changed path per revision."""
    db = sqlite3.connect(":memory:")
    db.execute("PRAGMA page_size=4096")
    db.execute("CREATE TABLE files(rev INTEGER,path TEXT,hash TEXT,PRIMARY KEY(rev,path))"
               + (" WITHOUT ROWID" if compact else ""))
    paths = [(f"src/module_{i:04}.c", sha(str(i).encode())) for i in range(1000)]
    for rev in range(64):
        paths[0] = (paths[0][0], sha(f"edit-{rev}".encode()))
        db.executemany("INSERT INTO files VALUES(?,?,?)", ((-rev, p, h) for p, h in paths))
    db.commit()
    pages = db.execute("PRAGMA page_count").fetchone()[0]
    db.close()
    return pages * 4


def history(path):
    def git(*args):
        return subprocess.check_output(["git", *args])
    ids = git("log", "--reverse", "--diff-filter=AM", "--format=%H", "--", path).decode().splitlines()
    return [git("show", f"{rev}:{path}") for rev in ids]


if __name__ == "__main__":
    versions = history("services/shell/shell.c")
    data = versions[-1]
    edits = [data]
    for i in range(63):
        offset = (i * 7919) % len(data)
        data = data[:offset] + f"/* edit {i} */".encode() + data[offset:]
        edits.append(data)
    small = [f"count={i}\n".encode() for i in range(64)]
    print("sample versions whole_KiB rope1K_KiB rope4K_KiB")
    for name, values in [("shell.c", versions), ("insert", edits), ("tiny", small)]:
        print(name, len(values), *(measure(values, n) for n in (0, 1024, 4096)))
    print("1000 paths x 64 revisions (KiB): rowid", metadata(False), "without rowid", metadata(True))
