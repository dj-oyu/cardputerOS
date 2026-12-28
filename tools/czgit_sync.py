"""Bridge a Git checkout or local bundle to a fresh, writable czgitfs store.

The trusted PC retains the mapping. Receiving creates a new local branch only.
"""
import argparse
import datetime
import hashlib
import json
from pathlib import Path
import sqlite3
import subprocess
import tempfile


def git(repo, *args, data=None):
    return subprocess.run(["git", "--no-replace-objects", "-C", repo, *args], input=data,
                          stdout=subprocess.PIPE, check=True).stdout


def oid(kind, data):
    header = f"{kind} {len(data)}\0".encode()
    return hashlib.sha256(header + data).digest()


def files(repo, commit):
    paths = set()
    for item in git(repo, "ls-tree", "-rz", commit).split(b"\0"):
        if not item:
            continue
        info, path = item.split(b"\t", 1)
        mode, kind, blob = info.decode().split()
        parts = path.decode().split("/")
        if (mode != "100644" or kind != "blob" or len(path) > 450 or len(parts) > 17
                or any(p.casefold() in ("", ".", "..", ".git") or "\\" in p or ":" in p or
                       any(ord(c) < 32 for c in p) for p in parts)
                or path.decode().casefold() in paths):
            raise ValueError(f"unsupported file or mode {mode} {path!r}")
        paths.add(path.decode().casefold())
        yield path, blob


def tree_id(entries, store):
    root = {}
    for path, blob in entries:
        parts = path.split(b"/")
        node = root
        for part in parts[:-1]:
            node = node.setdefault(part + b"/", {})
        node[parts[-1]] = blob

    def visit(node):
        chunks = []
        for key, obj in sorted(node.items()):
            if isinstance(obj, dict):
                chunks.append(b"40000 " + key[:-1] + b"\0" + visit(obj))
            else:
                chunks.append(b"100644 " + key + b"\0" + obj)
        return store("tree", b"".join(chunks))
    return visit(root)


def commits(repo, ref):
    for row in git(repo, "rev-list", "--reverse", "--topo-order", "--parents", ref).decode().splitlines():
        name, *parents = row.split()
        if len(parents) > 2:
            raise ValueError("octopus merge")
        yield name, parents


def prepare(repo, ref, folder):
    if repo.is_file():
        # Let Git parse and verify packs, including deltas, in an isolated repo.
        if ref=="HEAD":
            ref="main"
        with repo.open("rb") as stream:
            header=stream.readline(128)
            if header not in (b"# v2 git bundle\n", b"# v3 git bundle\n"):
                raise ValueError("expected a Git bundle")
            fmt="sha1"
            if header.startswith(b"# v3"):
                while (line:=stream.readline(1024)).startswith(b"@"):
                    if line==b"@object-format=sha256\n":
                        fmt="sha256"
        with tempfile.TemporaryDirectory() as tmp:
            git(tmp, "init", "-q", "--bare", "--object-format="+fmt)
            git(tmp, "check-ref-format", "refs/heads/"+ref)
            git(tmp, "bundle", "verify", repo.resolve())
            git(tmp, "-c", "fetch.fsckObjects=true", "fetch", "--no-tags", repo.resolve(),
                "refs/heads/"+ref+":refs/heads/incoming")
            return prepare(Path(tmp), "refs/heads/incoming", folder)
    if git(repo, "rev-parse", "--is-shallow-repository").strip()==b"true":
        raise ValueError("need full history")
    tip = git(repo, "rev-parse", "--verify", "--end-of-options", ref+"^{commit}").decode().strip()
    folder.mkdir()
    with tempfile.TemporaryDirectory(dir=folder) as scratch:
        dbfile = Path(scratch) / "czvfs.db"
        db = sqlite3.connect(dbfile)
        try:
            mapping = seed(repo, tip, db)
            db.commit()
        finally:
            db.close()
        (folder / "anchors.json").write_text(json.dumps(mapping, indent=2))
        dbfile.rename(folder / "czvfs.db")


