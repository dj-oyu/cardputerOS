#!/usr/bin/env python3
"""A model for the tests in chibi-yomi's format and size whose weights are written by hand: it knows a few characters and passes each
straight through its layers to that character's kana.   fake_yomi.py <out.gguf>"""
import struct
import sys

READ = {"声": "コエ", "聞": "キ", "こ": "コ", "え": "エ", "が": "ガ", "ま": "マ", "す": "ス", "ア": "ア", "エ": "エ", "イ": "イ", "。": "", " ": ""}
CHARS = ["<pad>", "<unk>"] + list(READ)
TOKENS = ["<blank>"] + sorted(set("".join(READ.values())))
MORAE = ["<pad>", "<unk>"] + TOKENS[1:]
D, EMB, SLOTS, FF, KANA = 256, 96, 6, 1024, 100     # KANA: where a slot's vector says which kana it is


def string(s):
    b = s.encode()
    return struct.pack("<Q", len(b)) + b


def ones(inputs, outputs, at):
    """Q4_1 with 1 at the places (row, column), 0 elsewhere."""
    b = bytearray((b"\x00\x3c\x00\x00" + bytes(16)) * (inputs * outputs // 32))
    for row, column in at:
        i = row * inputs + column
        b[i // 32 * 20 + 4 + i % 16] |= 16 if i % 32 >= 16 else 1
    return (inputs, outputs), 3, bytes(b)


def floats(n, at=(), rest=0.0):
    v = [rest] * n
    for i, x in dict(at).items():
        v[i] = x
    return (n,), 0, struct.pack(f"<{n}f", *v)


def main():
    t = {}

    def linear(name, inputs, outputs, at=(), bias=(), sep="."):
        t[name + sep + "weight"] = ones(inputs, outputs, at)
        t[name + sep + "bias"] = floats(outputs, bias)

    def norm(name):
        t[name + ".weight"], t[name + ".bias"] = floats(D, rest=1.0), floats(D)

    def layer(name, cross=False):
        for a in ("self_attn", "multihead_attn")[:1 + cross]:
            linear(f"{name}.{a}.in_proj", D, 3 * D, sep="_")
            linear(f"{name}.{a}.out_proj", D, D)
        linear(name + ".linear1", D, FF)
        linear(name + ".linear2", FF, D)
        for i in range(2 + cross):
            norm(f"{name}.norm{i + 1}")

    t["embed.0.weight"] = ones(EMB, len(CHARS), [(i, i) for i in range(len(CHARS))])
    t["embed.1.weight"] = ones(EMB, D, [(i, i) for i in range(EMB)])
    t["pos.weight"], t["slot.weight"] = ones(D, 512, ()), ones(D, SLOTS, ())
    for i in range(6):
        layer(f"encoder.layers.{i}")
    # slot s of a character: its kana number s; the blank is half as strong
    linear("expand", D, SLOTS * D, [(s * D + KANA + TOKENS.index(k), CHARS.index(c)) for c, r in READ.items() for s, k in enumerate(r)],
           {s * D + KANA: 0.5 for s in range(SLOTS)})
    for i in range(2):
        layer(f"slot_encoder.layers.{i}")
    norm("norm")
    linear("out", D, len(TOKENS), [(i, KANA + i) for i in range(len(TOKENS))])
    t["accent.embed.weight"] = ones(D, len(MORAE), [(i, i) for i in range(len(MORAE))])
    t["accent.pos.weight"] = ones(D, 1024, ())
    for i in range(2):
        layer(f"accent.decoder.layers.{i}", True)
    norm("accent.norm")
    linear("accent.fall", D, 2, [(1, MORAE.index(m)) for m in "エマ"], {0: 0.5})      # the pitch falls after these
    linear("accent.boundary", D, 3, [(1, MORAE.index("ガ"))], {0: 0.5})              # a phrase ends after this one
    linear("accent.long", D, 2, (), {0: 0.5})
    assert len(t) == 152, len(t)
    head = b"GGUF" + struct.pack("<IQQ", 3, len(t), 4) + string("general.alignment") + struct.pack("<II", 4, 32)
    for name, of in (("chars", CHARS), ("tokens", TOKENS), ("moras", MORAE)):
        head += string("chibi-yomi." + name) + struct.pack("<IIQ", 9, 8, len(of)) + b"".join(map(string, of))
    parts = []
    at = 0
    for name, (dims, kind, raw) in t.items():
        head += string(name) + struct.pack(f"<I{len(dims)}QIQ", len(dims), *dims, kind, at)
        raw += bytes(-len(raw) % 32)
        parts.append(raw)
        at += len(raw)
    data = b"".join(parts)
    with open(sys.argv[1], "wb") as h:
        h.write(head + bytes(-len(head) % 32) + data)


main()
