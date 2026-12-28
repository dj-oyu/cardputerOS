#!/usr/bin/env python3
"""A dictionary of a few words in the format of apps/chimera/tools/dic/mkdic.py, for tests:  fake_dic.py <ja.dic>"""
import struct
import sys

NOUN, VERB, PARTICLE, AUX, NUMBER, COUNTER, COMMON, SUFFIX = 1, 4, 64, 128, 1 << 18, 1 << 19, 1 << 23, 1 << 12
CLASSES = [0, NOUN | COMMON, PARTICLE, AUX, NOUN | NUMBER, NOUN | SUFFIX | COUNTER, VERB]
RULES = ["*", "名詞%F1/動詞%F2@0", "名詞%F2@1/動詞%F1", "C3", "動詞%F4@1"]
WORDS = [("私", 1, "ワタシ", 0, 0), ("声", 1, "コエ", 1, 0), ("の", 2, "ノ", 0, 1), ("が", 2, "ガ", 0, 1), ("は", 2, "ワ", 0, 1),
         ("です", 3, "デス’", 1, 2), ("三", 4, "サン", 1, 3), ("百", 4, "ヒャク", 2, 3), ("本", 1, "モト", 1, 3),
         ("本", 5, "ホン", 1, 3), ("聞こえ", 6, "キコエ", 0, 0), ("ます", 3, "マス’", 1, 4)]


def trie(words):
    """Darts' double array: {bytes: value}"""
    base, check = {}, {0: 0}

    def build(keys, at, depth):
        nxt = {}
        for k in keys:
            nxt.setdefault(k[depth] + 1 if depth < len(k) else 0, []).append(k)
        b = 1
        while b in base.values() or any(b + c in check for c in nxt):
            b += 1
        base[at] = b
        for c in nxt:
            check[b + c] = b
        for c, ks in nxt.items():
            if c:
                build(ks, b + c, depth + 1)
            else:
                base[b] = -words[ks[0]] - 1

    build(sorted(words), 0, 0)
    n = max(check) + 1
    return b"".join(struct.pack("<iI", base.get(i, 0), check.get(i, 0) if i else 0) for i in range(n))


def main():
    pool, tokens, first = bytearray(b"\0"), b"", {}
    for text, context, kana, accent, rule in WORDS:
        at = len(pool)
        pool += bytes(0x60 if c == "’" else ord(c) - 0x30A0 for c in kana) + b"\0"
        k = text.encode()
        first[k] = first.get(k, len(tokens) // 12 << 8) + 1
        moras = sum(c not in "ャュョ’" for c in kana)
        tokens += struct.pack("<HHhBBI", context, context, 1000, accent, moras, at | rule << 24)
    n = len(CLASSES)
    cost = [[0] * n for _ in range(n)]
    cost[4][5] = -2000  # a counter follows a number
    parts = [trie(first), tokens, pool, struct.pack(f"<{n}I", *CLASSES), b"\0".join(r.encode() for r in RULES) + b"\0",
             b"".join(struct.pack("<h", cost[right][left]) for left in range(n) for right in range(n))]
    head, body = [], b""
    for p in parts:
        head += [64 + len(body), len(p)]
        body += bytes(p) + bytes(-len(p) % 8)
    open(sys.argv[1], "wb").write((b"CJD1" + struct.pack("<13I", *head, n)).ljust(64, b"\0") + body)


if __name__ == "__main__":
    main()
