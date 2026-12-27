#!/usr/bin/env python3
"""Pack Open JTalk's dictionary (naist-jdic, UTF-8, compiled; BSD) into the one file the app reads kanji with.

    mkdic.py <directory with sys.dic, matrix.bin, left-id.def, COPYING> <ja.dic>

Copy ja.dic to /sd/apps/data/chimera, with COPYING beside it. ch_dic.c reads it, a page at a time. All numbers little-endian:
    "CJD1", then the offset and the size in bytes of: trie, tokens, sounds, classes, rules, costs (u32 each), contexts (u32)
    trie     Darts' double array: i32 base, u32 check; a value is the first token << 8 | how many
    tokens   u16 left, u16 right context, i16 cost, u8 accent, u8 moras, u32 sounds | rule << 24
    sounds   a byte for each kana, U+30A0 less; 0x60: the mora before is whispered; 0x61, 0x70 + accent: another word; 0 ends
    classes  u32 for each context: what kind of word (CLASS below)
    rules    how a word changes the accent of the phrase it joins, as in the dictionary, NUL-terminated
    costs    i16, right context of the word before + contexts * left context of the next"""
import pathlib
import struct
import sys

CLASS = ["名詞", "形容詞", "動詞", "副詞", "接続詞", "連体詞", "助詞", "助動詞", "接頭詞", "記号", "感動詞", "フィラー",  # bits 0-11
         "接尾", "形容動詞語幹", "副詞可能", "サ変接続", "非自立", "接続助詞", "数", "助数詞"]  # 12-19; 20: 連用, 21: 姓, 22: 名, 23: 一般 noun


def kind(f):
    bits = sum(1 << i for i, c in enumerate(CLASS) if c in f[:3])
    return bits | f[5].startswith("連用") << 20 | (f[3] == "姓") << 21 | (f[3] == "名") << 22 | (f[:2] == ["名詞", "一般"]) << 23


def sounds(pron, acc):
    out = bytearray()
    for i, word in enumerate(pron.split(":")):
        if i:
            out += bytes([0x61, 0x70 + min(15, int(acc[i].split("/")[0]))])
        for c in word:
            if c == "’":
                out.append(0x60)
            elif "ァ" <= c <= "ヶ" or c == "ー":
                out.append(ord(c) - 0x30A0)
    return bytes(out) + b"\0"


def main():
    src, out = map(pathlib.Path, sys.argv[1:3])
    d = (src / "sys.dic").read_bytes()
    _, _, _, _, n, n_right, trie, tokens, features, _ = struct.unpack("<10I", d[:40])
    at_tokens, at_features = 72 + trie, 72 + trie + tokens
    matrix = (src / "matrix.bin").read_bytes()
    if d[40:72].rstrip(b"\0") != b"UTF-8" or n != n_right or struct.unpack("<2H", matrix[:4]) != (n, n):
        raise SystemExit("not the dictionary this is for")
    classes = [0] * n
    for line in (src / "left-id.def").read_text(encoding="utf8").splitlines():
        i, f = line.split(maxsplit=1)
        classes[int(i)] = kind(f.split(","))
    rules, pool, where, packed = {"*": 0}, bytearray(), {}, bytearray()
    for left, right, _, cost, at, _ in struct.iter_unpack("<HHHhII", d[at_tokens:at_features]):
        at += at_features
        f = d[at:d.index(0, at)].decode().split(",")
        acc = f[9].split(":")
        s = sounds(f[8], acc)
        if s not in where:
            where[s] = len(pool)
            pool += s
        first = acc[0].split("/")
        a, moras = (int(first[0]), int(first[1])) if len(first) == 2 and first[0].isdigit() else (0, 0)
        packed += struct.pack("<HHhBBI", left, right, cost, min(a, 255), min(moras, 255),
                              where[s] | rules.setdefault(f[10], len(rules)) << 24)
    if len(rules) > 255 or len(pool) >> 24:
        raise SystemExit("too many rules or sounds")
    parts = [d[72:at_tokens], packed, pool, struct.pack(f"<{n}I", *classes), b"\0".join(r.encode() for r in rules) + b"\0", matrix[4:]]
    at, head, body = 64, [], bytearray()
    for p in parts:
        head += [at + len(body), len(p)]
        body += bytes(p) + bytes(-len(p) % 8)
    out.write_bytes((b"CJD1" + struct.pack("<13I", *head, n)).ljust(64, b"\0") + body)
    print(f"{out}: {(64 + len(body)) / 1e6:.1f} MB, {len(packed) // 12} words, {len(rules)} rules; " +
          " ".join(f"{len(p) / 1e6:.1f}" for p in parts))


if __name__ == "__main__":
    main()
