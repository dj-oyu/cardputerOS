"""Convert a local SKK dictionary to sorted UTF-8 pages for /sd/zcode.skk.

Only literal okuri-nasi candidates are indexed. Never evaluate dictionary Lisp.
Keep the generated data on the private test card.
"""
import argparse
from pathlib import Path

PAGE = 4096
parser = argparse.ArgumentParser()
parser.add_argument("source", type=Path)
parser.add_argument("destination", type=Path)
parser.add_argument("--encoding", default="euc_jp")
args = parser.parse_args()
if args.source.resolve() == args.destination.resolve():
    parser.error("source and destination must be different")
rows = {}
active = False
for line in args.source.read_text(encoding=args.encoding).splitlines():
    if line.startswith(";; okuri-"):
        active = line.startswith(";; okuri-nasi ")
        continue
    if not active or line.startswith(";"):
        continue
    key, _, values = line.partition(" /")
    if not key or not all("ぁ" <= c <= "ゖ" or c == "ー" for c in key):
        continue
    words = []
    for value in values.split("/"):
        word = value.partition(";")[0]
        if (word and not word.startswith(("(", "[")) and word.isprintable()
                and len(word.encode()) <= 96 and word not in words):
            words.append(word)
        if len(words) == 32:
            break
    if words:
        rows[key] = "\t".join([key, *words]).encode() + b"\n"
if not rows:
    parser.error("no usable okuri-nasi rows")
page = bytearray()
with args.destination.open("wb") as out:
    for key in sorted(rows):
        record = rows[key]
        if len(record) > PAGE:
            raise ValueError("dictionary row too large")
        if len(page) + len(record) > PAGE:
            out.write(page.ljust(PAGE, b"\0"))
            page.clear()
        page.extend(record)
    out.write(page.ljust(PAGE, b"\0"))
print(f"{len(rows)} readings, {args.destination.stat().st_size // PAGE} pages")
