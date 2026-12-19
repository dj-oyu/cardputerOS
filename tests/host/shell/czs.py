#!/usr/bin/env python3
"""Helpers for the shell emulator tests (used by run.sh).

  czs.py prep SCRIPT OUT     copy a .czs script, replacing {C-x} with the Ctrl+x byte
                             (czrun only knows \\n \\t \\b \\e escapes)
  czs.py sdimg IMAGE         build a 64 MiB SD image (MBR + FAT32 partition at 1 MiB,
                             like tools/mkimage.py --emu) with the test files below
                             (+ /system/ssh/authorized_keys from $SHELL_TEST_PUBKEY)
  czs.py needs SCRIPT        print the "# needs:" line of a script (e.g. "sd")
"""
import os
import re
import struct
import subprocess
import sys
import tempfile

MT_ENV = dict(os.environ, MTOOLS_SKIP_CHECK="1", MTOOLS_NO_VFAT="0", MTOOLS_LOWER_CASE="0")
SIZE = 64 << 20
PART_LBA = 2048


def prep(src, dst):
    with open(src) as f:
        text = f.read()
    text = re.sub(r"\{C-([a-z@\[\]\\^_])\}", lambda m: chr(ord(m.group(1).upper()) & 0x1F), text)
    with open(dst, "w") as f:
        f.write(text)


def needs(src):
    with open(src) as f:
        for line in f:
            m = re.match(r"#\s*needs:\s*(.*)", line)
            if m:
                print(m.group(1).strip())
                return
    print("")


def test_files():
    files = {
        "hello.txt": b"hello world\n",
        "lines.txt": "".join("line %d\n" % i for i in range(1, 31)).encode(),
        "bin.dat": bytes(range(64)),
        "docs/readme.md": b"# readme\n",
        "my dir/inner.txt": b"inner\n",
        "scripts/semi.sh": b"echo semi-a; echo semi-b\n",
        "big.bin": bytes((i * 7 + (i >> 8)) & 0xFF for i in range(512 * 1024)),
    }
    pub = os.environ.get("SHELL_TEST_PUBKEY")
    if pub:
        with open(pub, "rb") as f:
            files["system/ssh/authorized_keys"] = f.read()
    return files


def sdimg(path):
    with open(path, "wb") as f:
        f.truncate(SIZE)
        nsect = SIZE // 512 - PART_LBA
        mbr = bytearray(512)
        mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff", PART_LBA, nsect)
        mbr[510:512] = b"\x55\xaa"
        f.seek(0)
        f.write(mbr)
    part = f"{path}@@{PART_LBA * 512}"
    subprocess.run(["mformat", "-i", part, "-F", "-T", str(SIZE // 512 - PART_LBA), "-v", "SHELLTEST", "::"],
                   check=True, env=MT_ENV, stdout=subprocess.DEVNULL)
    with tempfile.TemporaryDirectory() as tmp:
        dirs = set()
        for name, data in test_files().items():
            d = os.path.dirname(name)
            parts = d.split("/") if d else []
            for i in range(len(parts)):
                sub = "/".join(parts[:i + 1])
                if sub not in dirs:
                    subprocess.run(["mmd", "-i", part, "::" + sub], check=True, env=MT_ENV)
                    dirs.add(sub)
            local = os.path.join(tmp, "f")
            with open(local, "wb") as f:
                f.write(data)
            subprocess.run(["mcopy", "-i", part, local, "::" + name], check=True, env=MT_ENV)


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    cmd = sys.argv[1]
    if cmd == "prep":
        prep(sys.argv[2], sys.argv[3])
    elif cmd == "sdimg":
        sdimg(sys.argv[2])
    elif cmd == "needs":
        needs(sys.argv[2])
    else:
        sys.exit(__doc__)
