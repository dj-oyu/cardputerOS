"""Export a bounded Git history for the CZ_CZGIT offline inspector."""
import argparse
import datetime
import itertools
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import tempfile


def export(repo, output, branches, limit, reports):
    def git(*args):
        return subprocess.check_output(["git", "-C", repo, *args])

    tips = {name: git("rev-parse", "--verify", "refs/heads/" + name).strip().decode()
            for name in branches}
    if limit < 1:
        raise ValueError("limit must be positive")
    commits = git("rev-list", "--date-order", f"--max-count={limit}",
                  *tips.values()).decode().splitlines()
    if not set(tips.values()).issubset(commits):
        raise ValueError("Not all branch tips fit. Choose fewer branches or increase --limit.")
    if len({oid[:10] for oid in commits}) != len(commits):
        raise ValueError("Ambiguous short IDs")
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        path = Path(tmp) / "snapshot.db"
        db = sqlite3.connect(path)
        try:
            db.executescript("""
                CREATE TABLE revisions(id INTEGER PRIMARY KEY, oid TEXT UNIQUE,
                  stamp TEXT, title TEXT, message TEXT, lane INTEGER, parents INTEGER);
                CREATE TABLE tips(name TEXT PRIMARY KEY, rev INTEGER, summary TEXT, checks TEXT);
                CREATE TABLE patches(a INTEGER, b INTEGER, patch TEXT, PRIMARY KEY(a,b));
                PRAGMA user_version=1;
            """)
            positions = {oid: i for i, oid in enumerate(commits)}
            if len(commits) > 16:
                db.execute("CREATE TABLE edges(child INTEGER,parent INTEGER,PRIMARY KEY(child,parent))")
            # Keep each first-parent chain in its tip's column until it joins another.
            lanes = {}
            for lane, tip in enumerate(tips.values()):
                lanes.setdefault(tip, lane)
            for i, oid in enumerate(commits):
                raw = git("show", "-s", "--format=%ct%x00%P%x00%s%x00%B", oid)
                stamp, parents, title, message = raw.decode(errors="replace").split("\0", 3)
                date = datetime.datetime.fromtimestamp(int(stamp), datetime.timezone.utc)
                lane = lanes.get(oid, 3)
                mask = 0
                for j, parent in enumerate(parents.split()):
                    if parent in positions:
                        if len(commits) > 16:
                            db.execute("INSERT INTO edges VALUES(?,?)", (i, positions[parent]))
                        else:
                            mask |= 1 << positions[parent]
                        lanes.setdefault(parent, lane if j == 0 else 3)
                db.execute("INSERT INTO revisions VALUES(?,?,?,?,?,?,?)",
                           (i, oid, date.strftime("%Y-%m-%d %H:%M"), title,
                            message.rstrip("\n"), lane, mask))
            for name, oid in tips.items():
                report = reports.get(oid, {})
                db.execute("INSERT INTO tips VALUES(?,?,?,?)",
                           (name, commits.index(oid), report.get("summary", ""), report.get("checks", "")))
            # Store Git's actual patch in both directions, including binary markers.
            for a, b in itertools.permutations(range(len(commits)), 2):
                patch = git("diff", "--no-ext-diff", "--no-textconv", "--no-color",
                            commits[a], commits[b], "--")
                db.execute("INSERT INTO patches VALUES(?,?,?)",
                           (a, b, patch.decode(errors="replace")))
            db.commit()
        finally:
            db.close()
        # Exclusive creation protects existing snapshots and unrelated output paths.
        import shutil
        with path.open("rb") as src, output.open("xb") as dest:
            try:
                shutil.copyfileobj(src, dest)
                dest.flush()
                os.fsync(dest.fileno())
            except BaseException:
                dest.close()
                output.unlink()
                raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("repo", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("branches", nargs="+")
    parser.add_argument("--limit", type=int, default=8)
    parser.add_argument("--reports", type=Path)
    args = parser.parse_args()
    if not 1 <= len(set(args.branches)) <= 3:
        parser.error("select one to three branches")
    export(args.repo, args.output, args.branches, args.limit,
           json.loads(args.reports.read_text(encoding="utf8")) if args.reports else {})
