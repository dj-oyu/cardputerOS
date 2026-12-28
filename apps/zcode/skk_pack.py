"""Convert an SKK dictionary to sorted UTF-8 pages for /sd/zcode.skk.

Index literal candidates from both okuri-ari and okuri-nasi sections. Never evaluate dictionary Lisp.
With only DESTINATION, cache SKK-JISYO.L next to it. Existing sources stay local.
"""
import argparse
from pathlib import Path
import hashlib
import io
import tarfile
from urllib.request import urlopen

# Debian snapshot of skk-dev/dict. Pin the archive before parsing it and
# extract only the dictionary bytes, never paths supplied by the archive.
URL = "https://deb.debian.org/debian/pool/main/s/skkdic/skkdic_20230109.orig.tar.gz"
SHA256 = "dc4f1550b84c80882a0db0b7e6db47a1baed7b40a2f821d0355464ed36d2ced4"
MEMBER = "skk-dev-dict-4ecc785/SKK-JISYO.L"


def fetch_large(source):
    print(f"Fetching {URL} -> {source}", flush=True)
    with urlopen(URL, timeout=45) as response:
        archive = response.read(12 * 1024 * 1024)
    if hashlib.sha256(archive).hexdigest() != SHA256:
        raise ValueError("unexpected SKK archive checksum")
    with tarfile.open(fileobj=io.BytesIO(archive), mode="r:gz") as tar:
        with tar.extractfile(MEMBER) as entry:
            data = entry.read()
    source.parent.mkdir(parents=True, exist_ok=True)
    try:
        f = source.open("xb")
    except FileExistsError:
        return  # A local dictionary takes precedence.
    try:
        with f:
            f.write(data)
    except OSError:
        source.unlink(missing_ok=True)
        raise


PAGE = 4096
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("source", type=Path, nargs="?", help="local file (missing SKK-JISYO.L is fetched)")
parser.add_argument("destination", type=Path)
parser.add_argument("--encoding", default="euc_jp")
args = parser.parse_args()
if args.source is None:
    args.source = args.destination.with_name("SKK-JISYO.L")
if args.source.resolve() == args.destination.resolve():
    parser.error("source and destination must be different")
if not args.source.exists():
    if args.source.name != "SKK-JISYO.L":
        parser.error(f"{args.source} not found (only SKK-JISYO.L can be fetched)")
    try:
        fetch_large(args.source)
    except (OSError, ValueError, tarfile.TarError, KeyError) as exc:
        parser.error(f"cannot fetch SKK-JISYO.L: {exc}. Supply a local dictionary instead.")
args.destination.parent.mkdir(parents=True, exist_ok=True)
rows = {}
section = None
for line in args.source.read_text(encoding=args.encoding).splitlines():
    if line.startswith(";; okuri-"):
        section = line.split()[1]
        continue
    if section not in ("okuri-ari", "okuri-nasi") or line.startswith(";"):
        continue
    key, _, values = line.partition(" /")
    stem = key
    if section == "okuri-ari":
        if not key or not "a" <= key[-1] <= "z":
            continue
        stem = key[:-1]
    if not stem or not all("ぁ" <= c <= "ゖ" or c == "ー" for c in stem):
        continue
    words = []
    # Bracketed strict-okuri groups contain nested slashes, not more stems.
    for value in values.partition("/[")[0].split("/"):
        word = value.partition(";")[0]
        if (word and not word.startswith(("(", "[")) and word.isprintable()
                and len(word.encode()) <= 96 and word not in words):
            words.append(word)
        if len(words) == 32:
            break
    if words:
        rows[key] = "\t".join([key, *words]).encode() + b"\n"
if not rows:
    parser.error("no usable SKK rows")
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
