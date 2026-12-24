"""Check the allocation-free Rust sources against a local LLRT checkout.

Builds always use the checked-in snapshot. Only --update changes it.
"""
import argparse
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("llrt", type=Path)
    parser.add_argument("--update", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1] / "lib/node"
    sources = {
        root / name: (args.llrt / "crates" / crate / "src" / name).read_text(encoding="utf-8")
        for crate, name in (("cz-net", "ws_wire.rs"), ("cz-json", "json_neon.rs"))
    }
    # Keep the Linux parser's byte scanner verbatim. Its request objects
    # use std and its LF policy differs from the Node HTTP parser.
    http = (args.llrt / "crates/cz-hal/src/http.rs").read_text(encoding="utf-8")
    start = http.index("/// Index of the first ", http.index("fn find_head_terminator("))
    end = http.index("\n}", http.index("fn peek_line_len(", start)) + 2
    sources[root / "http_lines.rs"] = http[start:end] + "\n"
    changed = False
    for path, source in sources.items():
        if path.exists() and path.read_text(encoding="utf-8") == source:
            continue
        changed = True
        print("Updating" if args.update else "Out of sync:", path.name)
        if args.update:
            path.write_bytes(source.encode("utf-8"))
    if changed and not args.update:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
