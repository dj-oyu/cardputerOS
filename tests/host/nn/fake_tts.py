#!/usr/bin/env python3
"""A model for the tests in chibi-tts's format and size with random weights: it says nothing, but every part of the
engine runs.   fake_tts.py <out.gguf>"""
import random
import struct
import sys

SYMBOLS = ("<pad> <bos> <eos> <sp> <unk> _ ? ! a i u e o A I U E O k g s z t d n h b p m y r w f j v N cl sh ch ts "
           "ky gy hy by py my ny ry fy ty dy kw gw").split()
D, FF, P = 192, 640, 128


def string(s):
    b = s.encode()
    return struct.pack("<Q", len(b)) + b


def main():
    rnd = random.Random(1)
    t = {}

    def q4(name, inputs, outputs, size):
        block = struct.Struct("<ee16s")
        t[name] = (inputs, outputs), 3, b"".join(block.pack(size / 8, -7.5 * size / 8, rnd.randbytes(16)) for _ in range(inputs * outputs // 32))

    def f32(name, dims, size, middle=0.0):
        n = dims[0] * (dims[1] if len(dims) > 1 else 1)
        t[name] = dims, 0, struct.pack(f"<{n}f", *(middle + size * (2 * rnd.random() - 1) for _ in range(n)))

    def linear(name, inputs, outputs, size=0.1, quantised=True, bias=0.1):
        (q4(name + ".weight", inputs, outputs, size) if quantised else f32(name + ".weight", (inputs, outputs), size))
        f32(name + ".bias", (outputs,), bias)

    def norm(name, width=D):
        f32(name + ".weight", (width,), 0.2, 1.0)
        f32(name + ".bias", (width,), 0.2)

    q4("tokens.weight", D, len(SYMBOLS), 0.5)
    for name, rows in (("stress", 4), ("voices", 2), ("frame_voices", 2)):
        f32(name + ".weight", (D, rows), 0.5)
    for stack, layers in (("encoder", 4), ("prosody_stack", 2), ("acoustic_stack", 5)):
        norm(stack + ".norm")
        for i in range(layers):
            b = f"{stack}.blocks.{i}."
            norm(b + "norm1")
            norm(b + "norm2")
            linear(b + "attention.qkv", D, 3 * D)
            linear(b + "attention.out", D, D)
            linear(b + "expand", D, FF)
            linear(b + "project", FF, D)
            f32(b + "depthwise.weight", (7, D), 0.3)
            f32(b + "depthwise.bias", (D,), 0.1)
    linear("duration.conv1", 3 * D, P)
    linear("duration.conv2", 3 * P, P)
    norm("duration.norm1", P)
    norm("duration.norm2", P)
    linear("duration.out", P, 2, 0.02, False, 0.0)
    t["duration.out.bias"] = (2,), 0, struct.pack("<2f", 2.0, 0.0)        # about 6 frames a symbol
    linear("frame_position", 3, D, 0.3, False)
    linear("prosody_head", D, 3, 0.02, False)
    linear("prosody_projection", 3, D, 0.3, False)
    linear("vocoder.harmonic", D, 98, 0.02, False)
    linear("vocoder.noise", D, 36, 0.02, False)

    u32 = {"sample_rate": 24000, "hop": 256, "channels": D, "heads": 4, "feedforward": FF, "kernel": 7, "encoder_layers": 4,
           "prosody_layers": 2, "acoustic_layers": 5, "predictor_channels": P, "synth_fft": 512, "synth_hop": 128, "noise_fft": 256,
           "noise_hop": 64, "cep_causal": 80, "cep_anti": 16, "noise_cep": 32, "phase_noise_smooth": 2, "input.pitch_values": 4}
    f = {"f0_min": 50.0, "f0_max": 1100.0, "pitch_reference_hz": 200.0, "harmonic_limit": 0.47, "phase_noise_start": 500.0,
         "phase_noise_full": 2000.0}
    keys = [string("chibi-tts." + k) + struct.pack("<II", 4, v) for k, v in u32.items()]
    keys += [string("chibi-tts." + k) + struct.pack("<If", 6, v) for k, v in f.items()]
    keys += [string("chibi-tts." + k) + struct.pack("<I", 8) + string(v) for k, v in
             (("input.layout", "ja-l1-1"), ("input.devoice", "devoice-v2"))]
    keys += [string("chibi-tts." + k) + struct.pack("<IIQ", 9, 8, len(v)) + b"".join(map(string, v)) for k, v in
             (("input.symbols", SYMBOLS), ("voices", ["one", "two"]))]
    keys.append(string("chibi-tts.phase_noise") + struct.pack("<IIQ2f", 9, 6, 2, 1.2, 0.0))
    head, data = b"", b""
    for name, (dims, kind, body) in t.items():
        head += string(name) + struct.pack(f"<I{len(dims)}QIQ", len(dims), *dims, kind, len(data))
        data += body + bytes(-len(body) % 32)
    head = b"GGUF" + struct.pack("<IQQ", 3, len(t), len(keys)) + b"".join(keys) + head
    with open(sys.argv[1], "wb") as out:
        out.write(head + bytes(-len(head) % 32) + data)


main()