def seed(repo, tip, db):
    # The flat v3 compatibility schema needs no guest-specific SQL functions.
    db.executescript("""
        PRAGMA page_size=512;
        PRAGMA application_id=1129994067;
        PRAGMA user_version=3;
        CREATE TABLE revisions(id INTEGER PRIMARY KEY,oid TEXT UNIQUE NOT NULL,
            stamp TEXT,title TEXT,message TEXT,lane INTEGER,parent INTEGER);
        CREATE TABLE merges(id INTEGER PRIMARY KEY,parent INTEGER NOT NULL);
        CREATE TABLE tips(name TEXT PRIMARY KEY,rev INTEGER,summary TEXT,checks TEXT,lane INTEGER);
        CREATE TABLE blobs(hash TEXT PRIMARY KEY,data BLOB NOT NULL);
        CREATE TABLE files(rev INTEGER,path TEXT,hash TEXT,PRIMARY KEY(rev,path));
        CREATE TABLE worktrees(name TEXT PRIMARY KEY,branch TEXT UNIQUE NOT NULL);
        CREATE TABLE staged(branch TEXT,path TEXT,hash TEXT,PRIMARY KEY(branch,path));
        CREATE TABLE overlay(tree TEXT,path TEXT,hash TEXT,mtime INTEGER,PRIMARY KEY(tree,path));
        CREATE VIEW working AS SELECT w.name tree,f.path,f.hash,0 mtime FROM worktrees w
          JOIN tips t ON t.name=w.branch JOIN files f ON f.rev=t.rev WHERE NOT EXISTS
          (SELECT 1 FROM overlay WHERE tree=w.name AND path=f.path) UNION ALL
          SELECT tree,path,hash,mtime FROM overlay WHERE hash IS NOT NULL;
    """)
    known, export, anchors, cache = {}, {}, {}, {}
    for i, (name, parents) in enumerate(commits(repo, tip)):
        if i and not parents:
            raise ValueError("multiple roots")
        raw = git(repo, "cat-file", "commit", name)
        headers, msg = raw.split(b"\n\n", 1)
        if b"\0" in msg:
            raise ValueError("NUL in message")
        sec = int(next(x for x in headers.splitlines() if x.startswith(b"committer ")).split()[-2])
        sec -= sec % 60
        stamp = datetime.datetime.fromtimestamp(sec, datetime.timezone.utc).strftime("%Y-%m-%d %H:%M")
        text = msg.removesuffix(b"\n").decode()
        db.execute("INSERT INTO revisions VALUES(?,?,?,?,?,0,?)",
                   (-i, oid("commit", raw).hex(), stamp, text.partition("\n")[0], text,
                    known[parents[0]] if parents else None))
        if len(parents) == 2:
            db.execute("INSERT INTO merges VALUES(?,?)", (-i, known[parents[1]]))
        entries = []
        for path, blob in files(repo, name):
            if blob not in cache:
                if int(git(repo, "cat-file", "-s", blob)) > 262144:
                    raise ValueError(f"blob too large {path!r}")
                data = git(repo, "cat-file", "blob", blob)
                digest = hashlib.sha256(data).hexdigest()
                db.execute("INSERT OR IGNORE INTO blobs VALUES(?,?)", (digest, data))
                cache[blob] = digest, oid("blob", data)
            digest, obj = cache[blob]
            entries.append((path, obj))
            db.execute("INSERT INTO files VALUES(?,?,?)", (-i, path.decode(), digest))
        tree = tree_id(entries, oid).hex()
        # Match lib/czgit/export.c. Original Git objects stay on the PC.
        ident = f"czgit <czgit@localhost> {sec} +0000"
        body = f"tree {tree}\n" + "".join(f"parent {export[p]}\n" for p in parents)
        body += f"author {ident}\ncommitter {ident}\n\n{text}\n"
        exported = oid("commit", body.encode()).hex()
        if exported in anchors:
            raise ValueError("distinct commits collapse on export")
        anchors[exported] = name
        export[name], known[name] = exported, -i
    db.execute("INSERT INTO tips VALUES('main',?,'','',0)", (known[tip],))
    return anchors


def receive(repo, folder, bundle, source, branch):
    anchors = json.loads((folder / "anchors.json").read_text())
    git(repo, "check-ref-format", "refs/heads/" + source)
    target = "refs/heads/" + branch
    git(repo, "check-ref-format", target)
    if subprocess.run(["git", "-C", repo, "show-ref", "--verify", "--quiet", target]).returncode == 0:
        raise FileExistsError(target)
    with tempfile.TemporaryDirectory() as tmp:
        git(tmp, "init", "-q", "--bare", "--object-format=sha256")
        git(tmp, "bundle", "verify", bundle.resolve())
        git(tmp, "-c", "fetch.fsckObjects=true", "fetch", "--no-tags", bundle.resolve(),
            "refs/heads/" + source + ":refs/heads/incoming")
        mapped, blobs = {}, {}

        def store(kind, data):
            return bytes.fromhex(git(repo, "hash-object", "-w", "-t", kind, "--stdin", data=data).decode().strip())

        for name, parents in commits(tmp, "refs/heads/incoming"):
            if name in anchors:
                original = anchors[name]
                git(repo, "cat-file", "-e", original + "^{commit}")
                mapped[name] = original
                continue
            if not parents:
                raise ValueError("no shared root with this export")
            entries = []
            for path, blob in files(tmp, name):
                if blob not in blobs:
                    if int(git(tmp, "cat-file", "-s", blob)) > 262144:
                        raise ValueError("blob too large")
                    blobs[blob] = store("blob", git(tmp, "cat-file", "blob", blob))
                entries.append((path, blobs[blob]))
            tree = tree_id(entries, store).hex()
            raw = git(tmp, "cat-file", "commit", name)
            headers, message = raw.split(b"\n\n", 1)
            tail = headers.splitlines()[1+len(parents):]
            if len(tail) != 2 or not tail[0].startswith(b"author ") or not tail[1].startswith(b"committer "):
                raise ValueError("unexpected commit headers")
            body = f"tree {tree}\n" + "".join(f"parent {mapped[p]}\n" for p in parents)
            mapped[name] = store("commit", body.encode()+b"\n".join(tail)+b"\n\n"+message).hex()
        head = mapped[git(tmp, "rev-parse", "refs/heads/incoming").decode().strip()]
        git(repo, "update-ref", "--no-deref", target, head, "0"*len(head))
        return head


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="op", required=True)
    for op in ("prepare", "receive"):
        p = sub.add_parser(op)
        p.add_argument("repo", type=Path)
        p.add_argument("folder", type=Path)
        if op == "prepare":
            p.add_argument("ref", nargs="?", default="HEAD")
        else:
            p.add_argument("bundle", type=Path)
            p.add_argument("branch", help="new local review branch")
            p.add_argument("--source", default="main")
    args = parser.parse_args()
    if args.op == "prepare":
        prepare(args.repo, args.ref, args.folder)
    else:
        print(receive(args.repo, args.folder, args.bundle, args.source, args.branch))


if __name__ == "__main__":
    main()
